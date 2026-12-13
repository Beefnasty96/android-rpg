// Android entry point: window / swapchain management, gamepad + touch input, main loop.
#include <android/asset_manager.h>
#include <android/input.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "game.h"
#include "log.h"
#include "renderer.h"
#include "vk_context.h"

using namespace rpg;

namespace {

constexpr int kFramesInFlight = 2;
constexpr const char* kWorldFile = "island-v4.mwp";  // keep in sync with GameActivity.java
constexpr uint32_t kMaxRenderHeight = 1080;  // render below native res; Android upscales

double nowSeconds() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

float deadzone(float v, float dz = 0.15f) {
    if (std::fabs(v) < dz) return 0;
    return (v - std::copysign(dz, v)) / (1 - dz);
}

struct TouchPointer {
    int32_t id = -1;
    bool isStick = false;
    float startX = 0, startY = 0, lastX = 0, lastY = 0;
    double startTime = 0;
    bool moved = false;
};

struct App {
    android_app* android = nullptr;
    VkContext ctx;
    bool deviceReady = false;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat colorFormat = VK_FORMAT_UNDEFINED;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkSemaphore> renderDone;  // one per swapchain image
    Image depth;
    VkCommandBuffer cmd[kFramesInFlight]{};
    VkSemaphore imageReady[kFramesInFlight]{};
    VkFence inFlight[kFramesInFlight]{};
    int frame = 0;
    bool needRecreate = false;

    Renderer renderer;
    bool rendererReady = false;
    Game game;
    bool gameReady = false;
    double nextWorldCheck = 0;
    bool focused = false;
    double lastTime = 0;

    // Input
    InputState input;
    float padMoveX = 0, padMoveY = 0, padLookX = 0, padLookY = 0;
    bool padSprint = false, padTravel = false, padTriggerTravel = false, padTriggerSprint = false;
    bool jumpQueued = false;
    bool flyToggleQueued = false;
    bool padAscend = false, padDescend = false;
    double lastTapTime = -10;
    TouchPointer touches[4];
    float stickX = 0, stickY = 0;
    // Alchemy / menus
    bool interactQueued = false, menuQueued = false, confirmQueued = false, backQueued = false, useQueued = false;
    int navXQueued = 0, navYQueued = 0;
    float hatX = 0, hatY = 0;      // d-pad reported as an axis (many handhelds do this)
    bool stickNavHeld = false;     // left stick pushed far enough to step through a menu
    bool tapQueued = false;
    float tapX = 0, tapY = 0;      // in render pixels
    bool touchMode = false;
    UiBatch ui;
    double nextSave = 0;
};

// The satchel, picked plants and stats are kept in the app's private folder.
std::string savePath(App& a) {
    const char* dir = a.android->activity->internalDataPath;
    return dir ? std::string(dir) + "/save.txt" : std::string();
}

void saveGame(App& a) {
    if (!a.gameReady) return;
    std::string path = savePath(a);
    if (path.empty()) return;
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << a.game.saveState();
        if (!out) return;
    }
    std::rename(tmp.c_str(), path.c_str());
}

void loadGame(App& a) {
    std::ifstream in(savePath(a));
    if (!in) return;
    std::stringstream ss;
    ss << in.rdbuf();
    a.game.loadState(ss.str());
    LOGI("Loaded save");
}

// ---------------------------------------------------------------- swapchain

void destroySwapchain(App& a) {
    if (!a.swapchain) return;
    vkDeviceWaitIdle(a.ctx.device);
    for (auto fb : a.framebuffers) vkDestroyFramebuffer(a.ctx.device, fb, nullptr);
    for (auto v : a.views) vkDestroyImageView(a.ctx.device, v, nullptr);
    for (auto s : a.renderDone) vkDestroySemaphore(a.ctx.device, s, nullptr);
    a.framebuffers.clear();
    a.views.clear();
    a.renderDone.clear();
    a.images.clear();
    a.ctx.destroyImage(a.depth);
    vkDestroySwapchainKHR(a.ctx.device, a.swapchain, nullptr);
    a.swapchain = VK_NULL_HANDLE;
}

