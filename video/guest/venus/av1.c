/* DXVA AV1 -> KHR_video_decode_av1. One decoder owns one device/queue and
 * one reusable set of input, DPB and output resources. No IV42 transactions. */
#include "av1.h"
#include "params.h"
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <dlfcn.h>
#endif

#define EVQ_NV12 VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
#define EVQ_IMAGE_USAGE (VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | \
                         VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
#define INSTANCE_FUNCTIONS(X) \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties2) X(EnumerateDeviceExtensionProperties) \
    X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceVideoCapabilitiesKHR) \
    X(GetPhysicalDeviceVideoFormatPropertiesKHR) X(GetDeviceProcAddr) X(CreateDevice)
#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(CreateVideoSessionKHR) X(DestroyVideoSessionKHR) \
    X(GetVideoSessionMemoryRequirementsKHR) X(BindVideoSessionMemoryKHR) \
    X(CreateVideoSessionParametersKHR) X(DestroyVideoSessionParametersKHR) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CreateImageView) X(DestroyImageView) X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(ResetCommandPool) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) X(CmdCopyImageToBuffer) \
    X(CmdBeginVideoCodingKHR) X(CmdControlVideoCodingKHR) X(CmdDecodeVideoKHR) X(CmdEndVideoCodingKHR) \
    X(CreateFence) X(DestroyFence) X(ResetFences) X(QueueSubmit) X(WaitForFences) X(DeviceWaitIdle)

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t *mapped;
} mapped_buffer;

struct evq_av1 {
#ifdef _WIN32
    HMODULE loader;
#else
    void *loader;
#endif
#define FIELD(name) PFN_vk##name name;
    INSTANCE_FUNCTIONS(FIELD)
    DEVICE_FUNCTIONS(FIELD)
#undef FIELD
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkDevice device;
    VkPhysicalDeviceMemoryProperties mem;
    VkQueue queue;
    uint32_t family;
    VkVideoDecodeAV1ProfileInfoKHR av1;
    VkVideoProfileInfoKHR profile;
    VkVideoProfileListInfoKHR profiles;
    VkExtent2D size, extent;
    VkVideoSessionKHR session;
    VkVideoSessionParametersKHR parameters;
    VkDeviceMemory *bindings;
    uint32_t binding_count;
    VkImage image;
    VkDeviceMemory image_memory;
    VkImageView view;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    mapped_buffer input, output;
    VkDeviceSize align;
    evq_sequence seq;
    evq_history history;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    int borrowed, initialized, in_flight, failed;
};

static int fail(evq_av1_error *err, const char *where, int32_t result)
{
    if (err) *err = (evq_av1_error){where, result};
    return 0;
}
#define CHECK(call) do { VkResult status_ = (call); \
    if (status_ != VK_SUCCESS) return fail(err, #call, status_); } while (0)
#define NEED(test, reason) do { if (!(test)) return fail(err, reason, -1); } while (0)

static int choose_adapter(evq_av1 *d, unsigned flags, const evq_av1_adapter *adapter, evq_av1_error *err)
{
    PFN_vkGetInstanceProcAddr get = NULL;
#ifdef _WIN32
    d->loader = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (d->loader) get = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(d->loader, "vkGetInstanceProcAddr");
#else
    d->loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (d->loader) get = (PFN_vkGetInstanceProcAddr)dlsym(d->loader, "vkGetInstanceProcAddr");
#endif
    NEED(get, "Vulkan loader");
    if (adapter) {
        NEED(adapter->instance && adapter->physical, "incomplete borrowed adapter");
        d->instance = (VkInstance)adapter->instance;
        d->borrowed = 1;
    } else {
        PFN_vkCreateInstance create = (PFN_vkCreateInstance)get(VK_NULL_HANDLE, "vkCreateInstance");
        NEED(create, "vkCreateInstance");
        VkApplicationInfo app = {
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pApplicationName = "evq-d3d11-av1", .apiVersion = VK_API_VERSION_1_3,
        };
        VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
        CHECK(create(&ci, NULL, &d->instance));
    }
#define FETCH(fn) d->fn = (PFN_vk##fn)get(d->instance, "vk" #fn); NEED(d->fn, "vk" #fn);
    INSTANCE_FUNCTIONS(FETCH)
#undef FETCH
    VkPhysicalDevice gpus[32];
    uint32_t n = 32;
    if (adapter) {
        n = 1;
        gpus[0] = (VkPhysicalDevice)adapter->physical;
    } else {
        CHECK(d->EnumeratePhysicalDevices(d->instance, &n, gpus));
    }
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties props;
        d->GetPhysicalDeviceProperties(gpus[i], &props);
        if (props.apiVersion < VK_API_VERSION_1_3 ||
            ((flags & EVQ_AV1_VENUS_ONLY) && !strstr(props.deviceName, "Virtio-GPU Venus"))) continue;
        uint32_t count = 0;
        d->GetPhysicalDeviceQueueFamilyProperties2(gpus[i], &count, NULL);
        if (!count || count > 64) continue;
        VkQueueFamilyProperties2 queues[64];
        VkQueueFamilyVideoPropertiesKHR video[64];
        for (uint32_t j = 0; j < count; j++) {
            video[j] = (VkQueueFamilyVideoPropertiesKHR){.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR};
            queues[j] = (VkQueueFamilyProperties2){.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, .pNext = &video[j]};
        }
        d->GetPhysicalDeviceQueueFamilyProperties2(gpus[i], &count, queues);
        VkQueueFlags needed = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_VIDEO_DECODE_BIT_KHR;
        for (uint32_t j = 0; j < count; j++) {
            if ((queues[j].queueFamilyProperties.queueFlags & needed) != needed ||
                !(video[j].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR)) continue;
            d->gpu = gpus[i];
            d->family = j;
            memcpy(d->name, props.deviceName, sizeof(d->name));
            d->GetPhysicalDeviceMemoryProperties(d->gpu, &d->mem);
            return 1;
        }
    }
    return fail(err, "no AV1 decode + transfer queue", VK_ERROR_FEATURE_NOT_PRESENT);
}

