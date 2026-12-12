#pragma once
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdint.h>

typedef struct {
    VkDevice dev;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkCreateImage create;
    PFN_vkAllocateMemory alloc;
    PFN_vkGetImageMemoryRequirements req;
    PFN_vkDestroyDevice destroy;
    PFN_vkDestroyImage drop;
    PFN_vkFreeMemory release;
    struct Cache *pool;
} Dev;

typedef struct {
    LONG supported, started, learned, created, taken, paired, discarded;
    LONG bypass, limited, failed, expired;
    uint64_t pending_bytes;
} EvqStats;

void start_cache(Dev *, const VkDeviceCreateInfo *, VkInstance, PFN_vkGetInstanceProcAddr,
                 VkPhysicalDevice);
void stop_cache(Dev *);
void forget_image(Dev *, VkImage);
VkResult create_image(Dev *, const VkImageCreateInfo *, const VkAllocationCallbacks *, VkImage *);
VkResult allocate_memory(Dev *, const VkMemoryAllocateInfo *, const VkAllocationCallbacks *,
                         VkDeviceMemory *);
#ifndef EVQ_UNIT
__declspec(dllexport)
#endif
int evq_video_stats(EvqStats *value, uint32_t size);
