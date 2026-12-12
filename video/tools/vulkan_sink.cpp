#include "vulkan_sink.hpp"
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>
#include <unistd.h>

// Use the same driver ABI as the NVDEC backend, without requiring nvcc.
extern "C" {
tcuCtxGetCurrent cuCtxGetCurrent;
tcuCtxGetDevice cuCtxGetDevice;
tcuCtxPushCurrent_v2 cuCtxPushCurrent_v2;
tcuCtxPopCurrent_v2 cuCtxPopCurrent_v2;
tcuDeviceGetUuid cuDeviceGetUuid;
tcuStreamCreate cuStreamCreate;
tcuStreamDestroy_v2 cuStreamDestroy_v2;
tcuStreamSynchronize cuStreamSynchronize;
tcuMemcpy2DAsync_v2 cuMemcpy2DAsync_v2;
tcuImportExternalMemory cuImportExternalMemory;
tcuExternalMemoryGetMappedMipmappedArray cuExternalMemoryGetMappedMipmappedArray;
tcuMipmappedArrayGetLevel cuMipmappedArrayGetLevel;
tcuMipmappedArrayDestroy cuMipmappedArrayDestroy;
tcuDestroyExternalMemory cuDestroyExternalMemory;
tcuImportExternalSemaphore cuImportExternalSemaphore;
tcuSignalExternalSemaphoresAsync cuSignalExternalSemaphoresAsync;
tcuWaitExternalSemaphoresAsync cuWaitExternalSemaphoresAsync;
tcuDestroyExternalSemaphore cuDestroyExternalSemaphore;
}

namespace evq::video {
namespace {
void check(int rc, const char* call) {
    if (rc) throw std::runtime_error(std::string(call) + ": " + std::to_string(rc));
}
#define TRY(cmd) check((cmd), #cmd)
template<class T> T info(VkStructureType type, const void* next = nullptr) {
    T v{};
    v.sType = type;
    v.pNext = const_cast<void*>(next);
    return v;
}
constexpr auto opaque = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
constexpr auto opaque_sem = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
struct Plane {
    VkImage image{};
    VkImageView view{};
    VkDeviceMemory memory{};
    CUexternalMemory imported{};
    CUmipmappedArray mip{};
    CUarray array{};
    VkExtent3D extent{};
};
struct Sync {
    VkSemaphore vk{};
    CUexternalSemaphore cu{};
};
struct Buffer {
    VkBuffer handle{};
    VkDeviceMemory memory{};
};
} // namespace

struct VulkanSink::Impl {
    std::vector<std::uint32_t> code;
    const bool verify;
    CUcontext context{};
    CUstream stream{};
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceMemoryProperties properties{};
    VkDevice device{};
    std::uint32_t family{};
    VkQueue queue{};
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    VkSampler sampler{};
    VkDescriptorSetLayout layout{};
    VkDescriptorPool descriptors{};
    VkDescriptorSet set{};
    VkPipelineLayout pipeline_layout{};
    VkShaderModule shader{};
    VkPipeline pipeline{};
    FrameLayout frame{};
    Plane y, uv;
    Buffer rgb, check_buffer;
    Sync writable, filled;
    void* pixels{};
    std::vector<std::uint8_t> cached_copy;
    std::size_t verification_bytes{};

    Impl(const std::string& path, bool compare) : verify(compare) {
        std::ifstream is(path, std::ios::binary | std::ios::ate);
        const auto bytes = is.tellg();
        if (!is || bytes <= 0 || bytes > 1024 * 1024 || bytes % 4)
            throw std::invalid_argument("invalid SPIR-V file");
        code.resize(std::size_t(bytes) / 4);
        if (!is.seekg(0).read(reinterpret_cast<char*>(code.data()), bytes) ||
            code[0] != 0x07230203u)
            throw std::invalid_argument("invalid SPIR-V module");
    }