static uint32_t roundup(uint32_t value, uint32_t multiple)
{
    return (value + multiple - 1) / multiple * multiple;
}

static int configure_profile(evq_av1 *d, evq_av1_error *err)
{
    d->av1 = (VkVideoDecodeAV1ProfileInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR, .stdProfile = STD_VIDEO_AV1_PROFILE_MAIN,
    };
    d->profile = (VkVideoProfileInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, .pNext = &d->av1,
        .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
        .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
        .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
        .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
    };
    d->profiles = (VkVideoProfileListInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, .profileCount = 1, .pProfiles = &d->profile,
    };
    VkVideoDecodeAV1CapabilitiesKHR av1 = {.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR};
    VkVideoDecodeCapabilitiesKHR decode = {.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR, .pNext = &av1};
    VkVideoCapabilitiesKHR caps = {.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR, .pNext = &decode};
    CHECK(d->GetPhysicalDeviceVideoCapabilitiesKHR(d->gpu, &d->profile, &caps));
    NEED((decode.flags & VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR) &&
         caps.maxDpbSlots >= EVQ_DPB && caps.maxActiveReferencePictures >= 7 &&
         caps.pictureAccessGranularity.width && caps.pictureAccessGranularity.height &&
         caps.pictureAccessGranularity.width <= 4096 && caps.pictureAccessGranularity.height <= 4096 &&
         caps.minBitstreamBufferSizeAlignment && caps.minBitstreamBufferSizeAlignment <= EVQ_BITSTREAM,
         "unsupported AV1 capabilities");
    d->align = caps.minBitstreamBufferSizeAlignment;
    d->extent.width = roundup(d->size.width, caps.pictureAccessGranularity.width);
    d->extent.height = roundup(d->size.height, caps.pictureAccessGranularity.height);
    NEED(d->size.width >= caps.minCodedExtent.width && d->size.height >= caps.minCodedExtent.height &&
         d->extent.width <= caps.maxCodedExtent.width && d->extent.height <= caps.maxCodedExtent.height,
         "AV1 coded extent out of range");
    VkPhysicalDeviceVideoFormatInfoKHR formats = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR, .pNext = &d->profiles,
        .imageUsage = EVQ_IMAGE_USAGE,
    };
    VkVideoFormatPropertiesKHR props[32];
    uint32_t count = 32, found = 0;
    for (uint32_t i = 0; i < count; ++i)
        props[i] = (VkVideoFormatPropertiesKHR){.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR};
    CHECK(d->GetPhysicalDeviceVideoFormatPropertiesKHR(d->gpu, &formats, &count, props));
    for (uint32_t i = 0; i < count; ++i)
        if (props[i].format == EVQ_NV12 && props[i].imageTiling == VK_IMAGE_TILING_OPTIMAL &&
            props[i].imageType == VK_IMAGE_TYPE_2D) found = 1;
    NEED(found, "no transferable NV12 DPB");
    return 1;
}