void createSwapchain(App& a) {
    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(a.ctx.physical, a.surface, &caps));

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(a.ctx.physical, a.surface, &fmtCount, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmtCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(a.ctx.physical, a.surface, &fmtCount, fmts.data());
    VkSurfaceFormatKHR chosen = fmts[0];
    for (auto& f : fmts)
        if (f.format == VK_FORMAT_R8G8B8A8_SRGB || f.format == VK_FORMAT_B8G8R8A8_SRGB) {
            chosen = f;
            break;
        }
    if (a.colorFormat != VK_FORMAT_UNDEFINED && a.colorFormat != chosen.format) {
        // Format changed (very unusual): rebuild the renderer for the new format.
        a.renderer.destroy();
        a.rendererReady = false;
    }
    a.colorFormat = chosen.format;

    // Render at window size (current orientation), capped for speed; Android scales it.
    uint32_t ww = (uint32_t)ANativeWindow_getWidth(a.android->window);
    uint32_t wh = (uint32_t)ANativeWindow_getHeight(a.android->window);
    float scale = std::min(1.0f, (float)kMaxRenderHeight / (float)std::min(ww, wh));
    a.extent.width = std::clamp((uint32_t)(ww * scale), caps.minImageExtent.width, caps.maxImageExtent.width);
    a.extent.height = std::clamp((uint32_t)(wh * scale), caps.minImageExtent.height, caps.maxImageExtent.height);

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount && imageCount > caps.maxImageCount) imageCount = caps.maxImageCount;

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    const VkCompositeAlphaFlagBitsKHR alphas[] = {
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR};
    for (auto c : alphas)
        if (caps.supportedCompositeAlpha & c) { alpha = c; break; }

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = a.surface;
    sci.minImageCount = imageCount;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = a.extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                           ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                           : caps.currentTransform;
    sci.compositeAlpha = alpha;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    VK_CHECK(vkCreateSwapchainKHR(a.ctx.device, &sci, nullptr, &a.swapchain));

    uint32_t n = 0;
    vkGetSwapchainImagesKHR(a.ctx.device, a.swapchain, &n, nullptr);
    a.images.resize(n);
    vkGetSwapchainImagesKHR(a.ctx.device, a.swapchain, &n, a.images.data());

    if (!a.rendererReady) {
        a.depthFormat = a.ctx.pickDepthFormat();
        a.renderer.init(&a.ctx, a.colorFormat, a.depthFormat, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        if (a.gameReady) a.renderer.uploadTerrain(a.game.terrain(), &a.game.vegetation());
        a.rendererReady = true;
    }

    a.depth = a.ctx.createImage(a.extent.width, a.extent.height, a.depthFormat,
                                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    for (VkImage img : a.images) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = img;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = a.colorFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view;
        VK_CHECK(vkCreateImageView(a.ctx.device, &vci, nullptr, &view));
        a.views.push_back(view);

        VkImageView att[2] = {view, a.depth.view};
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = a.renderer.renderPass();
        fci.attachmentCount = 2;
        fci.pAttachments = att;
        fci.width = a.extent.width;
        fci.height = a.extent.height;
        fci.layers = 1;
        VkFramebuffer fb;
        VK_CHECK(vkCreateFramebuffer(a.ctx.device, &fci, nullptr, &fb));
        a.framebuffers.push_back(fb);

        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s;
        VK_CHECK(vkCreateSemaphore(a.ctx.device, &sem, nullptr, &s));
        a.renderDone.push_back(s);
    }
    a.needRecreate = false;
    LOGI("Swapchain %ux%u (window %ux%u), %u images", a.extent.width, a.extent.height, ww, wh, n);
}

void onWindowCreated(App& a) {
    if (!a.ctx.instance)
        a.ctx.createInstance({VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME});

    VkAndroidSurfaceCreateInfoKHR asci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    asci.window = a.android->window;
    VK_CHECK(vkCreateAndroidSurfaceKHR(a.ctx.instance, &asci, nullptr, &a.surface));

    if (!a.deviceReady) {
        a.ctx.createDevice(a.surface, true);
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = a.ctx.commandPool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = kFramesInFlight;
        VK_CHECK(vkAllocateCommandBuffers(a.ctx.device, &ai, a.cmd));
        for (int i = 0; i < kFramesInFlight; ++i) {
            VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VK_CHECK(vkCreateSemaphore(a.ctx.device, &sem, nullptr, &a.imageReady[i]));
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            VK_CHECK(vkCreateFence(a.ctx.device, &fci, nullptr, &a.inFlight[i]));
        }
        a.deviceReady = true;
    }

    createSwapchain(a);
    a.lastTime = nowSeconds();
}

