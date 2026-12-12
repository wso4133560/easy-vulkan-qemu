// A real, process-local Vulkan test. No WDDM VM or installed layer required.
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#define EVQ_UNIT
#include "cache.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define VERIFY(x)                                                                                            \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "failed at %d: %s\n", __LINE__, #x);                                             \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
#define VK(x)                                                                                                \
    do {                                                                                                     \
        VkResult r = (x);                                                                                    \
        if (r != VK_SUCCESS) {                                                                               \
            fprintf(stderr, "line %d: %s = %d\n", __LINE__, #x, r);                                          \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
static VkExternalMemoryHandleTypeFlagBits handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
static const VkImageCreateFlags flags =
    VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
static const VkImageUsageFlags usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
static const VkFormat format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
static int (*stats)(EvqStats *, uint32_t);
static EvqStats get(void) {
    EvqStats s = {0};
    if (!stats(&s, sizeof(s))) exit(2);
    return s;
}
static int run(VkPhysicalDevice p, unsigned w, unsigned h, int auto_mode, int off) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(p, &props);
    printf("Device %s API %u.%u\n", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion));
    if (props.apiVersion < VK_API_VERSION_1_2) return 77;
    uint32_t extensions = 0;
    VK(vkEnumerateDeviceExtensionProperties(p, NULL, &extensions, NULL));
    VkExtensionProperties *list = calloc(extensions, sizeof(*list));
    VERIFY(list);
    VK(vkEnumerateDeviceExtensionProperties(p, NULL, &extensions, list));
    int win = 0;
    for (unsigned i = 0; i < extensions; ++i)
        if (!strcmp(list[i].extensionName, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME)) win = 1;
    free(list);
    if (!win) return 77;
    VkPhysicalDeviceExternalImageFormatInfo ext = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, NULL, handle};
    VkPhysicalDeviceImageFormatInfo2 fmt = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
                                            &ext,
                                            format,
                                            VK_IMAGE_TYPE_2D,
                                            VK_IMAGE_TILING_OPTIMAL,
                                            usage,
                                            flags};
    VkExternalImageFormatProperties out = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 caps = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &out};
    VkResult result = vkGetPhysicalDeviceImageFormatProperties2(p, &fmt, &caps);
    printf("KMT NV12 query=%d features=%u types=%u\n", result,
           out.externalMemoryProperties.externalMemoryFeatures,
           out.externalMemoryProperties.compatibleHandleTypes);
    if (result == VK_ERROR_FORMAT_NOT_SUPPORTED) return 77;
    VERIFY(result == VK_SUCCESS);
    if (!(out.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ||
        !(out.externalMemoryProperties.compatibleHandleTypes & handle) ||
        caps.imageFormatProperties.maxExtent.width < w || caps.imageFormatProperties.maxExtent.height < h)
        return 77;
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceFeatures2 feats = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &bda};
    vkGetPhysicalDeviceFeatures2(p, &feats);
    if (!bda.bufferDeviceAddress) return 77;
    bda.bufferDeviceAddressMultiDevice = bda.bufferDeviceAddressCaptureReplay = 0;
    float weight = 1;
    VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &weight};
    const char *name = VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME;
    VkDeviceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .pNext = &bda,
                             .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &queue,
                             .enabledExtensionCount = 1,
                             .ppEnabledExtensionNames = &name};
    VkDevice d;
    VK(vkCreateDevice(p, &ci, NULL, &d));
    PFN_vkGetMemoryWin32HandleKHR export_kmt =
        (PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(d, "vkGetMemoryWin32HandleKHR");
    VERIFY(export_kmt);
    VkPhysicalDeviceMemoryProperties types;
    vkGetPhysicalDeviceMemoryProperties(p, &types);
    const VkExternalMemoryImageCreateInfo e = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL,
                                               handle};
    VkImageCreateInfo image = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               &e,
                               flags,
                               VK_IMAGE_TYPE_2D,
                               format,
                               {w, h, 1},
                               1,
                               1,
                               VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_TILING_OPTIMAL,
                               usage,
                               VK_SHARING_MODE_EXCLUSIVE,
                               0,
                               NULL,
                               VK_IMAGE_LAYOUT_UNDEFINED};
    unsigned expected = 14 - auto_mode;
    VkImage images[14];
    VkDeviceMemory blocks[14];
    HANDLE handles[14];
    for (unsigned i = 0; i < 14; i++) {
        if (!off && i == (unsigned)auto_mode) {
            ULONGLONG until = GetTickCount64() + 4500;
            while (GetTickCount64() < until) {
                EvqStats s = get();
                if (s.created + auto_mode >= 14 || s.failed || s.limited) break;
                Sleep(10);
            }
            Sleep(15); // The last pair is published just after its counter.
        }
        VK(vkCreateImage(d, &image, NULL, &images[i]));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(d, images[i], &req);
        uint32_t type = UINT32_MAX;
        for (unsigned j = 0; j < types.memoryTypeCount; j++) {
            VkMemoryPropertyFlags props = types.memoryTypes[j].propertyFlags;
            if (!(req.memoryTypeBits & (1u << j)) || !(props & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
                props & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))
                continue;
            if (type == UINT32_MAX) type = j;
            if (!(props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
                type = j;
                break;
            }
        }
        VERIFY(type != UINT32_MAX);
        if (!i) {
            VERIFY(req.size);
            const char *limit = getenv("EVQ_VIDEO_BUDGET_MIB");
            const uint64_t cap = (uint64_t)(limit ? atoi(limit) : 21) << 20;
            if (cap / req.size < expected) expected = (unsigned)(cap / req.size);
            if (off) expected = 0;
        }
        if (!i) printf("%ux%u dedicated=%llu type=%u\n", w, h, (unsigned long long)req.size, type);
        const VkExportMemoryAllocateInfo x = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, NULL, handle};
        const VkMemoryDedicatedAllocateInfo m = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &x,
                                                 images[i], VK_NULL_HANDLE};
        const VkMemoryAllocateFlagsInfo f = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &m,
                                             VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
        const VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &f, req.size, type};
        VK(vkAllocateMemory(d, &a, NULL, &blocks[i]));
        VK(vkBindImageMemory(d, images[i], blocks[i], 0));
        const VkMemoryGetWin32HandleInfoKHR info = {VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, NULL,
                                                    blocks[i], handle};
        VK(export_kmt(d, &info, &handles[i]));
        VERIFY(handles[i] != NULL);
        for (unsigned j = 0; j < i; j++)
            VERIFY(images[i] != images[j] && blocks[i] != blocks[j] && handles[i] != handles[j]);
    }
    for (unsigned k = 0; k < 14; k++) {
        vkDestroyImage(d, images[k], NULL);
        vkFreeMemory(d, blocks[k], NULL);
    }
    vkDestroyDevice(d, NULL);
    EvqStats s = get();
    printf(
        "started=%ld supported=%ld learned=%ld created=%ld paired=%ld failed=%ld limited=%ld pending=%llu\n",
        s.started, s.supported, s.learned, s.created, s.paired, s.failed, s.limited,
        (unsigned long long)s.pending_bytes);
    VERIFY(!s.pending_bytes && !s.failed && s.created == s.paired);
    VERIFY(off ? (!s.started && !s.created) : (s.started && s.learned == auto_mode));
    VERIFY(s.paired >= 0 && (unsigned)s.paired == expected);
    printf("PASS 14 distinct NV12 images, allocations and KMT handles\n");
    return 0;
}
int main(int argc, char **argv) {
    VERIFY(argc == 4);
    unsigned w = atoi(argv[1]), h = atoi(argv[2]);
    VERIFY(w > 0 && h > 0 && w <= 4096 && h <= 4096 && !((w | h) & 1));
    const char *layer = "VK_LAYER_EVQ_video";
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &app,
                               .enabledLayerCount = 1,
                               .ppEnabledLayerNames = &layer};
    VkInstance inst;
    VK(vkCreateInstance(&ci, NULL, &inst));
    HMODULE mod = GetModuleHandleW(L"evq_video.dll");
    VERIFY(mod);
    stats = (void *)GetProcAddress(mod, "evq_video_stats");
    VERIFY(stats);
    uint32_t count = 0;
    VK(vkEnumeratePhysicalDevices(inst, &count, NULL));
    VERIFY(count);
    VkPhysicalDevice *devices = calloc(count, sizeof(*devices));
    VERIFY(devices);
    VK(vkEnumeratePhysicalDevices(inst, &count, devices));
    int result = 77;
    for (unsigned i = 0; i < count && result == 77; i++)
        result = run(devices[i], w, h, !strcmp(argv[3], "auto"), !strcmp(argv[3], "off"));
    free(devices);
    vkDestroyInstance(inst, NULL);
    if (result == 77) puts("SKIP no suitable NV12 KMT export device");
    return result;
}