static int device_create(evq_av1 *d, evq_av1_error *err)
{
    const char *extensions[] = {VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME,
                                VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME};
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo q = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = d->family,
        .queueCount = 1, .pQueuePriorities = &priority,
    };
    VkDeviceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
        .enabledExtensionCount = 3, .ppEnabledExtensionNames = extensions,
    };
    CHECK(d->CreateDevice(d->gpu, &ci, NULL, &d->device));
#define FETCH(fn) d->fn = (PFN_vk##fn)d->GetDeviceProcAddr(d->device, "vk" #fn); NEED(d->fn, "vk" #fn);
    DEVICE_FUNCTIONS(FETCH)
#undef FETCH
    d->GetDeviceQueue(d->device, d->family, 0, &d->queue);
    NEED(d->queue, "missing video queue");
    VkExtensionProperties std = {VK_STD_VULKAN_VIDEO_CODEC_AV1_DECODE_EXTENSION_NAME,
                                 VK_STD_VULKAN_VIDEO_CODEC_AV1_DECODE_SPEC_VERSION};
    VkVideoSessionCreateInfoKHR session = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR, .queueFamilyIndex = d->family,
        .pVideoProfile = &d->profile, .pictureFormat = EVQ_NV12, .maxCodedExtent = d->extent,
        .referencePictureFormat = EVQ_NV12, .maxDpbSlots = EVQ_DPB,
        .maxActiveReferencePictures = 7, .pStdHeaderVersion = &std,
    };
    CHECK(d->CreateVideoSessionKHR(d->device, &session, NULL, &d->session));
    return 1;
}

static int allocate(evq_av1 *d, const VkMemoryRequirements *r, VkMemoryPropertyFlags required,
                    VkMemoryPropertyFlags preferred, VkDeviceMemory *out, evq_av1_error *err)
{
    uint32_t pick = UINT32_MAX;
    for (uint32_t i = 0; i < d->mem.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags flags = d->mem.memoryTypes[i].propertyFlags;
        if (!(r->memoryTypeBits & (1u << i)) || (flags & required) != required ||
            (flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) continue;
        pick = i;
        if ((flags & preferred) == preferred) break;
    }
    NEED(pick != UINT32_MAX, "missing compatible memory type");
    VkMemoryAllocateInfo a = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                              .allocationSize = r->size, .memoryTypeIndex = pick};
    CHECK(d->AllocateMemory(d->device, &a, NULL, out));
    return 1;
}

static int bind_session(evq_av1 *d, evq_av1_error *err)
{
    VkVideoSessionMemoryRequirementsKHR req[32];
    VkBindVideoSessionMemoryInfoKHR binds[32];
    uint32_t count = 32;
    for (unsigned i = 0; i < count; ++i)
        req[i] = (VkVideoSessionMemoryRequirementsKHR){.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR};
    CHECK(d->GetVideoSessionMemoryRequirementsKHR(d->device, d->session, &count, req));
    if (!count) return 1;
    d->bindings = calloc(count, sizeof(*d->bindings));
    NEED(d->bindings, "session requirements");
    d->binding_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        VkMemoryRequirements *r = &req[i].memoryRequirements;
        if (!allocate(d, r, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &d->bindings[i], err)) return 0;
        binds[i] = (VkBindVideoSessionMemoryInfoKHR){
            .sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR,
            .memoryBindIndex = req[i].memoryBindIndex, .memory = d->bindings[i], .memorySize = r->size,
        };
    }
    CHECK(d->BindVideoSessionMemoryKHR(d->device, d->session, count, binds));
    return 1;
}