void onWindowDestroyed(App& a) {
    destroySwapchain(a);
    if (a.surface) {
        vkDestroySurfaceKHR(a.ctx.instance, a.surface, nullptr);
        a.surface = VK_NULL_HANDLE;
    }
}

// The world pack is downloaded by GameActivity.java into the app's external files folder.
// Until it is there, the game shows just the sky.
void tryLoadWorld(App& a) {
    double now = nowSeconds();
    if (a.gameReady || now < a.nextWorldCheck) return;
    a.nextWorldCheck = now + 0.5;
    const char* dir = a.android->activity->externalDataPath;
    if (!dir) return;
    std::string path = std::string(dir) + "/" + kWorldFile;
    if (access(path.c_str(), R_OK) != 0) return;
    LOGI("Loading world %s", path.c_str());
    if (!a.game.init(path)) {
        LOGE("World pack failed to load");
        a.nextWorldCheck = now + 5.0;
        return;
    }
    a.gameReady = true;
    loadGame(a);
    a.nextSave = now + 30.0;
    if (a.rendererReady) a.renderer.uploadTerrain(a.game.terrain(), &a.game.vegetation());
    a.lastTime = nowSeconds();
}

void drawFrame(App& a) {
    if (!a.swapchain) return;
    if (a.needRecreate) {
        destroySwapchain(a);
        createSwapchain(a);
    }
    VkDevice dev = a.ctx.device;
    int f = a.frame;
    vkWaitForFences(dev, 1, &a.inFlight[f], VK_TRUE, UINT64_MAX);

    uint32_t imageIndex = 0;
    VkResult r = vkAcquireNextImageKHR(dev, a.swapchain, UINT64_MAX, a.imageReady[f],
                                       VK_NULL_HANDLE, &imageIndex);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        a.needRecreate = true;
        return;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) VK_CHECK(r);
    vkResetFences(dev, 1, &a.inFlight[f]);

    // Simulate
    double t = nowSeconds();
    float dt = (float)(t - a.lastTime);
    a.lastTime = t;
    InputState in = a.input;
    in.moveX = std::clamp(a.padMoveX + a.stickX, -1.0f, 1.0f);
    in.moveY = std::clamp(a.padMoveY + a.stickY, -1.0f, 1.0f);
    in.lookX = a.padLookX;
    in.lookY = a.padLookY;
    in.jump = a.jumpQueued;
    in.sprint = a.padSprint || a.padTriggerSprint || std::hypot(a.stickX, a.stickY) > 0.95f;
    in.travel = a.padTravel || a.padTriggerTravel;
    in.flyToggle = a.flyToggleQueued;
    in.ascend = a.padAscend;
    in.descend = a.padDescend;
    in.interact = a.interactQueued;
    in.menu = a.menuQueued;
    in.confirm = a.confirmQueued;
    in.back = a.backQueued;
    in.use = a.useQueued;
    in.navX = a.navXQueued;
    in.navY = a.navYQueued;
    in.tap = a.tapQueued;
    in.tapX = a.tapX;
    in.tapY = a.tapY;
    in.touchMode = a.touchMode;
    if (a.game.menuOpen()) {
        // Menus: the left stick steps through lists instead of walking.
        float sy = a.padMoveY;
        if (!a.stickNavHeld && std::fabs(sy) > 0.6f) { in.navY = sy > 0 ? -1 : 1; a.stickNavHeld = true; }
        if (std::fabs(sy) < 0.3f) a.stickNavHeld = false;
        in.moveX = in.moveY = in.lookX = in.lookY = 0;
        in.jump = false;
    }
    tryLoadWorld(a);
    if (a.gameReady) {
        a.game.update(dt, in);
    } else {
        a.game.player().yaw += 0.08f * std::min(dt, 0.1f);  // slowly pan the sky while waiting
    }
    a.jumpQueued = false;
    a.flyToggleQueued = false;
    a.interactQueued = a.menuQueued = a.confirmQueued = a.backQueued = a.useQueued = false;
    a.navXQueued = a.navYQueued = 0;
    a.tapQueued = false;
    if (a.gameReady && t >= a.nextSave) {
        saveGame(a);
        a.nextSave = t + 30.0;
    }
    a.input.lookDeltaYaw = 0;
    a.input.lookDeltaPitch = 0;

    FrameInfo info = a.game.frame((float)a.extent.width / (float)a.extent.height);
    if (a.gameReady) {
        a.game.buildUi(a.ui, (float)a.extent.width, (float)a.extent.height);
        info.ui = &a.ui;
    }

    VkCommandBuffer cmd = a.cmd[f];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
    a.renderer.record(cmd, a.framebuffers[imageIndex], a.extent, info);
    VK_CHECK(vkEndCommandBuffer(cmd));

    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &a.imageReady[f];
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &a.renderDone[imageIndex];
    VK_CHECK(vkQueueSubmit(a.ctx.queue, 1, &si, a.inFlight[f]));

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &a.renderDone[imageIndex];
    pi.swapchainCount = 1;
    pi.pSwapchains = &a.swapchain;
    pi.pImageIndices = &imageIndex;
    r = vkQueuePresentKHR(a.ctx.queue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) a.needRecreate = true;
    a.frame = (f + 1) % kFramesInFlight;
}

