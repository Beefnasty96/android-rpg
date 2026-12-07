// Vulkan instance / device setup and small resource helpers shared by every platform.
#pragma once
#include <vulkan/vulkan.h>

#include <cstddef>
#include <vector>

namespace rpg {

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

class VkContext {
public:
    // instanceExtensions: e.g. surface extensions on Android. Pass a surface factory
    // so the chosen queue family can present to it (nullptr for headless).
    void createInstance(const std::vector<const char*>& instanceExtensions);
    void createDevice(VkSurfaceKHR surfaceForPresent, bool wantSwapchain);
    void destroy();

    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const;
    Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props);
    // Creates a device-local buffer and fills it through a staging buffer.
    Buffer createDeviceBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage);
    void destroyBuffer(Buffer& b);
    Image createImage(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage,
                      VkImageAspectFlags aspect);
    void destroyImage(Image& img);
    // Uploads a mipmapped 2D texture array (RGBA8 sRGB) ready for sampling.
    Image createTextureArray(const struct TextureArrayData& data);
    VkFormat pickDepthFormat() const;

    // Records and submits a one-off command buffer, waiting for completion.
    template <typename F>
    void immediate(F&& record) {
        VkCommandBuffer cmd = beginImmediate();
        record(cmd);
        endImmediate(cmd);
    }

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    bool anisotropy = false;  // samplerAnisotropy enabled on the device

private:
    VkCommandBuffer beginImmediate();
    void endImmediate(VkCommandBuffer cmd);
    VkPhysicalDeviceMemoryProperties memProps_{};
};

}  // namespace rpg
