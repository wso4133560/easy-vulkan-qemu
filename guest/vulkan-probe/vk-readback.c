#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef EVQ_IVSHMEM
#include <string.h>
#endif
#include <vulkan/vulkan.h>

enum { group_count = 4096, local_size = 64, word_count = group_count * local_size };
static const VkDeviceSize byte_count = word_count * sizeof(uint32_t);
#ifndef EVQ_IVSHMEM
static const uint32_t seed = UINT32_C(0x750d5f81);
#endif

#define CHECK(call) do { \
    VkResult result = (call); \
    if (result != VK_SUCCESS) { \
        fprintf(stderr, "%s failed with VkResult %d\n", #call, result); \
        exit(1); \
    } \
} while (0)

static void fail(const char *message) {
    fprintf(stderr, "%s\n", message);
    exit(1);
}

static double monotonic_seconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        fail("clock_gettime failed");
    return now.tv_sec + now.tv_nsec / 1e9;
}

static uint32_t expected_value(uint32_t index, uint32_t dispatch_seed) {
    uint32_t x = index ^ dispatch_seed;
    for (uint32_t round = 0; round < 256; ++round) {
        x ^= x >> 13;
        x *= UINT32_C(0x85ebca6b);
        x = (x << 5) | (x >> 27);
        x ^= round + UINT32_C(0x9e3779b9);
    }
    return x;
}

#ifdef EVQ_IVSHMEM
#include "../ivshmem-readback/import.h"
#endif

int main(int argc, char **argv) {
#ifdef EVQ_IVSHMEM
    if (argc != 5)
        fail("usage: vk-readback-ivshmem SHADER.spv 0 SHM-FILE SEED");
    char *seed_end;
    unsigned long value = strtoul(argv[4], &seed_end, 10);
    if (!argv[4][0] || *seed_end || value > UINT32_MAX || strcmp(argv[2], "0"))
        fail("expected a uint32 seed and a single dispatch");
    uint32_t seed = (uint32_t)value;
#else
    if (argc != 3)
        fail("usage: vk-readback SHADER.spv SECONDS");
#endif
    char *seconds_end = NULL;
    long seconds = strtol(argv[2], &seconds_end, 10);
    if (*seconds_end || seconds < 0 || seconds > 180)
        fail("SECONDS must be an integer between 0 and 180");

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Ubuntu gfxstream compute and readback",
        .apiVersion = VK_API_VERSION_1_1,
    };
    VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
    };
    VkInstance instance;
    CHECK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t physical_count = 0;
    CHECK(vkEnumeratePhysicalDevices(instance, &physical_count, NULL));
    if (physical_count != 1)
        fail("set VK_DRIVER_FILES to a single ICD exposing one device");
    VkPhysicalDevice physical;
    CHECK(vkEnumeratePhysicalDevices(instance, &physical_count, &physical));
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf("device=%s vendor=0x%04x device_id=0x%04x type=%d api=%u.%u.%u\n",
           properties.deviceName, properties.vendorID, properties.deviceID,
           properties.deviceType, VK_VERSION_MAJOR(properties.apiVersion),
           VK_VERSION_MINOR(properties.apiVersion), VK_VERSION_PATCH(properties.apiVersion));
    if (properties.limits.maxComputeWorkGroupCount[0] < group_count ||
        properties.limits.maxComputeWorkGroupInvocations < local_size ||
        properties.limits.maxStorageBufferRange < byte_count)
        fail("device does not support the workload size");
    fflush(stdout);

    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, NULL);
    VkQueueFamilyProperties *families = calloc(family_count, sizeof(*families));
    if (!families)
        fail("queue-family allocation failed");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families);
    uint32_t queue_family = UINT32_MAX;
    for (uint32_t i = 0; i < family_count; ++i) {
        if (families[i].queueCount && (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
            queue_family = i;
    }
    free(families);
    if (queue_family == UINT32_MAX)
        fail("no compute queue");
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = queue_family, .queueCount = 1, .pQueuePriorities = &priority,
    };
    VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
    };
#ifdef EVQ_IVSHMEM
    const char *extension = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &extension;
#endif
    VkDevice device;
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, queue_family, 0, &queue);

    VkBufferCreateInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = byte_count, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
#ifdef EVQ_IVSHMEM
    VkExternalMemoryBufferCreateInfo external = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
    };
    buffer_info.pNext = &external;
#endif
    VkBuffer buffer;
    CHECK(vkCreateBuffer(device, &buffer_info, NULL, &buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    VkPhysicalDeviceMemoryProperties memory_properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    const VkMemoryPropertyFlags visible_coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
#ifdef EVQ_IVSHMEM
    size_t mapped_length;
    void *mapped = map_result_pages(physical, device, &requirements, argv[3], ~seed, &mapped_length);
#endif
    uint32_t memory_type = UINT32_MAX;
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (UINT32_C(1) << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & visible_coherent) == visible_coherent) {
            memory_type = i;
            break;
        }
    }
    if (memory_type == UINT32_MAX)
        fail("no coherent host-visible storage-buffer memory");
    VkMemoryAllocateInfo allocation_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = memory_type,
    };
#ifdef EVQ_IVSHMEM
    VkImportMemoryHostPointerInfoEXT import = {
        .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
        .pHostPointer = mapped,
    };
    allocation_info.pNext = &import;
    allocation_info.allocationSize = mapped_length;
