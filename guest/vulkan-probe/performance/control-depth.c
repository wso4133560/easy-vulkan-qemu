#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <vulkan/vulkan.h>

enum { group_count = 4096, local_size = 64, word_count = group_count * local_size };
static const VkDeviceSize byte_count = word_count * sizeof(uint32_t);
static const uint32_t seed = UINT32_C(0x750d5f81);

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

static uint32_t expected_value(uint32_t index, uint32_t dispatch_seed, uint32_t rounds) {
    uint32_t x = index ^ dispatch_seed;
    for (uint32_t round = 0; round < rounds; ++round) {
        x ^= x >> 13;
        x *= UINT32_C(0x85ebca6b);
        x = (x << 5) | (x >> 27);
        x ^= round + UINT32_C(0x9e3779b9);
    }
    return x;
}


enum { MAX_SLOTS = 4, RESET_GROUP = 4, MAX_SAMPLES = 32768 };
typedef enum { CLEAN, WRITE, DENSE } Mode;
typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint32_t *words;
    VkDescriptorSet descriptor;
    VkCommandBuffer command;
    VkFence fence;
    VkBuffer parameter_buffer;
    VkDeviceMemory parameter_memory;
    uint32_t *parameter;
    int recorded;
} Slot;
typedef struct {
    uint32_t serial, delta, slot_id, pushed, first;
    int64_t begin_ticks, end_ticks, prepare_at, recorded_at, read_at;
    int64_t write_ticks, record_ticks, submit_start, submit_ticks, wait_ticks;
    int64_t visible_ticks, verify_ticks, reset_ticks;
} Sample;
typedef struct {
    VkQueue queue;
    VkDevice device;
    VkPipeline pipeline;
    VkPipelineLayout layout;
    Slot slots[MAX_SLOTS];
    uint32_t reference[word_count];
    Sample samples[MAX_SAMPLES];
    uint32_t serial, depth;
    Mode mode;
    enum { ROLLING, GROUP_SINGLE, GROUP_BATCH, GROUP_WAIT, SPLIT_SUBMIT, GROUP_SUBMIT } reset_mode;
    uint32_t submit_calls, wait_calls, reset_calls;
    enum { IMMEDIATE, DEFER_SINGLE, DEFER_BATCH } deferred;
    enum { PUSH, PARAM_RECORD, PARAM_REUSE } parameters;
    VkFence pool[MAX_SLOTS + RESET_GROUP], completed[RESET_GROUP];
    uint32_t completed_count, record_calls;
    int64_t frequency;
} Run;
static Run run;

static int64_t now(void) {
    LARGE_INTEGER tick;
    if (!QueryPerformanceCounter(&tick)) fail("QPC failed");
    return tick.QuadPart;
}
static double us(int64_t delta) { return (double)delta * 1e6 / run.frequency; }

static uint32_t reverse18(uint32_t n) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 18; ++i) {
        value = (value << 1) | (n & 1);
        n >>= 1;
    }
    return value;
}
static void record(uint32_t id, uint32_t slot_id) {
    Slot *slot = &run.slots[slot_id];
    Sample *sample = &run.samples[id];
    *sample = (Sample){0};
    sample->serial = run.serial++;
    if (sample->serial >= word_count) fail("unique seed space exhausted");
    sample->delta = reverse18(sample->serial);
    sample->slot_id = slot_id;
    uint32_t salt = UINT32_C(0xa341316c) + sample->serial * UINT32_C(0x9e3779b9);
    sample->pushed = seed ^ sample->delta;
    if (run.mode == DENSE) sample->pushed ^= salt;
    int64_t start = now();
    sample->prepare_at = start;
    if (run.parameters != PUSH) *slot->parameter = sample->pushed;
    if (run.mode != CLEAN) {
        for (uint32_t i = 0; i < word_count; ++i) slot->words[i] = i ^ salt;
    }
    int64_t record_start = now();
    sample->write_ticks = record_start - start;
    if (run.parameters == PARAM_REUSE && slot->recorded) {
        sample->recorded_at = record_start;
        return;
    }
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = run.parameters == PUSH ? VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT : 0,
    };
    VkMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    CHECK(vkBeginCommandBuffer(slot->command, &begin));
    sample->begin_ticks = now() - record_start;
    vkCmdBindPipeline(slot->command, VK_PIPELINE_BIND_POINT_COMPUTE, run.pipeline);
    vkCmdBindDescriptorSets(slot->command, VK_PIPELINE_BIND_POINT_COMPUTE, run.layout,
                            0, 1, &slot->descriptor, 0, NULL);
    if (run.parameters == PUSH)
        vkCmdPushConstants(slot->command, run.layout, VK_SHADER_STAGE_COMPUTE_BIT,
                           0, sizeof(sample->pushed), &sample->pushed);
    vkCmdDispatch(slot->command, group_count, 1, 1);
    vkCmdPipelineBarrier(slot->command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    int64_t end_start = now();
    CHECK(vkEndCommandBuffer(slot->command));
    sample->end_ticks = now() - end_start;
    sample->recorded_at = now();
    sample->record_ticks = sample->recorded_at - record_start;
    slot->recorded = 1;
    ++run.record_calls;
}

