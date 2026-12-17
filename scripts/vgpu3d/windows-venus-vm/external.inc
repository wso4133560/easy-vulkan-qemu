/* Windows translation for the probe's single host-visible transfer buffer. */
static void *guest_pages;
static uint32_t import_types;
#define HOST_ALLOCATION VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT
HANDLER(CreateDevice)
{
    UNWRAP(CreateDevice);
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &host};
    vkGetPhysicalDeviceProperties2(a->physicalDevice, &props);
    CHECK(props.properties.vendorID == 0x1002 && props.properties.deviceID == 0x15bf);
    CHECK(guest_pages && host.minImportedHostPointerAlignment &&
          (uintptr_t)guest_pages % host.minImportedHostPointerAlignment == 0 &&
          OUTPUT_SIZE % host.minImportedHostPointerAlignment == 0);
    VkPhysicalDeviceExternalBufferInfo query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .handleType = HOST_ALLOCATION};
    VkExternalBufferProperties caps = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(a->physicalDevice, &query, &caps);
    VkExternalMemoryFeatureFlags flags = caps.externalMemoryProperties.externalMemoryFeatures;
    CHECK((flags & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) &&
          !(flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT));
    const char *ext = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    VkDeviceCreateInfo info = *a->pCreateInfo;
    CHECK(!info.enabledExtensionCount && info.queueCreateInfoCount == 1);
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &ext;
    VkDevice dev = NULL;
    a->ret = vkCreateDevice(a->physicalDevice, &info, NULL, &dev);
    if (a->ret != VK_SUCCESS) return;
    bind_object((uintptr_t)*a->pDevice, VK_OBJECT_TYPE_DEVICE, (uintptr_t)dev);
    PFN_vkGetMemoryHostPointerPropertiesEXT get_ptr =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
    CHECK(get_ptr);
    VkMemoryHostPointerPropertiesEXT ptr = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VK_OK(get_ptr(dev, HOST_ALLOCATION, guest_pages, &ptr));
    import_types = ptr.memoryTypeBits;
    fprintf(stderr, "EVQ device=%s import_types=0x%x\n", props.properties.deviceName, import_types);
}
HANDLER(CreateBuffer)
{
    UNWRAP(CreateBuffer);
    VkExternalMemoryBufferCreateInfo ext = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = HOST_ALLOCATION};
    VkBufferCreateInfo info = *a->pCreateInfo;
    CHECK(!info.pNext && info.size == OUTPUT_SIZE && info.usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    info.pNext = &ext;
    VkBuffer buf = NULL;
    a->ret = vkCreateBuffer(a->device, &info, NULL, &buf);
    if (a->ret == VK_SUCCESS)
        bind_object((uintptr_t)*a->pBuffer, VK_OBJECT_TYPE_BUFFER, (uintptr_t)buf);
}
HANDLER(GetBufferMemoryRequirements)
{
    UNWRAP(GetBufferMemoryRequirements);
    vkGetBufferMemoryRequirements(a->device, a->buffer, a->pMemoryRequirements);
    a->pMemoryRequirements->memoryTypeBits &= import_types;
}
HANDLER(AllocateMemory)
{
    UNWRAP(AllocateMemory);
    VkMemoryAllocateInfo info = *a->pAllocateInfo;
    const VkImportMemoryResourceInfoMESA *res = info.pNext;
    CHECK(res && res->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_RESOURCE_INFO_MESA &&
          res->resourceId == 2 && !res->pNext && info.allocationSize == OUTPUT_SIZE &&
          info.memoryTypeIndex < 32 && (import_types & (1u << info.memoryTypeIndex)));
    VkImportMemoryHostPointerInfoEXT ext = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType = HOST_ALLOCATION, .pHostPointer = guest_pages};
    info.pNext = &ext;
    VkDeviceMemory mem = NULL;
    a->ret = vkAllocateMemory(a->device, &info, NULL, &mem);
    if (a->ret == VK_SUCCESS)
        bind_object((uintptr_t)*a->pMemory, VK_OBJECT_TYPE_DEVICE_MEMORY, (uintptr_t)mem);
}