// ---------------------------------------------------------------- input

bool isGamepadButton(int32_t key) {
    return (key >= AKEYCODE_BUTTON_A && key <= AKEYCODE_BUTTON_MODE) ||
           (key >= AKEYCODE_DPAD_UP && key <= AKEYCODE_DPAD_CENTER);
}

int32_t handleKey(App& a, AInputEvent* e) {
    int32_t key = AKeyEvent_getKeyCode(e);
    bool down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
    bool press = down && AKeyEvent_getRepeatCount(e) == 0;
    if (isGamepadButton(key) || (key >= AKEYCODE_A && key <= AKEYCODE_Z) || key == AKEYCODE_SPACE ||
        key == AKEYCODE_TAB || key == AKEYCODE_ENTER)
        a.touchMode = false;
    const bool menu = a.gameReady && a.game.menuOpen();
    // Menu and alchemy keys first.
    switch (key) {
        case AKEYCODE_BUTTON_X:
        case AKEYCODE_E:
            if (press) a.interactQueued = true;  // pick a plant / brew in the satchel
            return 1;
        case AKEYCODE_BUTTON_START:
        case AKEYCODE_BUTTON_SELECT:
        case AKEYCODE_TAB:
        case AKEYCODE_I:
            if (press) a.menuQueued = true;
            return 1;
        case AKEYCODE_DPAD_UP: if (press) a.navYQueued = -1; return 1;
        case AKEYCODE_DPAD_DOWN: if (press) a.navYQueued = 1; return 1;
        case AKEYCODE_DPAD_LEFT: if (press) a.navXQueued = -1; return 1;
        case AKEYCODE_DPAD_RIGHT: if (press) a.navXQueued = 1; return 1;
        case AKEYCODE_ENTER:
        case AKEYCODE_DPAD_CENTER:
            if (press) a.confirmQueued = true;
            return 1;
        case AKEYCODE_ESCAPE:
            if (press && menu) a.backQueued = true;
            return 1;
        case AKEYCODE_BACK:
            // The phone's back gesture closes the satchel; otherwise Android handles it.
            if (!menu) return 0;
            if (press) a.backQueued = true;
            return 1;
        default:
            break;
    }
    if (menu) {
        switch (key) {
            case AKEYCODE_BUTTON_A: case AKEYCODE_SPACE: if (press) a.confirmQueued = true; return 1;
            case AKEYCODE_BUTTON_B: if (press) a.backQueued = true; return 1;
            case AKEYCODE_BUTTON_Y: case AKEYCODE_F: if (press) a.useQueued = true; return 1;
            default: break;
        }
    }
    switch (key) {
        case AKEYCODE_BUTTON_A:
        case AKEYCODE_SPACE:
            if (down && AKeyEvent_getRepeatCount(e) == 0) a.jumpQueued = true;
            a.padAscend = down;  // while flying: hold to go straight up
            return 1;
        case AKEYCODE_BUTTON_B:
        case AKEYCODE_C:
            a.padDescend = down;  // while flying: hold to go straight down
            return 1;
        case AKEYCODE_BUTTON_Y:
        case AKEYCODE_F:
            if (down && AKeyEvent_getRepeatCount(e) == 0) a.flyToggleQueued = true;
            return 1;
        case AKEYCODE_BUTTON_L1:
        case AKEYCODE_BUTTON_THUMBL:
        case AKEYCODE_SHIFT_LEFT:
            a.padSprint = down;
            return 1;
        case AKEYCODE_BUTTON_R1:
            a.padTravel = down;
            return 1;
        case AKEYCODE_W: a.padMoveY = down ? 1.0f : 0.0f; return 1;
        case AKEYCODE_S: a.padMoveY = down ? -1.0f : 0.0f; return 1;
        case AKEYCODE_A: a.padMoveX = down ? -1.0f : 0.0f; return 1;
        case AKEYCODE_D: a.padMoveX = down ? 1.0f : 0.0f; return 1;
        default:
            // Swallow other gamepad buttons so B doesn't act as "back" and close the game.
            return isGamepadButton(key) ? 1 : 0;
    }
}

