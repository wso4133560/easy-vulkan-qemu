/* DXVA AV1 -> KHR_video_decode_av1. The reference path owns its device.
 * GPU output borrows a DXVK device and a dedicated video + transfer queue. */
#include "av1.h"
#include "pipeline.h"
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <dlfcn.h>
#endif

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
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) X(CmdCopyImageToBuffer) X(CmdCopyImage) \
    X(CmdBeginVideoCodingKHR) X(CmdControlVideoCodingKHR) X(CmdDecodeVideoKHR) X(CmdEndVideoCodingKHR) \
    X(CreateFence) X(DestroyFence) X(ResetFences) X(QueueSubmit) X(WaitForFences) X(QueueWaitIdle) X(GetFenceStatus)

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t *mapped;
    VkDeviceSize capacity;
} mapped_buffer;

typedef struct {
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    mapped_buffer input;
    int pending;
    evq_av1_target target;
} evq_frame;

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
    evq_av1_gpu external;
    enum evq_av1_output request, path;
    evq_frame slots[EVQ_INFLIGHT], *current;
    uint32_t index, depth;
    evq_surface_set surfaces;
    evq_av1_target array;
    mapped_buffer output, small_inputs;
    VkDeviceSize align, offset_align;
    evq_sequence seq;
    evq_history history;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    evq_av1_observer observer;
    void *user;
    int borrowed, initialized, failed;
};

void evq_av1_observe(evq_av1 *d, evq_av1_observer observer, void *user)
{
    if (d) {
        d->observer = observer;
        d->user = user;
    }
}

static void observe(evq_av1 *d, enum evq_av1_event event, int begin)
{
    if (d->observer) d->observer(d->user, event, begin);
}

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
    d->offset_align = caps.minBitstreamBufferOffsetAlignment;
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
            props[i].imageType == VK_IMAGE_TYPE_2D &&
            (props[i].imageUsageFlags & EVQ_IMAGE_USAGE) == EVQ_IMAGE_USAGE) found = 1;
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
    if (d->external.device)
        d->device = d->external.device;
    else
        CHECK(d->CreateDevice(d->gpu, &ci, NULL, &d->device));
#define FETCH(fn) d->fn = (PFN_vk##fn)d->GetDeviceProcAddr(d->device, "vk" #fn); NEED(d->fn, "vk" #fn);
    DEVICE_FUNCTIONS(FETCH)
#undef FETCH
    if (d->external.device)
        d->queue = d->external.queue;
    else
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
    b->capacity = bytes;
    return 1;
}

static int dpb_create(evq_av1 *d, const evq_av1_target *target, evq_av1_error *err)
{
    uint32_t layers = EVQ_DPB;
    if (d->path == EVQ_OUTPUT_DIRECT) {
        d->array = *target;
        if (d->array.retain) d->array.retain(d->array.owner);
        d->image = target->image;
        layers = target->layers;
    } else {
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
    }
    /* A borrowed decoder array may also be sampled. The DPB view is
     * video-only. Its separate graphics view owns the YCbCr conversion. */
    VkImageViewUsageCreateInfo video = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = EVQ_VIDEO_USAGE,
    };
    VkImageViewCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = &video, .image = d->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, .format = EVQ_NV12,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers},
    };
    CHECK(d->CreateImageView(d->device, &view, NULL, &d->view));
    return 1;
}

static int frame_create(evq_av1 *d, evq_frame *f, evq_av1_error *err)
{
    if (!d->external.device &&
        !make_buffer(d, &f->input, roundup(EVQ_BITSTREAM, (uint32_t)d->align), 1, err)) return 0;
    VkCommandPoolCreateInfo pool = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family,
    };
    CHECK(d->CreateCommandPool(d->device, &pool, NULL, &f->pool));
    VkCommandBufferAllocateInfo cmd = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = f->pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    CHECK(d->AllocateCommandBuffers(d->device, &cmd, &f->cmd));
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(d->CreateFence(d->device, &fence, NULL, &f->fence));
    return 1;
}

