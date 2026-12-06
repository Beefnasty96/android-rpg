// Cross-platform logging.
#pragma once
#include <cstdio>
#include <cstdlib>

#if defined(__ANDROID__)
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "rpg", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "rpg", __VA_ARGS__)
#else
#define LOGI(...) (std::fprintf(stdout, __VA_ARGS__), std::fputc('\n', stdout))
#define LOGE(...) (std::fprintf(stderr, __VA_ARGS__), std::fputc('\n', stderr))
#endif

#define VK_CHECK(expr)                                                        \
    do {                                                                      \
        VkResult vk_check_res_ = (expr);                                      \
        if (vk_check_res_ != VK_SUCCESS) {                                    \
            LOGE("Vulkan error %d at %s:%d (%s)", (int)vk_check_res_,         \
                 __FILE__, __LINE__, #expr);                                  \
            std::abort();                                                     \
        }                                                                     \
    } while (0)
