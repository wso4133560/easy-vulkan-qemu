/* Mesa Venus producer. Deliberately built without the Vulkan loader. */
#include "vn_protocol_driver.h"
#ifdef EVQ_GUEST
static void run_workload(uint32_t pattern)
{
#else
#include <windows.h>

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    const unsigned duration = strtoul(argv[1], NULL, 10);
    const uint32_t pattern = strtoul(argv[2], NULL, 16);
    CHECK(duration <= 30 && pattern);
    binary_stdio();
#endif
    static struct vn_ring channel;
    struct vn_ring *r = &channel;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "evq-venus", .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VkInstance instance = (VkInstance)1;
    VK_OK(vn_call_vkCreateInstance(r, &ci, NULL, &instance));
    uint32_t count = 0;
    VK_OK(vn_call_vkEnumeratePhysicalDevices(r, instance, &count, NULL));
    CHECK(count && count <= 32);
    VkPhysicalDevice adapters[32], gpu = NULL;
    for (unsigned i = 0; i < count; ++i)
        adapters[i] = (VkPhysicalDevice)(uintptr_t)(2 + i);
    VK_OK(vn_call_vkEnumeratePhysicalDevices(r, instance, &count, adapters));
    for (unsigned i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties p = {0};
        vn_call_vkGetPhysicalDeviceProperties(r, adapters[i], &p);
#ifdef EVQ_GUEST
        print("adapter="); print(p.deviceName); print("\n");
        field("vendor", p.vendorID); field("gpu", p.deviceID); field("api", p.apiVersion);
#else
        fprintf(stderr, "adapter[%u]=%s pci=%04x:%04x api=%u.%u.%u\n", i, p.deviceName,
                p.vendorID, p.deviceID, VK_API_VERSION_MAJOR(p.apiVersion),
                VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
#endif
        if (p.vendorID == 0x1002 && p.deviceID == 0x15bf && strstr(p.deviceName, "780M")
            && p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
            gpu = adapters[i];
    }
    CHECK(gpu);
    uint32_t families = 0, family = UINT32_MAX;
    VkQueueFamilyProperties props[64] = {0};
    vn_call_vkGetPhysicalDeviceQueueFamilyProperties(r, gpu, &families, NULL);
    CHECK(families && families <= 64);
    vn_call_vkGetPhysicalDeviceQueueFamilyProperties(r, gpu, &families, props);
    for (uint32_t i = 0; i < families; ++i) {
        if (props[i].queueCount && (props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            family = i;
            break;
        }
    }
    CHECK(family != UINT32_MAX);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    VkDevice dev = (VkDevice)40;
    VkQueue queue = (VkQueue)41;
    VK_OK(vn_call_vkCreateDevice(r, gpu, &di, NULL, &dev));
    vn_call_vkGetDeviceQueue(r, dev, family, 0, &queue);
#ifdef EVQ_GUEST
    field("queue_family", family); field("queue_flags", props[family].queueFlags);
#else
    fprintf(stderr, "device_id=40 queue_id=41 family=%u index=0 flags=0x%x\n",
            family, props[family].queueFlags);
#endif

    VkBuffer buf = (VkBuffer)42;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = BUFFER_BYTES, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VK_OK(vn_call_vkCreateBuffer(r, dev, &bi, NULL, &buf));
    VkMemoryRequirements req = {0};
    VkPhysicalDeviceMemoryProperties mem = {0};
    vn_call_vkGetBufferMemoryRequirements(r, dev, buf, &req);
    vn_call_vkGetPhysicalDeviceMemoryProperties(r, gpu, &mem);
    uint32_t type = 0;
    const uint32_t flags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    for (; type < mem.memoryTypeCount; ++type)
        if ((req.memoryTypeBits & (1u << type)) &&
            (mem.memoryTypes[type].propertyFlags & flags) == flags) break;
    CHECK(type < mem.memoryTypeCount && req.size >= BUFFER_BYTES);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = type};
    VkDeviceMemory storage = (VkDeviceMemory)43;
#ifdef EVQ_GUEST
    VkImportMemoryResourceInfoMESA resource = {
        .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_RESOURCE_INFO_MESA, .resourceId = 2};
    ai.pNext = &resource;
    field("memory_type", type);
#endif
    VK_OK(vn_call_vkAllocateMemory(r, dev, &ai, NULL, &storage));
    VK_OK(vn_call_vkBindBufferMemory(r, dev, buf, storage, 0));

    VkCommandPool pool = (VkCommandPool)44;
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family};
    VK_OK(vn_call_vkCreateCommandPool(r, dev, &pi, NULL, &pool));
    VkCommandBuffer cb = (VkCommandBuffer)45;
    VkCommandBufferAllocateInfo ca = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VK_OK(vn_call_vkAllocateCommandBuffers(r, dev, &ca, &cb));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK_OK(vn_call_vkBeginCommandBuffer(r, cb, &begin));
    vn_async_vkCmdFillBuffer(r, cb, buf, 0, BUFFER_BYTES, pattern);
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vn_async_vkCmdPipelineBarrier(r, cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                  0, 1, &barrier, 0, NULL, 0, NULL);
    VK_OK(vn_call_vkEndCommandBuffer(r, cb));
    VkFence fence = (VkFence)46;
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_OK(vn_call_vkCreateFence(r, dev, &fi, NULL, &fence));
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cb};
#ifndef EVQ_GUEST
    ULONGLONG end = GetTickCount64() + duration * 1000;
#endif
    unsigned submits = 0;
    do {
        if (submits) VK_OK(vn_call_vkResetFences(r, dev, 1, &fence));
        VK_OK(vn_call_vkQueueSubmit(r, queue, 1, &si, fence));
        VK_OK(vn_call_vkWaitForFences(r, dev, 1, &fence, VK_TRUE, 5000000000ULL));
        submits++;
#ifdef EVQ_GUEST
    } while (repeat_submission());
    verify_guest(pattern);
#else
    } while (GetTickCount64() < end);
#endif

    vn_async_vkDestroyFence(r, dev, fence, NULL);
    vn_async_vkDestroyCommandPool(r, dev, pool, NULL);
    vn_async_vkDestroyBuffer(r, dev, buf, NULL);
    vn_async_vkFreeMemory(r, dev, storage, NULL);
    vn_async_vkDestroyDevice(r, dev, NULL);
    vn_async_vkDestroyInstance(r, instance, NULL);
#ifdef EVQ_GUEST
    field("submits", submits);
    field("commands", r->commands);
#else
    send_packet("", 0);
    fprintf(stderr, "PASS submits=%u pattern=%08x venus_commands=%u\n", submits, pattern, r->commands);
    return 0;
#endif
}