static int make_buffer(evq_av1 *d, mapped_buffer *b, VkDeviceSize bytes, int source, evq_av1_error *err)
{
    VkBufferCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = source ? &d->profiles : NULL,
        .size = bytes, .usage = source ? VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR : VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    CHECK(d->CreateBuffer(d->device, &ci, NULL, &b->buffer));
    VkMemoryRequirements req;
    d->GetBufferMemoryRequirements(d->device, b->buffer, &req);
    if (!allocate(d, &req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  source ? 0 : VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &b->memory, err)) return 0;
    CHECK(d->BindBufferMemory(d->device, b->buffer, b->memory, 0));
    void *mapped = NULL;
    CHECK(d->MapMemory(d->device, b->memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    b->mapped = mapped;
    return 1;
}

static int resources_create(evq_av1 *d, evq_av1_error *err)
{
    if (!make_buffer(d, &d->input, roundup(EVQ_BITSTREAM, (uint32_t)d->align), 1, err) ||
        !make_buffer(d, &d->output, d->size.width * d->size.height * 3 / 2, 0, err)) return 0;
    VkImageCreateInfo image = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &d->profiles,
        .imageType = VK_IMAGE_TYPE_2D, .format = EVQ_NV12,
        .extent = {d->extent.width, d->extent.height, 1}, .mipLevels = 1, .arrayLayers = EVQ_DPB,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = EVQ_IMAGE_USAGE,
    };
    CHECK(d->CreateImage(d->device, &image, NULL, &d->image));
    VkMemoryRequirements req;
    d->GetImageMemoryRequirements(d->device, d->image, &req);
    if (!allocate(d, &req, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &d->image_memory, err)) return 0;
    CHECK(d->BindImageMemory(d->device, d->image, d->image_memory, 0));
    VkImageViewCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = d->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, .format = EVQ_NV12,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, EVQ_DPB},
    };
    CHECK(d->CreateImageView(d->device, &view, NULL, &d->view));
    VkCommandPoolCreateInfo pool = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family,
    };
    CHECK(d->CreateCommandPool(d->device, &pool, NULL, &d->pool));
    VkCommandBufferAllocateInfo cmd = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = d->pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    CHECK(d->AllocateCommandBuffers(d->device, &cmd, &d->cmd));
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(d->CreateFence(d->device, &fence, NULL, &d->fence));
    return 1;
}

static int realize(evq_av1 *d, evq_av1_error *err)
{
    return device_create(d, err) && bind_session(d, err) && resources_create(d, err);
}

int evq_av1_open_on(evq_av1 **out, uint32_t width, uint32_t height, unsigned flags,
                    const evq_av1_adapter *adapter, evq_av1_error *err)
{
    if (err) *err = (evq_av1_error){0};
    NEED(out, "null decoder destination");
    *out = NULL;
    NEED(width >= 128 && width <= 1920 && height >= 128 && height <= 1088 &&
         !((width | height) & 1) &&
         !(flags & ~(EVQ_AV1_VENUS_ONLY | EVQ_AV1_DEFER_RESOURCES)), "invalid decoder configuration");
    evq_av1 *d = calloc(1, sizeof(*d));
    NEED(d, "decoder allocation");
    d->size = (VkExtent2D){width, height};
    evq_av1_reset_history(&d->history);
    if (!choose_adapter(d, flags, adapter, err) || !configure_profile(d, err) ||
        (!(flags & EVQ_AV1_DEFER_RESOURCES) && !realize(d, err))) {
        evq_av1_close(d);
        return 0;
    }
    *out = d;
    return 1;
}

int evq_av1_open(evq_av1 **out, uint32_t width, uint32_t height, unsigned flags, evq_av1_error *err)
{
    return evq_av1_open_on(out, width, height, flags, NULL, err);
}

int evq_av1_restart(evq_av1 *d, uint32_t width, uint32_t height)
{
    if (!d || !d->device || d->failed || d->in_flight || width != d->size.width || height != d->size.height)
        return 0;
    evq_av1_reset_history(&d->history);
    /* Discard every DPB layer on the next start. Sequence parameters are
     * immutable and can be reused only if the new header matches exactly. */
    d->initialized = 0;
    return 1;
}

static void release_buffer(evq_av1 *d, mapped_buffer *b)
{
    if (b->mapped) d->UnmapMemory(d->device, b->memory);
    if (b->buffer) d->DestroyBuffer(d->device, b->buffer, NULL);
    if (b->memory) d->FreeMemory(d->device, b->memory, NULL);
}