    ~Impl() {
        if (device) vkDeviceWaitIdle(device);
        if (context && cuCtxPushCurrent_v2(context) == CUDA_SUCCESS) {
            if (stream) cuStreamSynchronize(stream);
            for (auto* sync : {&writable, &filled})
                if (sync->cu) cuDestroyExternalSemaphore(sync->cu);
            for (auto* p : {&y, &uv}) {
                if (p->mip) cuMipmappedArrayDestroy(p->mip);
                if (p->imported) cuDestroyExternalMemory(p->imported);
            }
            if (stream) cuStreamDestroy_v2(stream);
            CUcontext previous{};
            cuCtxPopCurrent_v2(&previous);
        }
        if (device) {
            if (pixels) vkUnmapMemory(device, check_buffer.memory);
            vkDestroyCommandPool(device, commands, nullptr);
            vkDestroyPipeline(device, pipeline, nullptr);
            vkDestroyShaderModule(device, shader, nullptr);
            vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
            vkDestroyDescriptorPool(device, descriptors, nullptr);
            vkDestroyDescriptorSetLayout(device, layout, nullptr);
            vkDestroySampler(device, sampler, nullptr);
            for (auto* sync : {&writable, &filled}) vkDestroySemaphore(device, sync->vk, nullptr);
            for (auto* p : {&y, &uv}) {
                vkDestroyImageView(device, p->view, nullptr);
                vkDestroyImage(device, p->image, nullptr);
                vkFreeMemory(device, p->memory, nullptr);
            }
            for (auto* b : {&rgb, &check_buffer}) {
                vkDestroyBuffer(device, b->handle, nullptr);
                vkFreeMemory(device, b->memory, nullptr);
            }
            vkDestroyDevice(device, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    void connect() {
        CUdevice ordinal{};
        CUuuid uuid{};
        TRY(cuCtxGetDevice(&ordinal));
        TRY(cuDeviceGetUuid(&uuid, ordinal));
        TRY(cuStreamCreate(&stream, 0));
        auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.apiVersion = VK_API_VERSION_1_1;
        auto ci = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        ci.pApplicationInfo = &app;
        TRY(vkCreateInstance(&ci, nullptr, &instance));
        std::uint32_t count = 0;
        TRY(vkEnumeratePhysicalDevices(instance, &count, nullptr));
        std::vector<VkPhysicalDevice> gpus(count);
        TRY(vkEnumeratePhysicalDevices(instance, &count, gpus.data()));
        for (auto card : gpus) {
            auto id = info<VkPhysicalDeviceIDProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES);
            auto p = info<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id);
            vkGetPhysicalDeviceProperties2(card, &p);
            if (std::memcmp(uuid.bytes, id.deviceUUID, VK_UUID_SIZE)) continue;
            gpu = card;
            std::fprintf(stderr, "matched CUDA and Vulkan UUID: %s\n", p.properties.deviceName);
            break;
        }
        if (!gpu) throw std::runtime_error("no Vulkan GPU matching the CUDA UUID");
        vkGetPhysicalDeviceMemoryProperties(gpu, &properties);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, queues.data());
        while (family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
        if (family == count) throw std::runtime_error("no compute queue");
        auto si = info<VkPhysicalDeviceExternalSemaphoreInfo>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO);
        si.handleType = opaque_sem;
        auto sp = info<VkExternalSemaphoreProperties>(VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES);
        vkGetPhysicalDeviceExternalSemaphoreProperties(gpu, &si, &sp);
        if (!(sp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT))
            throw std::runtime_error("external semaphores unavailable");
        const char* extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                                    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME};
        auto q = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        float priority = 1.f;
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        auto dc = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        dc.enabledExtensionCount = 2;
        dc.ppEnabledExtensionNames = extensions;
        dc.queueCreateInfoCount = 1;
        dc.pQueueCreateInfos = &q;
        TRY(vkCreateDevice(gpu, &dc, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        auto pool = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pool.queueFamilyIndex = family;
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        TRY(vkCreateCommandPool(device, &pool, nullptr, &commands));
        auto ca = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ca.commandPool = commands;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        TRY(vkAllocateCommandBuffers(device, &ca, &cmd));
    }

    VkMemoryPropertyFlags allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags flags,
                  const void* next, VkDeviceMemory& memory) const {
        auto a = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, next);
        a.allocationSize = req.size;
        // The verifier performs millions of small, repeated reads. Prefer
        // cached system memory for it even when a lower index is coherent.
        const bool readback = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
        a.memoryTypeIndex = UINT32_MAX;
        for (unsigned k = 0; k < properties.memoryTypeCount; ++k) {
            if (!(req.memoryTypeBits & (1u << k)) ||
                (properties.memoryTypes[k].propertyFlags & flags) != flags) continue;
            a.memoryTypeIndex = k;
            if (!readback || (properties.memoryTypes[k].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
                break;
        }
        if (a.memoryTypeIndex == UINT32_MAX)
            throw std::runtime_error("no compatible Vulkan memory type");
        TRY(vkAllocateMemory(device, &a, nullptr, &memory));
        return properties.memoryTypes[a.memoryTypeIndex].propertyFlags;
    }

    void make_sync(Sync& s) {
        auto ex = info<VkExportSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO);
        ex.handleTypes = opaque_sem;
        auto create = info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ex);
        TRY(vkCreateSemaphore(device, &create, nullptr, &s.vk));
        auto fd_info = info<VkSemaphoreGetFdInfoKHR>(VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR);
        fd_info.semaphore = s.vk;
        fd_info.handleType = opaque_sem;
        auto get_fd = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(
            vkGetDeviceProcAddr(device, "vkGetSemaphoreFdKHR"));
        if (!get_fd) throw std::runtime_error("no vkGetSemaphoreFdKHR");
        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD;
        TRY(get_fd(device, &fd_info, &desc.handle.fd));
        const auto rc = cuImportExternalSemaphore(&s.cu, &desc);
        if (rc != CUDA_SUCCESS) close(desc.handle.fd);
        check(rc, "cuImportExternalSemaphore");
    }

