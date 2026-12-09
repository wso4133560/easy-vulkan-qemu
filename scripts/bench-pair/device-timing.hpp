// Optional instrumentation for separate diagnostic runs of single-queue vkQuake.
#include <cstdint>
#include <vector>
namespace gpu {
constexpr unsigned sampleCount = 80;
struct Sample { unsigned submissions; bool submitted; };
static Sample samples[sampleCount];
static VkDevice device;
static VkPhysicalDevice physical;
static VkQueue queue;
static VkCommandPool pool;
static VkQueryPool queries;
static VkCommandBuffer markers[2 * sampleCount];
static uint32_t validBits;
static float period;
static bool enabled;
static PFN_vkSetDeviceLoaderData setLoaderData;
static PFN_vkQueueSubmit submit;
static PFN_vkGetDeviceQueue getQueue;
template<typename T> T load(const char* name) { return (T)deviceProc(device, name); }
static void init(VkDevice d, VkPhysicalDevice pd, PFN_vkSetDeviceLoaderData callback) {
    physical = pd;
    device = d;
    setLoaderData = callback;
    submit = load<PFN_vkQueueSubmit>("vkQueueSubmit");
    getQueue = load<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
}
static bool setup(uint32_t family) {
    auto families = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)instanceProc(instance,"vkGetPhysicalDeviceQueueFamilyProperties");
    uint32_t count = 0;
    families(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> props(count);
    families(physical, &count, props.data());
    if (family >= count || !(validBits = props[family].timestampValidBits)) return false;
    VkPhysicalDeviceProperties gpuProps;
    ((PFN_vkGetPhysicalDeviceProperties)instanceProc(instance,"vkGetPhysicalDeviceProperties"))(physical, &gpuProps);
    period = gpuProps.limits.timestampPeriod;
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.queueFamilyIndex = family;
    if (load<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &poolInfo, nullptr, &pool)) return false;
    VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryInfo.queryCount = 2 * sampleCount;
    if (load<PFN_vkCreateQueryPool>("vkCreateQueryPool")(device, &queryInfo, nullptr, &queries)) return false;
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 2 * sampleCount;
    if (load<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &alloc, markers)) return false;
    for (unsigned n = 0; n < 2 * sampleCount; ++n) {
        if (setLoaderData && setLoaderData(device, markers[n]) != VK_SUCCESS) return false;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (load<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(markers[n], &begin)) return false;
        if ((n % 2) == 0)
            load<PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool")(markers[n], queries, n, 2);
        load<PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp")(markers[n], (n % 2) ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, n);
        if (load<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(markers[n])) return false;
    }
    return true;
}
static void VKAPI_CALL observeQueue(VkDevice d, uint32_t family, uint32_t index, VkQueue* result) {
    getQueue(d, family, index, result);
    if (!queue && device == d) {
        queue = *result;
        enabled = setup(family);
    }
}
static VkResult VKAPI_CALL observeSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* info, VkFence fence) {
    if (!enabled || q != queue || frame < 100 || frame >= 900 || frame % 10 != 0)
        return submit(q, n, info, fence);
    const unsigned i = (frame - 100) / 10;
    if (++samples[i].submissions != 1 || n != 1 || info[0].pNext || !info[0].commandBufferCount)
        return submit(q, n, info, fence);
    VkSubmitInfo timed = info[0];
    std::vector<VkCommandBuffer> buffers;
    buffers.push_back(markers[2*i]);
    buffers.insert(buffers.end(), timed.pCommandBuffers, timed.pCommandBuffers + timed.commandBufferCount);
    buffers.push_back(markers[2*i+1]);
    timed.pCommandBuffers = buffers.data();
    timed.commandBufferCount = static_cast<uint32_t>(buffers.size());
    VkResult rc = submit(q, n, &timed, fence);
    samples[i].submitted = rc == VK_SUCCESS;
    return rc;
}
static void write() {
    FILE* out = fopen("pair-gpu.txt","w");
    if (!out) return;
    fprintf(out,"enabled=%d period_ns=%.9g bits=%u\n",enabled, period, validBits);
    if (enabled) {
        auto results = load<PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults");
        for (unsigned i = 0; i < sampleCount; ++i) {
            uint64_t t[2] = {0,0};
            if (samples[i].submitted && samples[i].submissions == 1 &&
                results(device,queries,2*i,2,sizeof(t),t,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                fprintf(out,"%u %llu %llu\n", 101 + i*10, (unsigned long long)t[0], (unsigned long long)t[1]);
        }
    }
    fclose(out);
}
}
