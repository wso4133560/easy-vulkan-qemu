/* Real, independent graphics consumer for the optional Linux replay test.
 * Readback is a test oracle after graphics has waited for the video signal.
 * The decoder itself must never map or read back its decoded surface. */
#include "av1_gpu.h"
#define TEST_NV12 VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
#define VK_TEST(call) do { VkResult rc_ = (call); if (rc_ != VK_SUCCESS) { \
    fprintf(stderr, "replay: %s failed: %d\n", #call, rc_); return 0; } } while (0)

static struct {
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkDevice dev;
    VkQueue gfx, video;
    VkDeviceMemory image_mem, buffer_mem;
    VkImage image;
    VkBuffer read;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore semaphore;
    uint8_t *mapped;
    uint32_t w, h, submitted, retained, maximum, rebind;
    enum evq_av1_output mode;
    evq_av1_target t;
} test;

static void retain(void *owner)
{
    if (owner != &test) abort();
    if (++test.retained > test.maximum) test.maximum = test.retained;
}

static void release(void *owner)
{
    if (owner != &test || !test.retained) abort();
    --test.retained;
}

static int test_alloc(VkMemoryRequirements r, VkMemoryPropertyFlags props, VkDeviceMemory *memory)
{
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(test.gpu, &mem);
    for (unsigned i = 0; i < mem.memoryTypeCount; ++i) {
        if (!(r.memoryTypeBits & (1u << i)) || (mem.memoryTypes[i].propertyFlags & props) != props)
            continue;
        VkMemoryAllocateInfo ci = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                    .allocationSize = r.size, .memoryTypeIndex = i};
        VK_TEST(vkAllocateMemory(test.dev, &ci, NULL, memory));
        return 1;
    }
    return 0;
}

static int graphics_transfer(uint32_t layer, int first)
{
    const uint32_t width = test.w, height = test.h;
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK_TEST(vkResetCommandPool(test.dev, test.pool, 0));
    VK_TEST(vkBeginCommandBuffer(test.cmd, &begin));
    if (first) {
        const VkImageMemoryBarrier b = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = test.image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, test.t.layers},
        };
        vkCmdPipelineBarrier(test.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, NULL, 0, NULL, 1, &b);
    } else {
        const VkBufferImageCopy regions[2] = {
            {.imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, layer, 1},
             .imageExtent = {width, height, 1}},
            {.bufferOffset = width * height, .imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, layer, 1},
             .imageExtent = {width / 2, height / 2, 1}},
        };
        vkCmdCopyImageToBuffer(test.cmd, test.image, VK_IMAGE_LAYOUT_GENERAL, test.read, 2, regions);
        const VkMemoryBarrier host = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        };
        vkCmdPipelineBarrier(test.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &host, 0, NULL, 0, NULL);
    }
    VK_TEST(vkEndCommandBuffer(test.cmd));
    uint64_t ready = test.t.done + 1;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkTimelineSemaphoreSubmitInfo timeline = {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = first ? 0 : 1, .pWaitSemaphoreValues = &test.t.done,
        .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &ready,
    };
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
        .waitSemaphoreCount = first ? 0 : 1, .pWaitSemaphores = &test.semaphore, .pWaitDstStageMask = &stage,
        .commandBufferCount = 1, .pCommandBuffers = &test.cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &test.semaphore,
    };
    VK_TEST(vkResetFences(test.dev, 1, &test.fence));
    VK_TEST(vkQueueSubmit(test.gfx, 1, &submit, test.fence));
    VK_TEST(vkWaitForFences(test.dev, 1, &test.fence, VK_TRUE, UINT64_C(15000000000)));
    test.t.ready = ready;
    test.t.done = ready + 1;
    return 1;
}

