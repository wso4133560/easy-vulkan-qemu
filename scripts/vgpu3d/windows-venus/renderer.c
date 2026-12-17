/* Single-use backend for the paired probe only. No untrusted inputs. */
#include "vn_protocol_renderer.h"

static uint32_t pattern, submits, completed, verified;
static bool destroyed;

/* Generated handle replacement walks nested arrays, including VkSubmitInfo.
 * Keep all output handles as wire IDs and store native handles separately. */
#define HANDLER(name) static void on_##name(struct vn_dispatch_context *ctx, \
    struct vn_command_vk##name *a)
#define UNWRAP(name) vn_replace_vk##name##_args_handle(a)
#define MAKE(name, type, kind, field, ...) \
    HANDLER(name) { \
        UNWRAP(name); \
        type native = NULL; \
        a->ret = vk##name(__VA_ARGS__, &native); \
        if (a->ret == VK_SUCCESS) \
            bind_object((uintptr_t)*a->field, VK_OBJECT_TYPE_##kind, (uintptr_t)native); \
    }
#define DO(name, ...) HANDLER(name) { UNWRAP(name); vk##name(__VA_ARGS__); }
#define RESULT(name, ...) HANDLER(name) { UNWRAP(name); a->ret = vk##name(__VA_ARGS__); }

MAKE(CreateInstance, VkInstance, INSTANCE, pInstance, a->pCreateInfo, NULL)
HANDLER(EnumeratePhysicalDevices)
{
    UNWRAP(EnumeratePhysicalDevices);
    VkPhysicalDevice native[32];
    CHECK(a->pPhysicalDeviceCount && *a->pPhysicalDeviceCount <= 32);
    a->ret = vkEnumeratePhysicalDevices(a->instance, a->pPhysicalDeviceCount,
                                        a->pPhysicalDevices ? native : NULL);
    if (a->pPhysicalDevices && a->ret == VK_SUCCESS)
        for (unsigned i = 0; i < *a->pPhysicalDeviceCount; ++i)
            bind_object((uintptr_t)a->pPhysicalDevices[i], VK_OBJECT_TYPE_PHYSICAL_DEVICE,
                        (uintptr_t)native[i]);
}
DO(GetPhysicalDeviceProperties, a->physicalDevice, a->pProperties)
DO(GetPhysicalDeviceQueueFamilyProperties, a->physicalDevice,
   a->pQueueFamilyPropertyCount, a->pQueueFamilyProperties)
DO(GetPhysicalDeviceMemoryProperties, a->physicalDevice, a->pMemoryProperties)
#ifdef EVQ_VM
#include "external.inc"
#else
MAKE(CreateDevice, VkDevice, DEVICE, pDevice, a->physicalDevice, a->pCreateInfo, NULL)
#endif
HANDLER(GetDeviceQueue)
{
    UNWRAP(GetDeviceQueue);
    VkQueue native = NULL;
    vkGetDeviceQueue(a->device, a->queueFamilyIndex, a->queueIndex, &native);
    bind_object((uintptr_t)*a->pQueue, VK_OBJECT_TYPE_QUEUE, (uintptr_t)native);
}
#ifndef EVQ_VM
MAKE(CreateBuffer, VkBuffer, BUFFER, pBuffer, a->device, a->pCreateInfo, NULL)
DO(GetBufferMemoryRequirements, a->device, a->buffer, a->pMemoryRequirements)
MAKE(AllocateMemory, VkDeviceMemory, DEVICE_MEMORY, pMemory, a->device, a->pAllocateInfo, NULL)
#endif
RESULT(BindBufferMemory, a->device, a->buffer, a->memory, a->memoryOffset)
MAKE(CreateCommandPool, VkCommandPool, COMMAND_POOL, pCommandPool, a->device, a->pCreateInfo, NULL)
HANDLER(AllocateCommandBuffers)
{
    UNWRAP(AllocateCommandBuffers);
    CHECK(a->pAllocateInfo->commandBufferCount == 1);
    VkCommandBuffer native = NULL;
    a->ret = vkAllocateCommandBuffers(a->device, a->pAllocateInfo, &native);
    if (a->ret == VK_SUCCESS)
        bind_object((uintptr_t)*a->pCommandBuffers, VK_OBJECT_TYPE_COMMAND_BUFFER, (uintptr_t)native);
}
RESULT(BeginCommandBuffer, a->commandBuffer, a->pBeginInfo)
HANDLER(CmdFillBuffer)
{
    UNWRAP(CmdFillBuffer);
    CHECK(a->size == BUFFER_BYTES && a->dstOffset == 0 && a->data);
    pattern = a->data;
    vkCmdFillBuffer(a->commandBuffer, a->dstBuffer, a->dstOffset, a->size, pattern);
}
DO(CmdPipelineBarrier, a->commandBuffer, a->srcStageMask, a->dstStageMask, a->dependencyFlags,
   a->memoryBarrierCount, a->pMemoryBarriers, a->bufferMemoryBarrierCount,
   a->pBufferMemoryBarriers, a->imageMemoryBarrierCount, a->pImageMemoryBarriers)
RESULT(EndCommandBuffer, a->commandBuffer)
MAKE(CreateFence, VkFence, FENCE, pFence, a->device, a->pCreateInfo, NULL)
RESULT(ResetFences, a->device, a->fenceCount, a->pFences)
HANDLER(QueueSubmit)
{
    UNWRAP(QueueSubmit);
    CHECK(a->submitCount == 1 && a->pSubmits->commandBufferCount == 1 && a->fence);
    a->ret = vkQueueSubmit(a->queue, a->submitCount, a->pSubmits, a->fence);
    if (a->ret == VK_SUCCESS) ++submits;
}
HANDLER(WaitForFences)
{
    UNWRAP(WaitForFences);
    a->ret = vkWaitForFences(a->device, a->fenceCount, a->pFences, a->waitAll, a->timeout);
    if (a->ret == VK_SUCCESS) ++completed;
}
DO(DestroyFence, a->device, a->fence, NULL)
DO(DestroyCommandPool, a->device, a->commandPool, NULL)
DO(DestroyBuffer, a->device, a->buffer, NULL)
HANDLER(FreeMemory)
{
    UNWRAP(FreeMemory);
    CHECK(pattern && completed && completed == submits);
    /* Diagnostic host readback only, not a Venus mapped-memory implementation. */
    void *mapped = NULL;
    VK_OK(vkMapMemory(a->device, a->memory, 0, BUFFER_BYTES, 0, &mapped));
    const uint32_t *words = mapped;
    for (size_t i = 0; i < BUFFER_BYTES / 4; ++i) {
        CHECK(words[i] == pattern);
        ++verified;
    }
    vkUnmapMemory(a->device, a->memory);
    vkFreeMemory(a->device, a->memory, NULL);
}
DO(DestroyDevice, a->device, NULL)
HANDLER(DestroyInstance)
{
    UNWRAP(DestroyInstance);
    vkDestroyInstance(a->instance, NULL);
    destroyed = true;
}

#define ON(name) .dispatch_vk##name = on_##name
static struct vn_dispatch_context make_dispatch(struct vkr_cs_encoder *enc, struct vkr_cs_decoder *dec)
{
    return (struct vn_dispatch_context){
        .encoder = (struct vn_cs_encoder *)enc, .decoder = (struct vn_cs_decoder *)dec,
        ON(CreateInstance), ON(EnumeratePhysicalDevices), ON(GetPhysicalDeviceProperties),
        ON(GetPhysicalDeviceQueueFamilyProperties), ON(GetPhysicalDeviceMemoryProperties),
        ON(CreateDevice), ON(GetDeviceQueue), ON(CreateBuffer), ON(GetBufferMemoryRequirements),
        ON(AllocateMemory), ON(BindBufferMemory), ON(CreateCommandPool), ON(AllocateCommandBuffers),
        ON(BeginCommandBuffer), ON(CmdFillBuffer), ON(CmdPipelineBarrier), ON(EndCommandBuffer),
        ON(CreateFence), ON(ResetFences), ON(QueueSubmit), ON(WaitForFences), ON(DestroyFence),
        ON(DestroyCommandPool), ON(DestroyBuffer), ON(FreeMemory), ON(DestroyDevice), ON(DestroyInstance)
    };
}

#ifndef EVQ_VM
int main(void)
{
    binary_stdio();
    static struct vkr_cs_encoder enc;
    static struct vkr_cs_decoder dec;
    struct vn_dispatch_context ctx = make_dispatch(&enc, &dec);
    static uint8_t request[MAX_PACKET], reply[MAX_PACKET];
    FILE *wire = fopen("wire.bin", "wb");
    CHECK(wire);
    uint32_t n, commands = 0;
    while ((n = receive_packet(request))) {
        CHECK(n >= 8 && !(n % 4) && !destroyed);
        VkCommandTypeEXT op;
        memcpy(&op, request, sizeof(op));
        CHECK((uint32_t)op < sizeof(vn_dispatch_table) / sizeof(*vn_dispatch_table));
        dec.in = (struct reader){request, n};
        enc.out = (struct writer){reply, sizeof(reply), 0};
        if (submits < 2 || (op != VK_COMMAND_TYPE_vkResetFences_EXT &&
                            op != VK_COMMAND_TYPE_vkQueueSubmit_EXT &&
                            op != VK_COMMAND_TYPE_vkWaitForFences_EXT))
            fprintf(stderr, "command=%u op=%u %s bytes=%u\n", commands, op,
                    vn_dispatch_command_name(op), n);
        vn_dispatch_command(&ctx);
        CHECK(dec.in.left == 0);
        uint32_t bytes = enc.out.used;
        CHECK(fwrite(&n, 1, 4, wire) == 4 && fwrite(request, 1, n, wire) == n);
        CHECK(fwrite(&bytes, 1, 4, wire) == 4 && fwrite(reply, 1, bytes, wire) == bytes);
        send_packet(reply, bytes);
        commands++;
    }
    CHECK(fclose(wire) == 0 && destroyed && verified == BUFFER_BYTES / 4);
    fprintf(stderr, "PASS submits=%u pattern=%08x venus_commands=%u verified_words=%u\n",
            submits, pattern, commands, verified);
    return 0;
}
#endif