static VkFence sample_fence(uint32_t id) {
    if (run.deferred != IMMEDIATE) return run.pool[id % (run.depth + RESET_GROUP)];
    return run.slots[run.samples[id].slot_id].fence;
}

static void submit_commands(uint32_t first, uint32_t end, VkFence fence) {
    VkCommandBuffer commands[MAX_SLOTS];
    for (uint32_t i = first; i < end; ++i)
        commands[i - first] = run.slots[run.samples[i].slot_id].command;
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = end - first,
        .pCommandBuffers = commands,
    };
    int64_t start = now();
    CHECK(vkQueueSubmit(run.queue, 1, &submit, fence));
    run.samples[first].submit_ticks = now() - start;
    ++run.submit_calls;
    for (uint32_t i = first; i < end; ++i) run.samples[i].submit_start = start;
}

// Both shared-fence variants record the entire batch before its first submit.
static void submit_batch(uint32_t first, uint32_t end) {
    VkFence fence = sample_fence(first);
    if (run.reset_mode == SPLIT_SUBMIT) {
        for (uint32_t i = first; i < end; ++i)
            submit_commands(i, i + 1, i + 1 == end ? fence : VK_NULL_HANDLE);
    } else {
        submit_commands(first, end, fence);
    }
}

static void wait_fences(uint32_t id, uint32_t count, const VkFence *fences) {
    int64_t start = now();
    CHECK(vkWaitForFences(run.device, count, fences, VK_TRUE, UINT64_C(15000000000)));
    run.samples[id].wait_ticks += now() - start;
    ++run.wait_calls;
}

static void read_and_verify(uint32_t id) {
    Sample *sample = &run.samples[id];
    Slot *slot = &run.slots[sample->slot_id];
    sample->first = *(volatile const uint32_t *)slot->words;
    int64_t verified_start = now();
    sample->read_at = verified_start;
    sample->visible_ticks = verified_start - sample->submit_start;
    // XOR with delta only permutes contiguous blocks of this many words.
    uint32_t block = sample->delta ? sample->delta & (0u - sample->delta) : word_count;
    for (uint32_t i = 0; i < word_count; i += block) {
        const uint32_t *expected = &run.reference[i ^ sample->delta];
        if (memcmp(&slot->words[i], expected, block * sizeof(*expected))) {
            for (uint32_t j = 0; j < block; ++j) {
                if (slot->words[i+j] != expected[j]) {
                    fprintf(stderr, "FAIL seq=%u slot=%u seed=%08x word=%u got=%08x want=%08x\n",
                            sample->serial, sample->slot_id, seed ^ sample->delta, i+j,
                            slot->words[i+j], expected[j]);
                    exit(1);
                }
            }
            fail("output changed during validation");
        }
    }
    int64_t reset_start = now();
    sample->verify_ticks = reset_start - verified_start;
}
// A fence enters this list only after its individual successful wait.
static void reset_completed(uint32_t last) {
    if (!run.completed_count) return;
    int64_t start = now();
    if (run.deferred == DEFER_BATCH) {
        CHECK(vkResetFences(run.device, run.completed_count, run.completed));
        ++run.reset_calls;
    } else {
        for (uint32_t i = 0; i < run.completed_count; ++i) {
            CHECK(vkResetFences(run.device, 1, &run.completed[i]));
            ++run.reset_calls;
        }
    }
    run.samples[last].reset_ticks += now() - start;
    run.completed_count = 0;
}