#endif
    VkDeviceMemory memory;
    CHECK(vkAllocateMemory(device, &allocation_info, NULL, &memory));
    CHECK(vkBindBufferMemory(device, buffer, memory, 0));
#ifndef EVQ_IVSHMEM
    void *mapped = NULL;
    CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
#endif

    VkDescriptorSetLayoutBinding binding = {
        .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    };
    VkDescriptorSetLayoutCreateInfo descriptor_layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding,
    };
    VkDescriptorSetLayout descriptor_layout;
    CHECK(vkCreateDescriptorSetLayout(device, &descriptor_layout_info, NULL, &descriptor_layout));
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo descriptor_pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size,
    };
    VkDescriptorPool descriptor_pool;
    CHECK(vkCreateDescriptorPool(device, &descriptor_pool_info, NULL, &descriptor_pool));
    VkDescriptorSetAllocateInfo descriptor_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptor_pool, .descriptorSetCount = 1, .pSetLayouts = &descriptor_layout,
    };
    VkDescriptorSet descriptor;
    CHECK(vkAllocateDescriptorSets(device, &descriptor_info, &descriptor));
    VkDescriptorBufferInfo descriptor_buffer = { buffer, 0, byte_count };
    VkWriteDescriptorSet descriptor_write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = descriptor, .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &descriptor_buffer,
    };
    vkUpdateDescriptorSets(device, 1, &descriptor_write, 0, NULL);

    VkPushConstantRange push_constant = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(seed) };
    VkPipelineLayoutCreateInfo pipeline_layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &descriptor_layout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push_constant,
    };
    VkPipelineLayout pipeline_layout;
    CHECK(vkCreatePipelineLayout(device, &pipeline_layout_info, NULL, &pipeline_layout));

    FILE *shader_file = fopen(argv[1], "rb");
    if (!shader_file || fseek(shader_file, 0, SEEK_END) != 0)
        fail("cannot open SPIR-V shader");
    long shader_size = ftell(shader_file);
    if (shader_size <= 0 || shader_size % 4 || fseek(shader_file, 0, SEEK_SET) != 0)
        fail("invalid SPIR-V size");
    uint32_t *shader_data = malloc((size_t)shader_size);
    if (!shader_data || fread(shader_data, 1, (size_t)shader_size, shader_file) != (size_t)shader_size)
        fail("cannot read SPIR-V shader");
    fclose(shader_file);
    VkShaderModuleCreateInfo shader_info = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = (size_t)shader_size, .pCode = shader_data,
    };
    VkShaderModule shader;
    CHECK(vkCreateShaderModule(device, &shader_info, NULL, &shader));
    free(shader_data);
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main",
        },
        .layout = pipeline_layout,
    };
    VkPipeline pipeline;
    CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline));

    VkCommandPoolCreateInfo command_pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = queue_family,
    };
    VkCommandPool command_pool;
    CHECK(vkCreateCommandPool(device, &command_pool_info, NULL, &command_pool));
    VkCommandBufferAllocateInfo command_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer command;
    CHECK(vkAllocateCommandBuffers(device, &command_info, &command));
    VkCommandBufferBeginInfo begin_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VkMemoryBarrier host_barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &command,
    };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    CHECK(vkCreateFence(device, &fence_info, NULL, &fence));

    uint32_t dispatches = 0;
    uint32_t dispatch_seed = seed;
    double begin = monotonic_seconds();
    printf("dispatch_start groups=%d local_size=%d rounds=256 seconds=%ld\n",
           group_count, local_size, seconds);
    fflush(stdout);
    do {
        dispatch_seed = seed + dispatches;
        CHECK(vkBeginCommandBuffer(command, &begin_info));
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
                                0, 1, &descriptor, 0, NULL);
        vkCmdPushConstants(command, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
                           0, sizeof(dispatch_seed), &dispatch_seed);
        vkCmdDispatch(command, group_count, 1, 1);
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &host_barrier, 0, NULL, 0, NULL);
        CHECK(vkEndCommandBuffer(command));
        CHECK(vkQueueSubmit(queue, 1, &submit, fence));
        CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(15000000000)));
        CHECK(vkResetFences(device, 1, &fence));
        ++dispatches;
    } while (monotonic_seconds() - begin < seconds);
    double elapsed = monotonic_seconds() - begin;

#ifdef EVQ_IVSHMEM
    /* The guest waits for the worker to exit before accessing its BAR mapping. */
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
#endif
    const uint32_t *words = mapped;
    uint64_t checksum = 0;
    for (uint32_t i = 0; i < word_count; ++i) {
        uint32_t expected = expected_value(i, dispatch_seed);
        if (words[i] != expected) {
            fprintf(stderr, "readback[%" PRIu32 "]=%08" PRIx32 " expected=%08" PRIx32 "\n",
                    i, words[i], expected);
            return 1;
        }
        checksum += words[i];
    }
    printf("PASS words=%d dispatches=%" PRIu32 " seconds=%.3f final_seed=%08" PRIx32
           " checksum=%016" PRIx64 "\n", word_count, dispatches, elapsed, dispatch_seed, checksum);

    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyShaderModule(device, shader, NULL);
    vkDestroyPipelineLayout(device, pipeline_layout, NULL);
    vkDestroyDescriptorPool(device, descriptor_pool, NULL);
    vkDestroyDescriptorSetLayout(device, descriptor_layout, NULL);
#ifdef EVQ_IVSHMEM
    munmap(mapped, mapped_length);
#else
    vkUnmapMemory(device, memory);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
#endif
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
