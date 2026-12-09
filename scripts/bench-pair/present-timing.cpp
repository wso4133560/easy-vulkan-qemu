// Single-instance, single-device benchmark layer for vkQuake on Windows x64.
#define VK_NO_PROTOTYPES
#define NOMINMAX
#include <windows.h>
#include <vulkan/vk_layer.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

static PFN_vkGetInstanceProcAddr instanceProc;
static PFN_vkGetDeviceProcAddr deviceProc;
static PFN_vkQueuePresentKHR present;
static PFN_vkCreateSwapchainKHR swapchain;
static VkInstance instance;
static long long ends[901];
static unsigned frame;
static VkExtent2D extent;
static VkPresentModeKHR presentMode;
static bool extentChanged, failedPresent;
#ifdef PAIR_GPU_TIMING
#include "device-timing.hpp"
#endif
static VkResult VKAPI_CALL observeSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                            const VkAllocationCallbacks* allocator, VkSwapchainKHR* result) {
    auto status = swapchain(device, info, allocator, result);
    if (status == VK_SUCCESS) {
        if (frame >= 100 && frame < 900) extentChanged = true;
        extent = info->imageExtent;
        presentMode = info->presentMode;
    }
    return status;
}
static VkResult VKAPI_CALL observePresent(VkQueue queue, const VkPresentInfoKHR* info) {
    auto status = present(queue, info);
    LARGE_INTEGER time;
    QueryPerformanceCounter(&time);
    ++frame;
    if (frame >= 100 && frame <= 900) {
        ends[frame] = time.QuadPart;
        if (status != VK_SUCCESS && status != VK_SUBOPTIMAL_KHR) failedPresent = true;
    }
    if (frame == 901) {
#ifdef PAIR_GPU_TIMING
        gpu::write();
#endif
        FILE* out = fopen("pair-present.txt", "w");
        if (out) {
            LARGE_INTEGER hz;
            QueryPerformanceFrequency(&hz);
            fprintf(out, "extent=%ux%u mode=%d hz=%lld recreated=%d failed=%d\n",
                    extent.width, extent.height, int(presentMode), hz.QuadPart, extentChanged, failedPresent);
            for (unsigned i = 101; i <= 900; ++i)
                fprintf(out, "%lld%c", ends[i]-ends[i-1], i == 900 ? '\n' : ' ');
            fclose(out);
        }
    }
    return status;
}
template<class T> static T* linkInfo(const void* info, VkStructureType type) {
    auto* p = (T*)info;
    while (p && (p->sType != type || p->function != VK_LAYER_LINK_INFO)) p = (T*)p->pNext;
    return p;
}
static VkResult VKAPI_CALL createInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator, VkInstance* result) {
    auto* chain = linkInfo<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
    auto* link = chain->u.pLayerInfo;
    instanceProc = link->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = link->pNext;
    auto status = ((PFN_vkCreateInstance)instanceProc(nullptr, "vkCreateInstance"))(info, allocator, result);
    if (status == VK_SUCCESS) instance = *result;
    return status;
}
static VkResult VKAPI_CALL createDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info, const VkAllocationCallbacks* allocator, VkDevice* result) {
#ifdef PAIR_GPU_TIMING
    PFN_vkSetDeviceLoaderData callback = nullptr;
    for (auto* p = (VkLayerDeviceCreateInfo*)info->pNext; p; p = (VkLayerDeviceCreateInfo*)p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && p->function == VK_LOADER_DATA_CALLBACK)
            callback = p->u.pfnSetDeviceLoaderData;
#endif
    auto* chain = linkInfo<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
    auto* link = chain->u.pLayerInfo;
    auto next = link->pfnNextGetInstanceProcAddr;
    deviceProc = link->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = link->pNext;
    auto status = ((PFN_vkCreateDevice)next(instance, "vkCreateDevice"))(physical, info, allocator, result);
    if (status == VK_SUCCESS) {
#ifdef PAIR_GPU_TIMING
        gpu::init(*result, physical, callback);
#endif
        present = (PFN_vkQueuePresentKHR)deviceProc(*result, "vkQueuePresentKHR");
        swapchain = (PFN_vkCreateSwapchainKHR)deviceProc(*result, "vkCreateSwapchainKHR");
    }
    return status;
}
static PFN_vkVoidFunction observe(const char* name, PFN_vkVoidFunction next) {
    if (!next) return nullptr;
#ifdef PAIR_GPU_TIMING
    if (!strcmp(name, "vkQueueSubmit")) return (PFN_vkVoidFunction)gpu::observeSubmit;
    if (!strcmp(name, "vkGetDeviceQueue")) return (PFN_vkVoidFunction)gpu::observeQueue;
#endif
    if (!strcmp(name, "vkQueuePresentKHR")) return (PFN_vkVoidFunction)observePresent;
    if (!strcmp(name, "vkCreateSwapchainKHR")) return (PFN_vkVoidFunction)observeSwapchain;
    return next;
}
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice d, const char* name) {
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    return observe(name, deviceProc(d, name));
}
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance i, const char* name) {
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)createInstance;
    if (!strcmp(name, "vkCreateDevice")) return (PFN_vkVoidFunction)createDevice;
    return observe(name, instanceProc ? instanceProc(i, name) : nullptr);
}
extern "C" __declspec(dllexport) VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* info) {
    info->loaderLayerInterfaceVersion = std::min(info->loaderLayerInterfaceVersion, 2u);
    info->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    info->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    info->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