static void retire_slots(uint32_t first, uint32_t end) {
    VkFence fences[MAX_SLOTS];
    uint32_t count = end - first;
    int shared = run.reset_mode == SPLIT_SUBMIT || run.reset_mode == GROUP_SUBMIT;
    uint32_t fence_count = shared ? 1 : count;
    for (uint32_t i = 0; i < fence_count; ++i) fences[i] = sample_fence(first + i);
    int wait_together = shared || run.reset_mode == GROUP_WAIT;
    if (wait_together) wait_fences(first, fence_count, fences);
    for (uint32_t i = 0; i < count; ++i) {
        if (!wait_together) wait_fences(first + i, 1, &fences[i]);
        read_and_verify(first + i);
    }
    int64_t start = now();
    if (run.deferred != IMMEDIATE) {
        run.completed[run.completed_count++] = fences[0];
        return;
    }
    if (run.reset_mode != ROLLING && run.reset_mode != GROUP_SINGLE) {
        CHECK(vkResetFences(run.device, fence_count, fences));
        ++run.reset_calls;
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            CHECK(vkResetFences(run.device, 1, &fences[i]));
            ++run.reset_calls;
        }
    }
    // The timing summary divides total API time by the dispatch count.
    run.samples[end - 1].reset_ticks += now() - start;
}
static uint32_t phase(uint32_t minimum, int seconds, int64_t *duration) {
    uint32_t issued = 0, retired = 0, submitted = 0;
    int shared = run.reset_mode == SPLIT_SUBMIT || run.reset_mode == GROUP_SUBMIT;
    run.submit_calls = run.wait_calls = 0;
    run.reset_calls = 0;
    int64_t start = now();
    int64_t deadline = start + seconds * run.frequency;
    while (issued < minimum || now() < deadline) {
        if (issued - retired == run.depth) {
            uint32_t end = run.reset_mode == ROLLING ? retired + 1 : issued;
            retire_slots(retired, end);
            retired = end;
        }
        if (issued >= MAX_SAMPLES) fail("timing sample capacity exhausted");
        record(issued, issued % run.depth);
        ++issued;
        if (!shared) {
            submit_commands(submitted, issued, sample_fence(submitted));
            submitted = issued;
        } else if (issued - submitted == run.depth) {
            submit_batch(submitted, issued);
            submitted = issued;
        }
        if (run.completed_count == RESET_GROUP) reset_completed(retired - 1);
    }
    if (submitted < issued) submit_batch(submitted, issued);
    while (retired < issued) {
        uint32_t end = run.reset_mode == ROLLING ? retired + 1 : issued;
        retire_slots(retired, end);
        retired = end;
        if (run.completed_count == RESET_GROUP) reset_completed(retired - 1);
    }
    if (run.completed_count) reset_completed(retired - 1);
    *duration = now() - start;
    return issued;
}
static uint32_t *create_mapping(VkDevice device, const VkPhysicalDeviceMemoryProperties *properties,
                                VkDeviceSize size, VkBuffer *buffer, VkDeviceMemory *memory) {
    VkBufferCreateInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    CHECK(vkCreateBuffer(device, &buffer_info, NULL, buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, *buffer, &requirements);
    const VkMemoryPropertyFlags visible_coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t memory_type = UINT32_MAX;
    for (uint32_t i = 0; i < properties->memoryTypeCount; ++i) {
        if ((requirements.memoryTypeBits & (UINT32_C(1) << i)) &&
            (properties->memoryTypes[i].propertyFlags & visible_coherent) == visible_coherent) {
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
    CHECK(vkAllocateMemory(device, &allocation_info, NULL, memory));
    CHECK(vkBindBufferMemory(device, *buffer, *memory, 0));
    void *mapped = NULL;
    CHECK(vkMapMemory(device, *memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    return mapped;
}

static unsigned argument(const char *s, unsigned maximum) {
    char *end;
    unsigned long n = strtoul(s, &end, 10);
    if (!*s || *end || n > maximum) fail("invalid numeric argument");
    return (unsigned)n;
}
int main(int argc, char **argv) {
    if (argc != 7 && argc != 8) fail("usage: probe SHADER.spv SECONDS ROUNDS DEPTH clean|write|dense DISPATCHES [rolling|group-single|group-batch|group-wait|split-submit|group-submit|defer-single|defer-batch|param-record|param-reuse]");
    if (argc == 8) {
        if (!strcmp(argv[7], "group-batch")) run.reset_mode = GROUP_BATCH;
        else if (!strcmp(argv[7], "group-single")) run.reset_mode = GROUP_SINGLE;
        else if (!strcmp(argv[7], "group-wait")) run.reset_mode = GROUP_WAIT;
        else if (!strcmp(argv[7], "split-submit")) run.reset_mode = SPLIT_SUBMIT;
        else if (!strcmp(argv[7], "group-submit")) run.reset_mode = GROUP_SUBMIT;
        else if (!strcmp(argv[7], "defer-single")) run.deferred = DEFER_SINGLE;
        else if (!strcmp(argv[7], "defer-batch")) run.deferred = DEFER_BATCH;
        else if (!strcmp(argv[7], "param-record") || !strcmp(argv[7], "param-reuse")) {
            run.reset_mode = GROUP_SUBMIT;
            run.parameters = !strcmp(argv[7], "param-record") ? PARAM_RECORD : PARAM_REUSE;
        }
        else if (strcmp(argv[7], "rolling")) fail("invalid reset mode");
    }
    unsigned fixed = argument(argv[6], MAX_SAMPLES);
    unsigned seconds = argument(argv[2], 180);
    unsigned rounds = argument(argv[3], 16384);
    run.depth = argument(argv[4], MAX_SLOTS);
    if ((rounds != 256 && rounds != 2048 && rounds != 16384) ||
        (run.depth != 1 && run.depth != 2 && run.depth != 4)) fail("invalid workload");
    if (!strcmp(argv[5], "clean")) run.mode = CLEAN;
    else if (!strcmp(argv[5], "write")) run.mode = WRITE;
    else if (!strcmp(argv[5], "dense")) run.mode = DENSE;
    else fail("invalid mode");
    LARGE_INTEGER freq;
    if (!QueryPerformanceFrequency(&freq)) fail("QPC frequency unavailable");
    run.frequency = freq.QuadPart;
    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Vulkan independent in-flight readback",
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
    VkDevice device;
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, queue_family, 0, &queue);

    VkDescriptorSetLayoutBinding bindings[2] = {{
        .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    }};
    bindings[1] = bindings[0];
    bindings[1].binding = 1;
    uint32_t binding_count = run.parameters == PUSH ? 1 : 2;
    VkDescriptorSetLayoutCreateInfo descriptor_layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = binding_count, .pBindings = bindings,
    };
    VkDescriptorSetLayout descriptor_layout;
    CHECK(vkCreateDescriptorSetLayout(device, &descriptor_layout_info, NULL, &descriptor_layout));
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, run.depth * binding_count };
    VkDescriptorPoolCreateInfo descriptor_pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = run.depth, .poolSizeCount = 1, .pPoolSizes = &pool_size,
    };
    VkDescriptorPool descriptor_pool;
    CHECK(vkCreateDescriptorPool(device, &descriptor_pool_info, NULL, &descriptor_pool));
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

    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    run.queue = queue;
    run.device = device;
    run.pipeline = pipeline;
    run.layout = pipeline_layout;
    VkPhysicalDeviceMemoryProperties memory_properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    for (uint32_t s = 0; s < run.depth; ++s) {
        Slot *slot = &run.slots[s];
        slot->words = create_mapping(device, &memory_properties, byte_count, &slot->buffer, &slot->memory);
        if (run.parameters != PUSH)
            slot->parameter = create_mapping(device, &memory_properties, sizeof(uint32_t),
                                             &slot->parameter_buffer, &slot->parameter_memory);

        VkDescriptorSetAllocateInfo descriptor_info = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = descriptor_pool, .descriptorSetCount = 1, .pSetLayouts = &descriptor_layout,
        };
        CHECK(vkAllocateDescriptorSets(device, &descriptor_info, &slot->descriptor));
        VkDescriptorBufferInfo descriptor_buffer = { slot->buffer, 0, byte_count };
        VkWriteDescriptorSet descriptor_write = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = slot->descriptor, .dstBinding = 0, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &descriptor_buffer,
        };
        vkUpdateDescriptorSets(device, 1, &descriptor_write, 0, NULL);
        if (run.parameters != PUSH) {
            VkDescriptorBufferInfo parameter_buffer = {slot->parameter_buffer, 0, sizeof(uint32_t)};
            descriptor_write.dstBinding = 1;
            descriptor_write.pBufferInfo = &parameter_buffer;
            vkUpdateDescriptorSets(device, 1, &descriptor_write, 0, NULL);
        }


        CHECK(vkAllocateCommandBuffers(device, &command_info, &slot->command));
        if (run.deferred == IMMEDIATE) CHECK(vkCreateFence(device, &fence_info, NULL, &slot->fence));
    }
    if (run.deferred != IMMEDIATE)
        for (uint32_t i = 0; i < run.depth + RESET_GROUP; ++i)
            CHECK(vkCreateFence(device, &fence_info, NULL, &run.pool[i]));
    for (uint32_t i = 0; i < word_count; ++i) run.reference[i] = expected_value(i, seed, rounds);
    printf("CONFIG mode=%s depth=%u rounds=%u seconds=%u words=%u qpc_hz=%" PRId64 "\n",
           argv[5], run.depth, rounds, seconds, word_count, run.frequency);
    fflush(stdout);
    int64_t elapsed;
    uint32_t warm = phase(2 * run.depth, 0, &elapsed);
    printf("WARM_RECORDS %u\n", run.record_calls);
    printf("WARM_PASS dispatches=%u\nTIMED_BEGIN\n", warm);
    fflush(stdout);
    uint32_t count = phase(fixed ? fixed : run.depth, seconds, &elapsed);
    printf("RESET_CALLS %u\n", run.reset_calls);
    printf("API_CALLS submit=%u wait=%u reset=%u\n", run.submit_calls, run.wait_calls, run.reset_calls);
    printf("RECORD_CALLS %u\n", run.record_calls);
    puts("TIMED_END");
    fflush(stdout);
    int64_t checks = 0;
    int64_t totals[7] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        Sample *s = &run.samples[i];
        checks += s->verify_ticks;
        totals[0] += s->begin_ticks;
        totals[1] += s->record_ticks - s->begin_ticks - s->end_ticks;
        totals[2] += s->end_ticks;
        totals[3] += s->submit_ticks;
        totals[4] += s->wait_ticks;
        totals[5] += s->reset_ticks;
        totals[6] += s->visible_ticks;
        printf("PREP_TO_READ_US %.3f\n", us(s->read_at - s->prepare_at));
        printf("READY_TO_READ_US %.3f\n", us(s->read_at - s->recorded_at));
        printf("LAT_US %.3f\n", us(s->visible_ticks));
    }
    printf("MEAN_US begin=%.3f record_body=%.3f end=%.3f submit=%.3f wait=%.3f reset=%.3f submit_to_read=%.3f\n",
        us(totals[0])/count, us(totals[1])/count, us(totals[2])/count, us(totals[3])/count,
        us(totals[4])/count, us(totals[5])/count, us(totals[6])/count);
    printf("PASS mode=%s depth=%u rounds=%u dispatches=%u seconds=%.6f dispatch_per_s=%.3f "
           "verified_bytes=%" PRIu64 " verify_wall_pct=%.3f\n",
           argv[5], run.depth, rounds, count, (double)elapsed/run.frequency,
           count*(double)run.frequency/elapsed, count*(uint64_t)byte_count, 100.*checks/elapsed);
    for (uint32_t i = 0; i < run.depth; ++i) {
        Slot *slot = &run.slots[i];
        if (run.deferred == IMMEDIATE) vkDestroyFence(device, slot->fence, NULL);
        if (slot->parameter) {
            vkUnmapMemory(device, slot->parameter_memory);
            vkDestroyBuffer(device, slot->parameter_buffer, NULL);
            vkFreeMemory(device, slot->parameter_memory, NULL);
        }
        vkUnmapMemory(device, slot->memory);
        vkDestroyBuffer(device, slot->buffer, NULL);
        vkFreeMemory(device, slot->memory, NULL);
    }
    if (run.deferred != IMMEDIATE)
        for (uint32_t i = 0; i < run.depth + RESET_GROUP; ++i)
            vkDestroyFence(device, run.pool[i], NULL);
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyShaderModule(device, shader, NULL);
    vkDestroyPipelineLayout(device, pipeline_layout, NULL);
    vkDestroyDescriptorPool(device, descriptor_pool, NULL);
    vkDestroyDescriptorSetLayout(device, descriptor_layout, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