void evq_av1_close(evq_av1 *d)
{
    if (!d) return;
    if (d->in_flight) d->DeviceWaitIdle(d->device);
    if (d->fence) d->DestroyFence(d->device, d->fence, NULL);
    if (d->pool) d->DestroyCommandPool(d->device, d->pool, NULL);
    if (d->parameters) d->DestroyVideoSessionParametersKHR(d->device, d->parameters, NULL);
    if (d->session) d->DestroyVideoSessionKHR(d->device, d->session, NULL);
    for (unsigned i = 0; i < d->binding_count; ++i)
        if (d->bindings[i]) d->FreeMemory(d->device, d->bindings[i], NULL);
    free(d->bindings);
    if (d->view) d->DestroyImageView(d->device, d->view, NULL);
    if (d->image) d->DestroyImage(d->device, d->image, NULL);
    if (d->image_memory) d->FreeMemory(d->device, d->image_memory, NULL);
    release_buffer(d, &d->input);
    release_buffer(d, &d->output);
    if (d->device && d->DestroyDevice) d->DestroyDevice(d->device, NULL);
    if (!d->borrowed && d->instance && d->DestroyInstance) d->DestroyInstance(d->instance, NULL);
#ifdef _WIN32
    if (d->loader) FreeLibrary(d->loader);
#else
    if (d->loader) dlclose(d->loader);
#endif
    free(d);
}

const char *evq_av1_device(const evq_av1 *d)
{
    return d ? d->name : "";
}

static int parameters(evq_av1 *d, const DXVA_PicParams_AV1 *p, evq_av1_error *err)
{
    evq_sequence seq;
    evq_av1_sequence(&seq, p);
    seq.header.pColorConfig = &d->seq.color;
    if (d->parameters && !memcmp(&d->seq, &seq, sizeof(seq))) return 1;
    NEED(!d->parameters || p->format.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY,
         "sequence changed without a key frame");
    /* A previous picture has completed before its parameters can be retired. */
    if (d->parameters) {
        d->DestroyVideoSessionParametersKHR(d->device, d->parameters, NULL);
        d->parameters = VK_NULL_HANDLE;
    }
    d->seq = seq;
    VkVideoDecodeAV1SessionParametersCreateInfoKHR av1 = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .pStdSequenceHeader = &d->seq.header,
    };
    VkVideoSessionParametersCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
        .pNext = &av1, .videoSession = d->session,
    };
    CHECK(d->CreateVideoSessionParametersKHR(d->device, &ci, NULL, &d->parameters));
    return 1;
}

/* The decode queue also supports transfer. Only the active layer leaves
 * VIDEO_DECODE_DPB for readback. No queue or device idle on the frame path. */
static void transition(evq_av1 *d, uint32_t first, uint32_t count,
                       VkImageLayout before, VkImageLayout after)
{
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = before == VK_IMAGE_LAYOUT_UNDEFINED ? 0 :
                         VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = before, .newLayout = after,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = d->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, count},
    };
    d->CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          0, 0, NULL, 0, NULL, 1, &barrier);
}

static void readback(evq_av1 *d, uint32_t layer)
{
    VkBufferImageCopy copies[2] = {
        {.imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, layer, 1},
         .imageExtent = {d->size.width, d->size.height, 1}},
        {.bufferOffset = d->size.width * d->size.height,
         .imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, layer, 1},
         .imageExtent = {d->size.width / 2, d->size.height / 2, 1}},
    };
    transition(d, layer, 1, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    d->CmdCopyImageToBuffer(d->cmd, d->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            d->output.buffer, 2, copies);
    transition(d, layer, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR);
    VkMemoryBarrier host = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    d->CmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                          0, 1, &host, 0, NULL, 0, NULL);
}