    void make_plane(Plane& p, unsigned channels) {
        const auto format = channels == 1 ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8_UNORM;
        p.extent = {frame.width / channels, frame.height / channels, 1};
        auto external = info<VkPhysicalDeviceExternalImageFormatInfo>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
        external.handleType = opaque;
        auto fi = info<VkPhysicalDeviceImageFormatInfo2>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &external);
        fi.format = format;
        fi.type = VK_IMAGE_TYPE_2D;
        fi.tiling = VK_IMAGE_TILING_OPTIMAL;
        fi.usage = usage;
        auto result = info<VkExternalImageFormatProperties>(VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
        auto fp = info<VkImageFormatProperties2>(VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &result);
        TRY(vkGetPhysicalDeviceImageFormatProperties2(gpu, &fi, &fp));
        if (!(result.externalMemoryProperties.externalMemoryFeatures &
              VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT))
            throw std::runtime_error("cannot export Vulkan plane");
        auto ex = info<VkExternalMemoryImageCreateInfo>(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
        ex.handleTypes = opaque;
        auto image = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ex);
        image.imageType = fi.type;
        image.format = format;
        image.extent = p.extent;
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.usage = usage;
        image.tiling = fi.tiling;
        TRY(vkCreateImage(device, &image, nullptr, &p.image));
        auto one = info<VkMemoryDedicatedAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
        one.image = p.image;
        auto alloc = info<VkExportMemoryAllocateInfo>(VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &one);
        alloc.handleTypes = opaque;
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(device, p.image, &req);
        allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &alloc, p.memory);
        TRY(vkBindImageMemory(device, p.image, p.memory, 0));
        auto view = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = p.image;
        view.format = format;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.subresourceRange = range;
        TRY(vkCreateImageView(device, &view, nullptr, &p.view));

