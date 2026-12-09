/* Linux-only support for the opt-in IVSHMEM readback probe. */
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static void *map_result_pages(VkPhysicalDevice physical, VkDevice device,
                              VkMemoryRequirements *requirements, const char *path,
                              uint32_t poison, size_t *length) {
    VkPhysicalDeviceExternalBufferInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
    };
    VkExternalBufferProperties external = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES };
    vkGetPhysicalDeviceExternalBufferProperties(physical, &buffer_info, &external);
    VkExternalMemoryFeatureFlags flags = external.externalMemoryProperties.externalMemoryFeatures;
    if (!(flags & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
        (flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT))
        fail("worker requires importable non-dedicated storage buffers");

    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT,
    };
    VkPhysicalDeviceProperties2 props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &host,
    };
    vkGetPhysicalDeviceProperties2(physical, &props);
    VkDeviceSize alignment = host.minImportedHostPointerAlignment;
    const off_t offset = 1 << 20;
    if (!alignment || alignment > (VkDeviceSize)offset || offset % alignment ||
        requirements->size > (VkDeviceSize)offset)
        fail("unsupported host pointer alignment or buffer size");
    *length = (requirements->size + alignment - 1) & ~(alignment - 1);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    struct stat status;
    if (fd < 0 || fstat(fd, &status) || status.st_size < offset + (off_t)*length)
        fail("invalid IVSHMEM backing file");
    void *pages = mmap(NULL, *length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset);
    close(fd);
    if (pages == MAP_FAILED || (uintptr_t)pages % alignment)
        fail("cannot map aligned IVSHMEM result region");
    const volatile uint32_t *words = pages;
    for (size_t i = 0; i < word_count; ++i)
        if (words[i] != poison)
            fail("guest sentinel mismatch before Vulkan import");

    PFN_vkGetMemoryHostPointerPropertiesEXT get_properties =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(device, "vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT pointer = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT,
    };
    if (!get_properties)
        fail("missing host pointer import");
    CHECK(get_properties(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, pages, &pointer));
    requirements->memoryTypeBits &= pointer.memoryTypeBits;
    return pages;
}