static int run_picture(evq_av1 *d, const evq_picture *o, uint32_t bytes, evq_av1_error *err)
{
    VkVideoPictureResourceInfoKHR resource[8];
    VkVideoDecodeAV1DpbSlotInfoKHR dpb[8];
    VkVideoReferenceSlotInfoKHR slots[8];
    const unsigned n = o->ref_count;
    for (unsigned i = 0; i <= n; ++i) {
        unsigned id = i == n ? o->dst : o->slots[i];
        resource[i] = (VkVideoPictureResourceInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
            .codedExtent = d->size, .baseArrayLayer = id, .imageViewBinding = d->view,
        };
        dpb[i] = (VkVideoDecodeAV1DpbSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR,
            .pStdReferenceInfo = &o->next.refs[id],
        };
        slots[i] = (VkVideoReferenceSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
            .pNext = &dpb[i], .slotIndex = (int32_t)id, .pPictureResource = &resource[i],
        };
    }
    VkVideoReferenceSlotInfoKHR setup = slots[n];
    slots[n].slotIndex = -1; /* Bind the write layer without an active reference. */
    VkVideoBeginCodingInfoKHR start = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
        .videoSession = d->session, .videoSessionParameters = d->parameters,
        .referenceSlotCount = n + 1, .pReferenceSlots = slots,
    };
    VkVideoDecodeInfoKHR decode = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR, .pNext = &o->vk,
        .srcBuffer = d->input.buffer, .srcBufferRange = bytes, .dstPictureResource = resource[n],
        .pSetupReferenceSlot = &setup, .referenceSlotCount = n, .pReferenceSlots = n ? slots : NULL,
    };
    VkVideoEndCodingInfoKHR end = {.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
    VkCommandBufferBeginInfo cb = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    CHECK(d->ResetCommandPool(d->device, d->pool, 0));
    CHECK(d->BeginCommandBuffer(d->cmd, &cb));
    if (!d->initialized) {
        transition(d, 0, EVQ_DPB, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR);
        VkVideoBeginCodingInfoKHR initial = start;
        initial.referenceSlotCount = 0;
        initial.pReferenceSlots = NULL;
        VkVideoCodingControlInfoKHR reset = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
        };
        d->CmdBeginVideoCodingKHR(d->cmd, &initial);
        d->CmdControlVideoCodingKHR(d->cmd, &reset);
        d->CmdEndVideoCodingKHR(d->cmd, &end);
    }
    d->CmdBeginVideoCodingKHR(d->cmd, &start);
    d->CmdDecodeVideoKHR(d->cmd, &decode);
    d->CmdEndVideoCodingKHR(d->cmd, &end);
    readback(d, o->dst);
    CHECK(d->EndCommandBuffer(d->cmd));
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &d->cmd,
    };
    CHECK(d->ResetFences(d->device, 1, &d->fence));
    CHECK(d->QueueSubmit(d->queue, 1, &submit, d->fence));
    d->in_flight = 1;
    CHECK(d->WaitForFences(d->device, 1, &d->fence, VK_TRUE, UINT64_C(15000000000)));
    d->in_flight = 0;
    d->initialized = 1;
    return 1;
}

int evq_av1_submit(evq_av1 *d, const void *picture, uint32_t picture_bytes,
                   const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                   uint32_t size, const uint8_t **output, evq_av1_error *err)
{
    if (err) *err = (evq_av1_error){0};
    NEED(output, "missing output");
    *output = NULL;
    NEED(d && !d->failed && picture && tiles && data && picture_bytes == sizeof(DXVA_PicParams_AV1) &&
         tile_bytes && tile_bytes % sizeof(DXVA_Tile_AV1) == 0 &&
         tile_bytes <= EVQ_TILES * sizeof(DXVA_Tile_AV1), "invalid DXVA submit");
    const DXVA_PicParams_AV1 *p = picture;
    evq_picture o;
    const char *why = evq_av1_translate(&o, &d->history, p, tiles, tile_bytes / sizeof(DXVA_Tile_AV1),
                                        size, d->size.width, d->size.height);
    if (why) return fail(err, why, -1);
    if (!d->device && !realize(d, err)) {
        d->failed = 1;
        return 0;
    }
    const uint32_t aligned = roundup(size, (uint32_t)d->align);
    memcpy(d->input.mapped, data, size);
    memset(d->input.mapped + size, 0, aligned - size);
    if (!parameters(d, p, err) || !run_picture(d, &o, aligned, err)) {
        d->failed = 1;
        return 0;
    }
    d->history = o.next;
    *output = d->output.mapped;
    return 1;
}

/* No logical device or video session is allocated during capability queries. */
int evq_av1_available(const evq_av1_adapter *adapter)
{
    evq_av1 *d = calloc(1, sizeof(*d));
    if (!d) return 0;
    int available = 0;
    if (choose_adapter(d, EVQ_AV1_VENUS_ONLY, adapter, NULL)) {
        uint32_t n = 0;
        if (d->EnumerateDeviceExtensionProperties(d->gpu, NULL, &n, NULL) == VK_SUCCESS && n && n <= 4096) {
            VkExtensionProperties *props = calloc(n, sizeof(*props));
            unsigned found = 0;
            if (props && d->EnumerateDeviceExtensionProperties(d->gpu, NULL, &n, props) == VK_SUCCESS) {
                for (unsigned i = 0; i < n; ++i) {
                    if (!strcmp(props[i].extensionName, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME)) found |= 1;
                    if (!strcmp(props[i].extensionName, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME)) found |= 2;
                    if (!strcmp(props[i].extensionName, VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME)) found |= 4;
                }
            }
            free(props);
            available = found == 7;
        }
    }
    evq_av1_close(d);
    return available;
}