static int realize(evq_av1 *d, const evq_av1_target *target, evq_av1_error *err)
{
    if (!device_create(d, err) || !bind_session(d, err) || !dpb_create(d, target, err)) return 0;
    if (!target && !make_buffer(d, &d->output, d->size.width * d->size.height * 3 / 2, 0, err))
        return 0;
    d->depth = d->path >= EVQ_OUTPUT_ASYNC ? EVQ_INFLIGHT : 1;
    /* Materialize extra bitstream slots only when the pipeline fills. */
    return frame_create(d, &d->slots[0], err);
}

int evq_av1_attach(evq_av1 *d, const evq_av1_gpu *gpu, enum evq_av1_output mode, evq_av1_error *err)
{
    if (err) *err = (evq_av1_error){0};
    NEED(d && d->borrowed && !d->failed && !d->device && !d->external.device &&
         gpu && gpu->device && gpu->queue && gpu->family == d->family &&
         !!gpu->lock == !!gpu->unlock && mode >= EVQ_OUTPUT_COPY && mode <= EVQ_OUTPUT_DIRECT,
         "invalid external video device");
    d->external = *gpu;
    d->request = mode;
    return 1;
}

enum evq_av1_output evq_av1_output_mode(const evq_av1 *d)
{
    return d ? d->path : EVQ_OUTPUT_CPU;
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
        (!(flags & EVQ_AV1_DEFER_RESOURCES) && !realize(d, NULL, err))) {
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

static void release_target(evq_av1_target *t)
{
    if (t->release) t->release(t->owner);
    *t = (evq_av1_target){0};
}

static int retire(evq_av1 *d, evq_frame *f, evq_av1_error *err)
{
    if (!f->pending) return 1;
    enum evq_av1_event event = d->depth == 1 ? EVQ_FENCE : EVQ_RETIRE;
    observe(d, event, 1);
    VkResult result = d->depth == 1 ? VK_NOT_READY : d->GetFenceStatus(d->device, f->fence);
    if (result == VK_NOT_READY)
        result = d->WaitForFences(d->device, 1, &f->fence, VK_TRUE, UINT64_C(15000000000));
    observe(d, event, 0);
    if (result != VK_SUCCESS) {
        d->failed = 1;
        return fail(err, "completion fence", result);
    }
    f->pending = 0;
    release_target(&f->target);
    return 1;
}

int evq_av1_drain(evq_av1 *d, evq_av1_error *err)
{
    if (err) *err = (evq_av1_error){0};
    NEED(d, "missing decoder");
    for (unsigned i = 0; i < d->depth; i++)
        if (!retire(d, &d->slots[i], err)) return 0;
    return 1;
}

static void release_dpb(evq_av1 *d)
{
    if (d->view) d->DestroyImageView(d->device, d->view, NULL);
    if (d->path == EVQ_OUTPUT_DIRECT) release_target(&d->array);
    else if (d->image) d->DestroyImage(d->device, d->image, NULL);
    if (d->image_memory) d->FreeMemory(d->device, d->image_memory, NULL);
    d->image = VK_NULL_HANDLE;
    d->view = VK_NULL_HANDLE;
    d->image_memory = VK_NULL_HANDLE;
}

int evq_av1_restart(evq_av1 *d, uint32_t width, uint32_t height)
{
    if (!d || !d->device || d->failed || width != d->size.width || height != d->size.height ||
        !evq_av1_drain(d, NULL))
        return 0;
    evq_av1_observe(d, NULL, NULL);
    if (d->path == EVQ_OUTPUT_DIRECT) release_dpb(d);
    d->surfaces = (evq_surface_set){0};
    d->index = 0;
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

uint64_t evq_av1_input_bytes(const evq_av1 *d)
{
    if (!d) return 0;
    uint64_t bytes = d->small_inputs.capacity;
    for (unsigned i = 0; i < d->depth; i++) bytes += d->slots[i].input.capacity;
    return bytes;
}

static int reserve_input(evq_av1 *d, evq_frame *slot, uint32_t size, evq_av1_error *err)
{
    uint32_t capacity = evq_bitstream_capacity(size, (uint32_t)d->align);
    NEED(capacity && !slot->pending, "invalid bitstream reservation");
    if (slot->input.capacity >= capacity) return 1;

    /* Each in-flight picture owns a disjoint range until its fence retires.
     * A large packet promotes only that slot, leaving the other readers alone. */
    uint32_t stride = evq_bitstream_stride(d->depth, capacity, d->offset_align);
    mapped_buffer *out = stride ? &d->small_inputs : &slot->input;
    if (stride && out->buffer) return 1;
    mapped_buffer next = {0};
    observe(d, EVQ_INPUT, 1);
    int ok = make_buffer(d, &next, stride ? d->depth * stride : capacity, 1, err);
    if (ok) {
        release_buffer(d, out);
        *out = next;
        if (!stride && d->small_inputs.buffer) {
            unsigned private_slots = 0;
            for (unsigned i = 0; i < d->depth; i++)
                private_slots += d->slots[i].input.buffer != VK_NULL_HANDLE;
            if (private_slots == d->depth) {
                release_buffer(d, &d->small_inputs);
                d->small_inputs = (mapped_buffer){0};
            }
        }
    } else {
        release_buffer(d, &next);
    }
    observe(d, EVQ_INPUT, 0);
    return ok;
}

void evq_av1_close(evq_av1 *d)
{
    if (!d) return;
    if (!evq_av1_drain(d, NULL)) {
        /* A failed wait still leaves submitted objects owned by the queue.
         * Only drain that queue, and only on final error recovery. */
        if (d->external.lock) d->external.lock(d->external.user);
        d->QueueWaitIdle(d->queue);
        if (d->external.unlock) d->external.unlock(d->external.user);
    }
    for (unsigned i = 0; i < d->depth; i++) {
        evq_frame *f = &d->slots[i];
        if (f->fence) d->DestroyFence(d->device, f->fence, NULL);
        if (f->pool) d->DestroyCommandPool(d->device, f->pool, NULL);
        release_buffer(d, &f->input);
        release_target(&f->target);
    }
    if (d->parameters) d->DestroyVideoSessionParametersKHR(d->device, d->parameters, NULL);
    if (d->session) d->DestroyVideoSessionKHR(d->device, d->session, NULL);
    for (unsigned i = 0; i < d->binding_count; ++i)
        if (d->bindings[i]) d->FreeMemory(d->device, d->bindings[i], NULL);
    free(d->bindings);
    release_dpb(d);
    release_buffer(d, &d->small_inputs);
    release_buffer(d, &d->output);
    if (d->device && !d->external.device && d->DestroyDevice) d->DestroyDevice(d->device, NULL);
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
    /* Do not retire session parameters still referenced by another slot. */
    if (d->parameters) {
        if (!evq_av1_drain(d, err)) return 0;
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
static VkImageMemoryBarrier image_barrier(VkImage image, uint32_t first, uint32_t count,
                                          VkImageLayout before, VkImageLayout after)
{
    return (VkImageMemoryBarrier){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = before == VK_IMAGE_LAYOUT_UNDEFINED ? 0 :
                         VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = before, .newLayout = after,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, count},
    };
}

static void transition(evq_av1 *d, VkImage image, uint32_t first, uint32_t count,
                       VkImageLayout before, VkImageLayout after)
{
    const VkImageMemoryBarrier barrier = image_barrier(image, first, count, before, after);
    d->CmdPipelineBarrier(d->current->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          0, 0, NULL, 0, NULL, 1, &barrier);
}

/* Only the referenced array slices and destination participate. Batch their
 * disjoint transitions in one Venus command per boundary. */
static void transition_pictures(evq_av1 *d, const VkVideoPictureResourceInfoKHR *resources,
                                uint32_t count, VkImageLayout before, VkImageLayout after)
{
    VkImageMemoryBarrier barriers[EVQ_DPB];
    for (uint32_t i = 0; i < count; ++i)
        barriers[i] = image_barrier(d->image, resources[i].baseArrayLayer, 1, before, after);
    d->CmdPipelineBarrier(d->current->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          0, 0, NULL, 0, NULL, count, barriers);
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
    transition(d, d->image, layer, 1, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    d->CmdCopyImageToBuffer(d->current->cmd, d->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            d->output.buffer, 2, copies);
    transition(d, d->image, layer, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR);
    VkMemoryBarrier host = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    d->CmdPipelineBarrier(d->current->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                          0, 1, &host, 0, NULL, 0, NULL);
}

/* One transfer, with both NV12 planes on the video queue. The chroma
 * extent is in plane texels, not in luma bytes. Never touch padded pixels. */
static void copy_output(evq_av1 *d, uint32_t layer, const evq_av1_target *target)
{
    const VkImageCopy copies[2] = {
        {.srcSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, layer, 1},
         .dstSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, target->layer, 1},
         .extent = {d->size.width, d->size.height, 1}},
        {.srcSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, layer, 1},
         .dstSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, target->layer, 1},
         .extent = {d->size.width / 2, d->size.height / 2, 1}},
    };
    transition(d, d->image, layer, 1, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(d, target->image, target->layer, 1, target->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    d->CmdCopyImage(d->current->cmd, d->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target->image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, copies);
    transition(d, target->image, target->layer, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, target->layout);
    transition(d, d->image, layer, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR);
}

static int run_picture(evq_av1 *d, const evq_picture *o, VkBuffer src, VkDeviceSize offset, uint32_t bytes,
                       const evq_av1_target *target, evq_av1_error *err)
{
    VkVideoPictureResourceInfoKHR resource[8];
    VkVideoDecodeAV1DpbSlotInfoKHR dpb[8];
    VkVideoReferenceSlotInfoKHR slots[8];
    const unsigned n = o->ref_count;
    const int direct = d->path == EVQ_OUTPUT_DIRECT;
    if (direct) {
        uint32_t live = 0;
        for (unsigned i = 0; i < EVQ_DPB; ++i)
            if (i != o->dst && o->next.logical[i] != EVQ_UNUSED) live |= 1u << i;
        NEED(evq_surface_accept(&d->surfaces, target, o->dst, live), "DPB output alias");
    }
    for (unsigned i = 0; i <= n; ++i) {
        unsigned id = i == n ? o->dst : o->slots[i];
        resource[i] = (VkVideoPictureResourceInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
            .codedExtent = d->size, .imageViewBinding = d->view,
            .baseArrayLayer = direct ? d->surfaces.layers[id] : id,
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
        .srcBuffer = src, .srcBufferOffset = offset, .srcBufferRange = bytes,
        .dstPictureResource = resource[n],
        .pSetupReferenceSlot = &setup, .referenceSlotCount = n, .pReferenceSlots = n ? slots : NULL,
    };
    VkVideoEndCodingInfoKHR end = {.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR};
    VkCommandBufferBeginInfo cb = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    CHECK(d->ResetCommandPool(d->device, d->current->pool, 0));
    CHECK(d->BeginCommandBuffer(d->current->cmd, &cb));
    if (!d->initialized) {
        if (!direct)
            transition(d, d->image, 0, EVQ_DPB, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR);
        VkVideoBeginCodingInfoKHR initial = start;
        initial.referenceSlotCount = 0;
        initial.pReferenceSlots = NULL;
        VkVideoCodingControlInfoKHR reset = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
        };
        d->CmdBeginVideoCodingKHR(d->current->cmd, &initial);
        d->CmdControlVideoCodingKHR(d->current->cmd, &reset);
        d->CmdEndVideoCodingKHR(d->current->cmd, &end);
    }
    if (direct)
        transition_pictures(d, resource, n + 1, target->layout, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR);
    d->CmdBeginVideoCodingKHR(d->current->cmd, &start);
    d->CmdDecodeVideoKHR(d->current->cmd, &decode);
    d->CmdEndVideoCodingKHR(d->current->cmd, &end);
    if (direct) {
        transition_pictures(d, resource, n + 1, VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR, target->layout);
    } else if (target) {
        copy_output(d, o->dst, target);
    } else {
        readback(d, o->dst);
    }
    CHECK(d->EndCommandBuffer(d->current->cmd));
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &d->current->cmd,
    };
    const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo timeline = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    if (target) {
        timeline.waitSemaphoreValueCount = timeline.signalSemaphoreValueCount = 1;
        timeline.pWaitSemaphoreValues = &target->ready;
        timeline.pSignalSemaphoreValues = &target->done;
        submit.pNext = &timeline;
        submit.waitSemaphoreCount = submit.signalSemaphoreCount = 1;
        submit.pWaitSemaphores = target->ready_timeline ? &target->ready_timeline : &target->timeline;
        submit.pSignalSemaphores = &target->timeline;
        submit.pWaitDstStageMask = &wait;
    }
    evq_frame *f = d->current;
    CHECK(d->ResetFences(d->device, 1, &f->fence));
    observe(d, EVQ_QUEUE, 1);
    if (d->external.lock) d->external.lock(d->external.user);
    VkResult result = d->QueueSubmit(d->queue, 1, &submit, f->fence);
    if (d->external.unlock) d->external.unlock(d->external.user);
    observe(d, EVQ_QUEUE, 0);
    if (result != VK_SUCCESS) return fail(err, "video queue submit", result);
    f->pending = 1;
    if (target) {
        f->target = *target;
        if (target->retain) target->retain(target->owner);
    }
    if (d->depth == 1 && !retire(d, f, err)) return 0;
    d->index = (d->index + 1) % d->depth;
    d->initialized = 1;
    return 1;
}

static int submit(evq_av1 *d, const void *picture, uint32_t picture_bytes,
                   const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                   uint32_t size, const uint8_t **output, const evq_av1_target *target, evq_av1_error *err)
{
    if (err) *err = (evq_av1_error){0};
    if (output) *output = NULL;
    NEED(d && (target ? d->external.device != VK_NULL_HANDLE : output && !d->external.device),
         "missing or mismatched output");
    NEED(d && !d->failed && picture && tiles && data && picture_bytes == sizeof(DXVA_PicParams_AV1) &&
         tile_bytes && tile_bytes % sizeof(DXVA_Tile_AV1) == 0 &&
         tile_bytes <= EVQ_TILES * sizeof(DXVA_Tile_AV1), "invalid DXVA submit");
    const DXVA_PicParams_AV1 *p = picture;
    evq_picture o;
    const char *why = evq_av1_translate(&o, &d->history, p, tiles, tile_bytes / sizeof(DXVA_Tile_AV1),
                                        size, d->size.width, d->size.height);
    if (why) return fail(err, why, -1);
    if (target) {
        enum evq_av1_output path = evq_target_path(target, d->size, d->extent, d->request);
        NEED(path, "incompatible video output");
        if (d->device && path != d->path) {
            NEED(evq_valid_rebind(d->path, path, d->initialized), "cannot change live video output");
            release_dpb(d);
        }
        d->path = path;
    }
    if (!d->device) {
        observe(d, EVQ_REALIZE, 1);
        if (!realize(d, target, err)) {
            d->failed = 1;
            return 0;
        }
        observe(d, EVQ_REALIZE, 0);
    }
    d->current = &d->slots[d->index];
    if (!retire(d, d->current, err) ||
        (!d->current->pool && !frame_create(d, d->current, err)) ||
        (!d->view && !dpb_create(d, target, err)) ||
        (target && !reserve_input(d, d->current, size, err))) {
        d->failed = 1;
        return 0;
    }
    const uint32_t aligned = roundup(size, (uint32_t)d->align);
    mapped_buffer *input = &d->current->input;
    VkDeviceSize offset = 0;
    if (!input->buffer) {
        input = &d->small_inputs;
        offset = d->index * EVQ_SMALL_INPUT;
    }
    memcpy(input->mapped + offset, data, size);
    memset(input->mapped + offset + size, 0, aligned - size);
    if (!parameters(d, p, err) || !run_picture(d, &o, input->buffer, offset, aligned, target, err)) {
        d->failed = 1;
        return 0;
    }
    d->history = o.next;
    if (output) *output = d->output.mapped;
    return 1;
}

int evq_av1_submit(evq_av1 *d, const void *picture, uint32_t picture_bytes,
                   const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                   uint32_t size, const uint8_t **output, evq_av1_error *err)
{
    return submit(d, picture, picture_bytes, tiles, tile_bytes, data, size, output, NULL, err);
}

int evq_av1_submit_gpu(evq_av1 *d, const void *picture, uint32_t picture_bytes,
                       const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                       uint32_t size, const evq_av1_target *target, evq_av1_error *err)
{
    return submit(d, picture, picture_bytes, tiles, tile_bytes, data, size, NULL, target, err);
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