        auto get_fd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
            vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR"));
        if (!get_fd) throw std::runtime_error("no vkGetMemoryFdKHR");
        auto f = info<VkMemoryGetFdInfoKHR>(VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR);
        f.memory = p.memory;
        f.handleType = opaque;
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
        desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
        desc.size = req.size;
        desc.flags = 1; // CUDA_EXTERNAL_MEMORY_DEDICATED in the CUDA driver API
        TRY(get_fd(device, &f, &desc.handle.fd));
        const auto status = cuImportExternalMemory(&p.imported, &desc);
        if (status != CUDA_SUCCESS) close(desc.handle.fd);
        check(status, "cuImportExternalMemory");
        CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC map{};
        map.numLevels = 1;
        map.arrayDesc.Width = p.extent.width;
        map.arrayDesc.Height = p.extent.height;
        map.arrayDesc.Format = CU_AD_FORMAT_UNSIGNED_INT8;
        map.arrayDesc.NumChannels = channels;
        TRY(cuExternalMemoryGetMappedMipmappedArray(&p.mip, p.imported, &map));
        TRY(cuMipmappedArrayGetLevel(&p.array, p.mip, 0));
    }

    void make_buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags use,
                     VkMemoryPropertyFlags flags) {
        auto bi = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bi.size = size;
        bi.usage = use;
        TRY(vkCreateBuffer(device, &bi, nullptr, &b.handle));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, b.handle, &req);
        const auto selected = allocate(req, flags, nullptr, b.memory);
        if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && !(selected & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
            cached_copy.resize(size);
        TRY(vkBindBufferMemory(device, b.handle, b.memory, 0));
    }

    std::size_t rgb_bytes() const { return std::size_t(frame.width) * frame.height * 4; }

    void make_pipeline() {
        make_buffer(rgb, rgb_bytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (verify) {
            verification_bytes = frame.bytes + rgb_bytes();
            make_buffer(check_buffer, verification_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            TRY(vkMapMemory(device, check_buffer.memory, 0, verification_bytes, 0, &pixels));
        }
        auto sampler_info = info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        TRY(vkCreateSampler(device, &sampler_info, nullptr, &sampler));

        constexpr auto sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        const VkDescriptorSetLayoutBinding bindings[] = {
            {0, sampled, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, sampled, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2, storage, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        auto li = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        li.bindingCount = 3;
        li.pBindings = bindings;
        TRY(vkCreateDescriptorSetLayout(device, &li, nullptr, &layout));
        const VkDescriptorPoolSize sizes[] = {{sampled, 2}, {storage, 1}};
        auto pi = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pi.maxSets = 1;
        pi.poolSizeCount = 2;
        pi.pPoolSizes = sizes;
        TRY(vkCreateDescriptorPool(device, &pi, nullptr, &descriptors));
        auto ai = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        ai.descriptorPool = descriptors;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        TRY(vkAllocateDescriptorSets(device, &ai, &set));

        const VkDescriptorImageInfo sources[] = {{sampler, y.view, VK_IMAGE_LAYOUT_GENERAL},
                                                  {sampler, uv.view, VK_IMAGE_LAYOUT_GENERAL}};
        const VkDescriptorBufferInfo destination{rgb.handle, 0, rgb_bytes()};
        VkWriteDescriptorSet writes[3]{};
        for (unsigned k = 0; k < 3; ++k) {
            auto& w = writes[k];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = set;
            w.dstBinding = k;
            w.descriptorCount = 1;
            w.descriptorType = bindings[k].descriptorType;
            if (k < 2) w.pImageInfo = sources + k;
            else w.pBufferInfo = &destination;
        }
        vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
        auto pl = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &layout;
        TRY(vkCreatePipelineLayout(device, &pl, nullptr, &pipeline_layout));
        auto mod = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        mod.codeSize = code.size() * sizeof(code.front());
        mod.pCode = code.data();
        TRY(vkCreateShaderModule(device, &mod, nullptr, &shader));
        auto pipeline_info = info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        pipeline_info.layout = pipeline_layout;
        pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipeline_info.stage.module = shader;
        pipeline_info.stage.pName = "main";
        TRY(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline));
    }

    void ownership(bool acquire, bool first = false) const {
        // Only the two planes cross APIs. RGB and optional readback are
        // owned by our compute queue for the entire run.
        constexpr VkAccessFlags reads = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        for (const auto* p : {&y, &uv}) {
            auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
            b.image = p->image;
            b.subresourceRange = range;
            b.oldLayout = first ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : family;
            b.dstQueueFamilyIndex = acquire ? family : VK_QUEUE_FAMILY_EXTERNAL;
            b.srcAccessMask = (first || acquire) ? 0 : reads;
            b.dstAccessMask = acquire ? reads : 0;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &b);
        }
    }

    void memory_barrier(VkAccessFlags src, VkAccessFlags dst) const {
        auto barrier = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        barrier.srcAccessMask = src;
        barrier.dstAccessMask = dst;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            dst == VK_ACCESS_HOST_READ_BIT ? VK_PIPELINE_STAGE_HOST_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 1, &barrier, 0, nullptr, 0, nullptr);
    }

    void record(bool first) const {
        TRY(vkResetCommandBuffer(cmd, 0));
        auto begin = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        TRY(vkBeginCommandBuffer(cmd, &begin));
        if (!first) {
            ownership(true);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
                                    0, 1, &set, 0, nullptr);
            vkCmdDispatch(cmd, (frame.width + 15) / 16, (frame.height + 15) / 16, 1);
            if (verify) {
                for (const auto* p : {&y, &uv}) {
                    VkBufferImageCopy region{};
                    region.bufferOffset = p == &y ? 0 : frame.uv_offset;
                    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    region.imageExtent = p->extent;
                    vkCmdCopyImageToBuffer(cmd, p->image, VK_IMAGE_LAYOUT_GENERAL,
                                           check_buffer.handle, 1, &region);
                }
                memory_barrier(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                VkBufferCopy copy{0, frame.bytes, rgb_bytes()};
                vkCmdCopyBuffer(cmd, rgb.handle, check_buffer.handle, 1, &copy);
                memory_barrier(VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
            }
        }
        ownership(false, first);
        TRY(vkEndCommandBuffer(cmd));
    }

    void submit(bool first) const {
        const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        if (!first) {
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &filled.vk;
            submit.pWaitDstStageMask = &wait;
        }
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &writable.vk;
        TRY(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        // This test serializes frames so each recorded result has completed.
        TRY(vkQueueWaitIdle(queue));
    }

    void consume(const MappedNv12& source) {
        CUcontext current{};
        TRY(cuCtxGetCurrent(&current));
        if (!context) {
            context = current;
            frame = source.frame;
            connect();
            make_sync(writable);
            make_sync(filled);
            make_plane(y, 1);
            make_plane(uv, 2);
            make_pipeline();
            record(true);
            submit(true);
            record(false);
        }
        if (context != current || frame.width != source.frame.width || frame.height != source.frame.height)
            throw std::invalid_argument("renderer requires one context and extent");

        CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wait{};
        TRY(cuWaitExternalSemaphoresAsync(&writable.cu, &wait, 1, stream));
        try {
            for (const auto* p : {&y, &uv}) {
                CUDA_MEMCPY2D copy{};
                copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
                copy.srcDevice = source.pointer;
                copy.srcPitch = source.pitch;
                copy.srcY = p == &y ? 0 : frame.height;
                copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
                copy.dstArray = p->array;
                copy.WidthInBytes = frame.row_bytes;
                copy.Height = p->extent.height;
                TRY(cuMemcpy2DAsync_v2(&copy, stream));
            }
            CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
            TRY(cuSignalExternalSemaphoresAsync(&filled.cu, &signal, 1, stream));
            TRY(cuStreamSynchronize(stream));
        } catch (...) {
            cuStreamSynchronize(stream);
            throw;
        }
        submit(false);
        if (!cached_copy.empty()) std::memcpy(cached_copy.data(), pixels, verification_bytes);
    }
};

VulkanSink::VulkanSink(const std::string& spirv, bool verify)
    : impl_(std::make_unique<Impl>(spirv, verify)) {}
VulkanSink::~VulkanSink() = default;
void VulkanSink::consume(const MappedNv12& source) { impl_->consume(source); }
VulkanSink::Readback VulkanSink::readback() const {
    return {impl_->cached_copy.empty() ? static_cast<const std::uint8_t*>(impl_->pixels)
                                      : impl_->cached_copy.data(),
            impl_->verification_bytes};
}
} // namespace evq::video
