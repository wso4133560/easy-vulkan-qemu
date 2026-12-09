/* Build: cc -O2 -fPIC -shared vulkan-export.c -lvulkan -o libevq-export.so */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

struct evq_export {
    VkInstance instance;
    VkDevice device;
    VkDeviceMemory memory;
    int fd;
    uint32_t type;
    uint8_t device_uuid[VK_UUID_SIZE];
};

void evq_close_export(struct evq_export *out)
{
    if (out->fd >= 0)
        close(out->fd);
    if (out->memory)
        vkFreeMemory(out->device, out->memory, NULL);
    if (out->device)
        vkDestroyDevice(out->device, NULL);
    if (out->instance)
        vkDestroyInstance(out->instance, NULL);
    *out = (struct evq_export){.fd = -1};
}

#define CHECK(expression) do { \
    VkResult status = (expression); \
    if (status != VK_SUCCESS) { \
        fprintf(stderr, "%s returned VkResult %d\n", #expression, status); \
        goto fail; \
    } \
} while (0)

/* Exactly one selected physical device. The driver and handle type must support
 * a non-dedicated storage-buffer allocation shared across multiple buffers. */
int evq_open_export(struct evq_export *out, uint32_t size)
{
    *out = (struct evq_export){.fd = -1};
    VkApplicationInfo application = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1
    };
    VkInstanceCreateInfo instance_create = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application
    };
    CHECK(vkCreateInstance(&instance_create, NULL, &out->instance));

    uint32_t count;
    CHECK(vkEnumeratePhysicalDevices(out->instance, &count, NULL));
    if (count != 1) {
        fprintf(stderr, "select a Vulkan ICD exposing one physical device (got %u)\n", count);
        goto fail;
    }
    VkPhysicalDevice physical;
    CHECK(vkEnumeratePhysicalDevices(out->instance, &count, &physical));
    VkPhysicalDeviceIDProperties ids = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids
    };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    memcpy(out->device_uuid, ids.deviceUUID, VK_UUID_SIZE);

    const VkExternalMemoryHandleTypeFlagBits handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkPhysicalDeviceExternalBufferInfo query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                 VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .handleType = handle
    };
    VkExternalBufferProperties external = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(physical, &query, &external);
    VkExternalMemoryFeatureFlags required = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
                                            VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    VkExternalMemoryFeatureFlags features = external.externalMemoryProperties.externalMemoryFeatures;
    if ((features & required) != required || (features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT)) {
        fprintf(stderr, "driver reports incompatible external buffer features 0x%x\n", features);
        goto fail;
    }

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0,
        .queueCount = 1, .pQueuePriorities = &priority
    };
    const char *extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                                VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
    VkDeviceCreateInfo device_create = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue, .enabledExtensionCount = 2, .ppEnabledExtensionNames = extensions
    };
    CHECK(vkCreateDevice(physical, &device_create, NULL, &out->device));

    VkExternalMemoryBufferCreateInfo ext_buffer = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = handle
    };
    VkBufferCreateInfo buffer_create = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext_buffer, .size = size,
        .usage = query.usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE
    };
    VkBuffer probe;
    CHECK(vkCreateBuffer(out->device, &buffer_create, NULL, &probe));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(out->device, probe, &requirements);
    vkDestroyBuffer(out->device, probe, NULL);

    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    /* Select tested host-cached system RAM. VRAM BAR and write-combined
     * exports have different CPU-access costs and driver requirements. */
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    for (out->type = 0; out->type < memory.memoryTypeCount; ++out->type) {
        VkMemoryPropertyFlags flags = memory.memoryTypes[out->type].propertyFlags;
        if ((requirements.memoryTypeBits & (UINT32_C(1) << out->type)) &&
            (flags & wanted) == wanted && !(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            break;
    }
    if (out->type == memory.memoryTypeCount || requirements.size != size) {
        fprintf(stderr, "no compatible host-cached coherent system-memory type or size\n");
        goto fail;
    }

    VkExportMemoryAllocateInfo export_info = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .handleTypes = handle
    };
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &export_info,
        .allocationSize = size, .memoryTypeIndex = out->type
    };
    CHECK(vkAllocateMemory(out->device, &alloc, NULL, &out->memory));
    VkMemoryGetFdInfoKHR fd_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = out->memory, .handleType = handle
    };
    PFN_vkGetMemoryFdKHR get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(out->device, "vkGetMemoryFdKHR");
    if (!get_fd)
        goto fail;
    CHECK(get_fd(out->device, &fd_info, &out->fd));
    printf("exported %u bytes on %s, Vulkan memory type %u\n", size, properties.properties.deviceName, out->type);
    fflush(stdout);
    return 0;
fail:
    evq_close_export(out);
    return -1;
}