int32_t handleJoystick(App& a, AInputEvent* e) {
    a.touchMode = false;
    // D-pad as a hat axis: step through menus on each new press.
    float hx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0);
    float hy = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0);
    if (std::fabs(hx) > 0.5f && std::fabs(a.hatX) <= 0.5f) a.navXQueued = hx > 0 ? 1 : -1;
    if (std::fabs(hy) > 0.5f && std::fabs(a.hatY) <= 0.5f) a.navYQueued = hy > 0 ? 1 : -1;
    a.hatX = hx;
    a.hatY = hy;
    a.padMoveX = deadzone(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0));
    a.padMoveY = -deadzone(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Y, 0));
    a.padLookX = deadzone(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Z, 0));
    a.padLookY = -deadzone(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RZ, 0));
    float rt = std::max(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0),
                        AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0));
    float lt = std::max(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0),
                        AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0));
    a.padTriggerTravel = rt > 0.5f;
    a.padTriggerSprint = lt > 0.5f;
    return 1;
}

int32_t handleTouch(App& a, AInputEvent* e) {
    float w = a.android->window ? (float)ANativeWindow_getWidth(a.android->window) : 1920.0f;
    float h = a.android->window ? (float)ANativeWindow_getHeight(a.android->window) : 1080.0f;
    float stickRadius = std::min(w, h) * 0.12f;
    float lookSens = 3.2f / w;  // radians per pixel
    int32_t action = AMotionEvent_getAction(e);
    int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
    a.touchMode = true;
    const bool menu = a.gameReady && a.game.menuOpen();
    // Taps are handed to the UI in render pixels (the swapchain is smaller than the window).
    auto toRender = [&](float x, float y, float& rx, float& ry) {
        rx = x * (float)a.extent.width / w;
        ry = y * (float)a.extent.height / h;
    };
    size_t idx = (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                          AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);

    auto find = [&](int32_t id) -> TouchPointer* {
        for (auto& t : a.touches) if (t.id == id) return &t;
        return nullptr;
    };

    if (masked == AMOTION_EVENT_ACTION_DOWN || masked == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        for (auto& t : a.touches) {
            if (t.id != -1) continue;
            t.id = AMotionEvent_getPointerId(e, idx);
            t.startX = t.lastX = AMotionEvent_getX(e, idx);
            t.startY = t.lastY = AMotionEvent_getY(e, idx);
            t.isStick = t.startX < w * 0.5f && !menu;
            t.startTime = nowSeconds();
            t.moved = false;
            break;
        }
    } else if (masked == AMOTION_EVENT_ACTION_MOVE) {
        size_t count = AMotionEvent_getPointerCount(e);
        for (size_t i = 0; i < count; ++i) {
            TouchPointer* t = find(AMotionEvent_getPointerId(e, i));
            if (!t) continue;
            float x = AMotionEvent_getX(e, i), y = AMotionEvent_getY(e, i);
            if (std::hypot(x - t->startX, y - t->startY) > 20) t->moved = true;
            if (t->isStick) {
                float dx = (x - t->startX) / stickRadius, dy = (y - t->startY) / stickRadius;
                float m = std::hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                a.stickX = dx;
                a.stickY = -dy;
            } else if (!menu) {
                a.input.lookDeltaYaw += (x - t->lastX) * lookSens;
                a.input.lookDeltaPitch -= (y - t->lastY) * lookSens;
            }
            t->lastX = x;
            t->lastY = y;
        }
    } else if (masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_POINTER_UP ||
               masked == AMOTION_EVENT_ACTION_CANCEL) {
        auto release = [&](TouchPointer* t) {
            if (!t) return;
            float rx = 0, ry = 0;
            toRender(t->lastX, t->lastY, rx, ry);
            bool quick = !t->moved && nowSeconds() - t->startTime < 0.35;
            if (quick && a.gameReady && a.game.uiWantsTap(rx, ry)) {
                // A button (Pick, Satchel, or anything in the satchel screen).
                a.tapQueued = true;
                a.tapX = rx;
                a.tapY = ry;
                if (t->isStick) a.stickX = a.stickY = 0;
            } else if (t->isStick) {
                a.stickX = a.stickY = 0;
            } else if (menu) {
                // Drags and slow presses inside the satchel do nothing.
            } else if (!t->moved && nowSeconds() - t->startTime < 0.25) {
                // Quick tap on the right side = jump; a double tap switches flying on / off.
                double now = nowSeconds();
                if (now - a.lastTapTime < 0.4) {
                    a.flyToggleQueued = true;
                    a.lastTapTime = -10;
                } else {
                    a.jumpQueued = true;
                    a.lastTapTime = now;
                }
            }
            t->id = -1;
        };
        if (masked == AMOTION_EVENT_ACTION_CANCEL || masked == AMOTION_EVENT_ACTION_UP) {
            for (auto& t : a.touches) if (t.id != -1) release(&t);
        } else {
            release(find(AMotionEvent_getPointerId(e, idx)));
        }
    }
    return 1;
}