static int gpu_open(evq_av1 **out, uint32_t w, uint32_t h, unsigned flags, evq_av1_error *err)
{
    const char *mode = getenv("EVQ_REPLAY_OUTPUT");
    if (!mode) return 0;
    test.rebind = !strcmp(mode, "rebind");
    test.mode = !strcmp(mode, "copy") ? EVQ_OUTPUT_COPY : !strcmp(mode, "async") ? EVQ_OUTPUT_ASYNC :
                (test.rebind || !strcmp(mode, "direct")) ? EVQ_OUTPUT_DIRECT : EVQ_OUTPUT_CPU;
    if (!test.mode) return 0;
    test.w = w;
    test.h = h;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VK_TEST(vkCreateInstance(&ic, NULL, &test.instance));
    VkPhysicalDevice devices[32];
    uint32_t count = 32;
    VK_TEST(vkEnumeratePhysicalDevices(test.instance, &count, devices));
    if (!count) return 0;
    test.gpu = devices[0];
    VkQueueFamilyProperties2 families[64];
    VkQueueFamilyVideoPropertiesKHR videos[64];
    count = 64;
    for (unsigned i = 0; i < count; ++i) {
        videos[i] = (VkQueueFamilyVideoPropertiesKHR){.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR};
        families[i] = (VkQueueFamilyProperties2){.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, .pNext = &videos[i]};
    }
    vkGetPhysicalDeviceQueueFamilyProperties2(test.gpu, &count, families);
    uint32_t q[2] = {UINT32_MAX, UINT32_MAX};
    for (unsigned i = 0; i < count; ++i) {
        VkQueueFlags needed = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_VIDEO_DECODE_BIT_KHR;
        VkQueueFlags family = families[i].queueFamilyProperties.queueFlags;
        if (q[0] == UINT32_MAX && (family & VK_QUEUE_GRAPHICS_BIT)) q[0] = i;
        if (q[1] == UINT32_MAX && (family & needed) == needed &&
            (videos[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR)) q[1] = i;
    }
    if (q[0] == UINT32_MAX || q[1] == UINT32_MAX || q[0] == q[1]) return 0;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queues[2];
    for (unsigned i = 0; i < 2; i++)
        queues[i] = (VkDeviceQueueCreateInfo){
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = q[i],
            .queueCount = 1, .pQueuePriorities = &priority,
        };
    VkPhysicalDeviceTimelineSemaphoreFeatures features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = VK_TRUE,
    };
    const char *extensions[] = {VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME,
                                VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME};
    VkDeviceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features,
        .queueCreateInfoCount = 2, .pQueueCreateInfos = queues,
        .enabledExtensionCount = 3, .ppEnabledExtensionNames = extensions,
    };
    VK_TEST(vkCreateDevice(test.gpu, &ci, NULL, &test.dev));
    vkGetDeviceQueue(test.dev, q[0], 0, &test.gfx);
    vkGetDeviceQueue(test.dev, q[1], 0, &test.video);
    VkVideoDecodeAV1ProfileInfoKHR av1 = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR, .stdProfile = STD_VIDEO_AV1_PROFILE_MAIN,
    };
    VkVideoProfileInfoKHR profile = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, .pNext = &av1,
        .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
        .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
        .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
        .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
    };
    VkVideoProfileListInfoKHR profiles = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, .profileCount = 1, .pProfiles = &profile,
    };
    VkImageCreateInfo image = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType = VK_IMAGE_TYPE_2D, .format = TEST_NV12, .extent = {(w+15) & ~15u, (h+15) & ~15u, 1},
        .mipLevels = 1, .arrayLayers = 32, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .sharingMode = VK_SHARING_MODE_CONCURRENT,
        .queueFamilyIndexCount = 2, .pQueueFamilyIndices = q,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
    };
    if (test.mode == EVQ_OUTPUT_DIRECT) {
        /* RTX 3080 reports imageCreateFlags=0 for this video profile. */
        image.flags = 0;
        image.pNext = &profiles;
        image.usage |= VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;
    }
    VK_TEST(vkCreateImage(test.dev, &image, NULL, &test.image));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(test.dev, test.image, &r);
    if (!test_alloc(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &test.image_mem)) return 0;
    VK_TEST(vkBindImageMemory(test.dev, test.image, test.image_mem, 0));
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = w*h*3/2, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    VK_TEST(vkCreateBuffer(test.dev, &bi, NULL, &test.read));
    vkGetBufferMemoryRequirements(test.dev, test.read, &r);
    if (!test_alloc(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &test.buffer_mem)) return 0;
    VK_TEST(vkBindBufferMemory(test.dev, test.read, test.buffer_mem, 0));
    void *mapped = NULL;
    VK_TEST(vkMapMemory(test.dev, test.buffer_mem, 0, VK_WHOLE_SIZE, 0, &mapped));
    test.mapped = mapped;
    VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = q[0]};
    VK_TEST(vkCreateCommandPool(test.dev, &pool, NULL, &test.pool));
    VkCommandBufferAllocateInfo cmd = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = test.pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VK_TEST(vkAllocateCommandBuffers(test.dev, &cmd, &test.cmd));
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_TEST(vkCreateFence(test.dev, &fence, NULL, &test.fence));
    VkSemaphoreTypeCreateInfo type = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
    };
    VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
    VK_TEST(vkCreateSemaphore(test.dev, &sem, NULL, &test.semaphore));
    test.t = (evq_av1_target){.image = test.image, .size = {image.extent.width, image.extent.height},
              .layers = image.arrayLayers, .format = image.format, .usage = image.usage, .flags = image.flags,
              .layout = VK_IMAGE_LAYOUT_GENERAL, .concurrent = 1, .timeline = test.semaphore,
              .owner = &test, .retain = retain, .release = release};
    evq_av1_adapter adapter = {test.instance, test.gpu};
    evq_av1_gpu gpu = {.device = test.dev, .queue = test.video, .family = q[1]};
    if (!graphics_transfer(0, 1) ||
        !evq_av1_open_on(out, w, h, flags | EVQ_AV1_DEFER_RESOURCES, &adapter, err) ||
        !evq_av1_attach(*out, &gpu, test.mode, err)) return 0;
    fprintf(stderr, "output=%s gfx=%u video=%u\n", mode, q[0], q[1]);
    return 1;
}

