// Linux Vulkan 1.3 conformance probe for the optional Windows video processor.
// Exercise the patched production shader and descriptor lifetime on two array layers.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include <vulkan/vulkan.h>
#include "evq_nv12.h"

struct Dispatch {
    VkDevice dev;
    VkDevice device() const { return dev; }
#include "dispatch.h"
};

static void check(VkResult result, int line) {
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "NV12 probe line %d: VkResult %d\n", line, int(result));
        std::exit(2);
    }
}
#define CHECK(x) check((x), __LINE__)

static constexpr uint32_t W = 128, H = 128, pixels = W * H;
static constexpr uint32_t layers[] = { 7, 12 };
static constexpr VkFormat nv12 = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
static constexpr VkFormat bgra = VK_FORMAT_B8G8R8A8_UNORM;
static constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
    VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;

int main() {
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ic.pApplicationInfo = &app;
    VkInstance instance;
    CHECK(vkCreateInstance(&ic, nullptr, &instance));
    uint32_t n = 0;
    CHECK(vkEnumeratePhysicalDevices(instance, &n, nullptr));
    if (!n) return 2;
    std::vector<VkPhysicalDevice> devices(n);
    CHECK(vkEnumeratePhysicalDevices(instance, &n, devices.data()));
    auto gpu = devices[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    std::printf("GPU %s\n", props.deviceName);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families.data());
    uint32_t family = 0;
    while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    if (family == n) return 2;
    const float priority = 1;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceDynamicRenderingFeatures dyn = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
    dyn.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceSamplerYcbcrConversionFeatures yuv = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES, &dyn, VK_TRUE };
    const char* extensions[] = { "VK_KHR_video_queue", "VK_KHR_video_decode_queue", "VK_KHR_video_decode_av1" };
    VkDeviceCreateInfo dc = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &yuv };
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qci;
    dc.enabledExtensionCount = 3;
    dc.ppEnabledExtensionNames = extensions;
    VkDevice dev;
    CHECK(vkCreateDevice(gpu, &dc, nullptr, &dev));
    VkQueue queue;
    vkGetDeviceQueue(dev, family, 0, &queue);
    VkVideoDecodeAV1ProfileInfoKHR av1 = { VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR };
    av1.stdProfile = STD_VIDEO_AV1_PROFILE_MAIN;
    VkVideoProfileInfoKHR profile = { VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, &av1,
        VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
        VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR };
    VkVideoProfileListInfoKHR profiles = { VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR, nullptr, 1, &profile };
    VkPhysicalDeviceImageFormatInfo2 query = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        &profiles, nv12, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0 };
    VkSamplerYcbcrConversionImageFormatProperties count = {
        VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_IMAGE_FORMAT_PROPERTIES };
    VkImageFormatProperties2 supported = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &count };
    CHECK(vkGetPhysicalDeviceImageFormatProperties2(gpu, &query, &supported));

    // Same lifetime as PrepareNv12: no source image, descriptor pool,
    // command buffer or render target exists yet. Reject one creation on
    // purpose, discard that partial pipeline, then initialize a fresh one.
    using Pipeline = dxvk::evq::Nv12Pipeline<Dispatch>;
    Dispatch dispatch{dev};
    {
        Dispatch reject{dev};
        reject.vkCreateGraphicsPipelines = [](VkDevice, VkPipelineCache, uint32_t,
                const VkGraphicsPipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline* result) {
            *result = VK_NULL_HANDLE;
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        };
        Pipeline partial(&reject, count.combinedImageSamplerDescriptorCount);
        if (partial.init() != VK_ERROR_OUT_OF_DEVICE_MEMORY)
            return 2;
    }
    auto prepared = std::make_unique<Pipeline>(&dispatch, count.combinedImageSamplerDescriptorCount);
    CHECK(prepared->init());
    std::puts("NV12 pipeline retry passed before image creation");

    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mem);
    auto allocate = [&] (VkMemoryRequirements req, VkMemoryPropertyFlags flags) {
        VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size };
        for (; ai.memoryTypeIndex < mem.memoryTypeCount; ai.memoryTypeIndex++)
            if ((req.memoryTypeBits & (1u << ai.memoryTypeIndex)) &&
                (mem.memoryTypes[ai.memoryTypeIndex].propertyFlags & flags) == flags) break;
        if (ai.memoryTypeIndex == mem.memoryTypeCount) std::exit(2);
        VkDeviceMemory result;
        CHECK(vkAllocateMemory(dev, &ai, nullptr, &result));
        return result;
    };
    VkImage images[2];
    VkDeviceMemory memory[2];
    VkMemoryRequirements req;
    for (int i = 0; i < 2; i++) {
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ci.pNext = i ? nullptr : &profiles;
        ci.format = i ? bgra : nv12;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.extent = { W, H, 1 };
        ci.mipLevels = 1;
        ci.arrayLayers = i ? 1 : 14;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = i ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : usage;
        CHECK(vkCreateImage(dev, &ci, nullptr, &images[i]));
        vkGetImageMemoryRequirements(dev, images[i], &req);
        memory[i] = allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        CHECK(vkBindImageMemory(dev, images[i], memory[i], 0));
    }

    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = images[1];
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = bgra;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageView view;
    CHECK(vkCreateImageView(dev, &vi, nullptr, &view));
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = 11 * pixels;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer;
    CHECK(vkCreateBuffer(dev, &bi, nullptr, &buffer));
    vkGetBufferMemoryRequirements(dev, buffer, &req);
    auto storage = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkBindBufferMemory(dev, buffer, storage, 0));
    void* mapped = nullptr;
    CHECK(vkMapMemory(dev, storage, 0, VK_WHOLE_SIZE, 0, &mapped));
    auto data = static_cast<unsigned char*>(mapped);
    std::memset(data, 0, bi.size);
    VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family };
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(dev, &poolInfo, nullptr, &pool));
    VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
                                      pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cmd;
    CHECK(vkAllocateCommandBuffers(dev, &ca, &cmd));
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cmd, &begin));
    auto barrier = [&] (int i, uint32_t layer, VkImageLayout oldLayout, VkImageLayout newLayout,
                        VkAccessFlags src, VkAccessFlags dst) {
        VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.image = images[i];
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1 };
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.oldLayout = oldLayout;
        b.newLayout = newLayout;
        b.srcAccessMask = src;
        b.dstAccessMask = dst;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
    };
    int errors = 0;
    {
        auto& pipe = *prepared;
        dxvk::evq::Nv12Layer sets[2];
        for (int i = 0; i < 2; i++) {
            const uint32_t offset = i * (pixels + pixels / 2);
            for (int y = 12; y < 44; y++)
                for (int x = 8; x < 40; x++)
                    data[offset + W * y + x] = (i ? 64 : 32) + 2 * (x - 8) + 3 * (y - 12);
            for (uint32_t x = 0; x < pixels / 2; x += 2) {
                data[offset + pixels + x] = i ? 154 : 110;
                data[offset + pixels + x + 1] = i ? 107 : 149;
            }
            VkBufferImageCopy planes[2] = {};
            planes[0].bufferOffset = offset;
            planes[0].imageSubresource = { VK_IMAGE_ASPECT_PLANE_0_BIT, 0, layers[i], 1 };
            planes[0].imageExtent = { W, H, 1 };
            planes[1].bufferOffset = offset + pixels;
            planes[1].imageSubresource = { VK_IMAGE_ASPECT_PLANE_1_BIT, 0, layers[i], 1 };
            planes[1].imageExtent = { W / 2, H / 2, 1 };
            barrier(0, layers[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT);
            vkCmdCopyBufferToImage(cmd, buffer, images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, planes);
            barrier(0, layers[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            CHECK(pipe.bind(sets[i], images[0], layers[i]));
        }
        for (int i = 0; i < 2; i++) {
            barrier(1, 0, i ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, i ? VK_ACCESS_TRANSFER_READ_BIT : 0,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
            dxvk::evq::Nv12Params params = { { 8, 12, 32, 32 },
                { 1.f / W, 1.f / H, float(!i), float(!i) } };
            const VkViewport vp = { 5, 7, 64, 64, 0, 1 };
            pipe.draw(cmd, sets[i], view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, { W, H }, vp, params);
            barrier(1, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            VkBufferImageCopy out = {};
            out.bufferOffset = (3 + i * 4) * pixels;
            out.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            out.imageExtent = { W, H, 1 };
            vkCmdCopyImageToBuffer(cmd, images[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &out);
        }
        VkMemoryBarrier host = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                 VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                             1, &host, 0, nullptr, 0, nullptr);
        CHECK(vkEndCommandBuffer(cmd));
        VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        CHECK(vkQueueWaitIdle(queue));
        for (int i = 0; i < 2; i++) {
            int maximum = 0;
            for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
                auto coord = [] (int v) { return std::clamp(v * 0.5 - 0.25, 0., 31.); };
                double luma = (i ? 64 : 32) + 2 * coord(x) + 3 * coord(y);
                if (!i) luma = (luma - 16) * 255 / 219;
                double cb = i ? 26. : -18. * 255 / 224;
                double cr = i ? -21. : 21. * 255 / 224;
                double expected[] = {
                    luma + (i ? 1.772 : 1.8556) * cb,
                    luma - (i ? .714136 : .468124) * cr - (i ? .344136 : .187324) * cb,
                    luma + (i ? 1.402 : 1.5748) * cr, 255 };
                auto pixel = data + (3 + i * 4) * pixels + 4 * ((y + 7) * W + x + 5);
                for (int c = 0; c < 4; c++) {
                    int delta = std::abs(int(pixel[c]) - int(std::round(std::clamp(expected[c], 0., 255.))));
                    maximum = std::max(maximum, delta);
                    if (delta > 1) errors++;
                }
            }
            std::printf("NV12 layer=%u %s pixels=4096 max_delta=%d\n", layers[i],
                        i ? "full-BT601" : "studio-BT709", maximum);
            pipe.release(sets[i]);
        }
    }
    prepared.reset();
    vkDestroyCommandPool(dev, pool, nullptr);
    vkUnmapMemory(dev, storage);
    vkDestroyBuffer(dev, buffer, nullptr);
    vkFreeMemory(dev, storage, nullptr);
    vkDestroyImageView(dev, view, nullptr);
    for (int i = 0; i < 2; i++) {
        vkDestroyImage(dev, images[i], nullptr);
        vkFreeMemory(dev, memory[i], nullptr);
    }
    vkDestroyDevice(dev, nullptr);
    vkDestroyInstance(instance, nullptr);
    return errors ? 1 : 0;
}