int32_t onInput(android_app* app, AInputEvent* e) {
    App& a = *(App*)app->userData;
    int32_t type = AInputEvent_getType(e);
    int32_t source = AInputEvent_getSource(e);
    if (type == AINPUT_EVENT_TYPE_KEY) return handleKey(a, e);
    if (type == AINPUT_EVENT_TYPE_MOTION) {
        if ((source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) return handleJoystick(a, e);
        if ((source & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) return handleTouch(a, e);
    }
    return 0;
}

void onCmd(android_app* app, int32_t cmd) {
    App& a = *(App*)app->userData;
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window) onWindowCreated(a);
            break;
        case APP_CMD_TERM_WINDOW:
            onWindowDestroyed(a);
            break;
        case APP_CMD_WINDOW_RESIZED:
        case APP_CMD_CONFIG_CHANGED:
            a.needRecreate = true;
            break;
        case APP_CMD_GAINED_FOCUS:
            a.focused = true;
            a.lastTime = nowSeconds();
            break;
        case APP_CMD_PAUSE:
        case APP_CMD_SAVE_STATE:
            saveGame(a);
            break;
        case APP_CMD_LOST_FOCUS:
            saveGame(a);
            a.focused = false;
            a.padMoveX = a.padMoveY = a.padLookX = a.padLookY = 0;
            a.stickX = a.stickY = 0;
            a.padAscend = a.padDescend = false;
            for (auto& t : a.touches) t.id = -1;
            break;
        default:
            break;
    }
}

}  // namespace

void android_main(android_app* app) {
    App a;
    a.android = app;
    app->userData = &a;
    app->onAppCmd = onCmd;
    app->onInputEvent = onInput;

    while (true) {
        int events;
        android_poll_source* source;
        bool animating = a.focused && a.swapchain;
        while (ALooper_pollOnce(animating ? 0 : -1, nullptr, &events, (void**)&source) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) {
                saveGame(a);
                onWindowDestroyed(a);
                if (a.rendererReady) a.renderer.destroy();
                if (a.deviceReady) {
                    for (int i = 0; i < kFramesInFlight; ++i) {
                        vkDestroySemaphore(a.ctx.device, a.imageReady[i], nullptr);
                        vkDestroyFence(a.ctx.device, a.inFlight[i], nullptr);
                    }
                }
                a.ctx.destroy();
                return;
            }
            animating = a.focused && a.swapchain;
        }
        if (animating) drawFrame(a);
    }
}