static int gpu_submit(evq_av1 *d, const uint8_t *pic, uint32_t pic_bytes,
                      const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                      uint32_t size, const uint8_t **output, evq_av1_error *err)
{
    test.t.layer = pic[16];
    if (!evq_av1_submit_gpu(d, pic, pic_bytes, tiles, tile_bytes, data, size, &test.t, err) ||
        evq_av1_output_mode(d) != (test.t.shared ? EVQ_OUTPUT_ASYNC : test.mode) || !graphics_transfer(test.t.layer, 0)) return 0;
    ++test.submitted;
    *output = test.mapped;
    return 1;
}

static int gpu_close(void)
{
    if (test.dev) {
        vkDeviceWaitIdle(test.dev);
        if (test.mapped) vkUnmapMemory(test.dev, test.buffer_mem);
        vkDestroyCommandPool(test.dev, test.pool, NULL);
        vkDestroyFence(test.dev, test.fence, NULL);
        vkDestroySemaphore(test.dev, test.semaphore, NULL);
        vkDestroyBuffer(test.dev, test.read, NULL);
        vkDestroyImage(test.dev, test.image, NULL);
        vkFreeMemory(test.dev, test.image_mem, NULL);
        vkFreeMemory(test.dev, test.buffer_mem, NULL);
        vkDestroyDevice(test.dev, NULL);
    }
    if (test.instance) vkDestroyInstance(test.instance, NULL);
    fprintf(stderr, "retained=%u max=%u\n", test.retained, test.maximum);
    return !test.retained && (test.submitted < 3 || test.maximum ==
        (test.mode == EVQ_OUTPUT_COPY ? 1u : test.mode == EVQ_OUTPUT_ASYNC ? 3u : 4u));
}
