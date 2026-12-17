/* Only the host-coherent buffer path exercised by the Windows probe. */
#define HOST_RAM VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT
#define MAKE(name, type, kind, field, ...) \
    HANDLER(name) { UNWRAP(name); type native=NULL; \
        CHECK(a->field); a->ret=vk##name(__VA_ARGS__,&native); \
        if (a->ret==VK_SUCCESS) bind_object((uintptr_t)*a->field,VK_OBJECT_TYPE_##kind,(uintptr_t)native); }
#define DROP(name, field) HANDLER(Destroy##name) { UNWRAP(Destroy##name); \
    vkDestroy##name(a->device,a->field,NULL); forget_native((uintptr_t)a->field); }

static void forget_native(uintptr_t native)
{
    if (!native) return;
    for (unsigned i=0;i<MAX_OBJECTS;i++) {
        if (table[i].value.handle.u64==native) { memset(&table[i],0,sizeof(table[i])); return; }
    }
    CHECK(false);
}
HANDLER(CreateBuffer)
{
    UNWRAP(CreateBuffer);
    CHECK(a->pCreateInfo && a->pBuffer && !a->pCreateInfo->pNext);
    VkExternalMemoryBufferCreateInfo ext={
        .sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,.handleTypes=HOST_RAM};
    VkBufferCreateInfo info=*a->pCreateInfo;
    info.pNext=&ext;
    VkBuffer buf=NULL;
    a->ret=vkCreateBuffer(a->device,&info,NULL,&buf);
    if (a->ret==VK_SUCCESS) bind_object((uintptr_t)*a->pBuffer,VK_OBJECT_TYPE_BUFFER,(uintptr_t)buf);
}
DO(GetBufferMemoryRequirements2,a->device,a->pInfo,a->pMemoryRequirements)
RESULT(BindBufferMemory2,a->device,a->bindInfoCount,a->pBindInfos)
DROP(Buffer,buffer)
HANDLER(AllocateMemory)
{
    UNWRAP(AllocateMemory);
    CHECK(a->pAllocateInfo && a->pMemory && *a->pMemory);
    VkMemoryAllocateInfo info=*a->pAllocateInfo;
    uint64_t id=(uintptr_t)*a->pMemory;
    CHECK(info.memoryTypeIndex<32 && info.allocationSize && info.allocationSize<=(256u<<20));
    if (shared_memory(a,info,id)) return;
    if (!(current->mapped_types & (1u<<info.memoryTypeIndex))) {
        VkDeviceMemory local=NULL;
        a->ret=vkAllocateMemory(a->device,&info,NULL,&local);
        fprintf(stderr,"LAB ctx=%u local bytes=%llu type=%u result=%d\n",current->id,
                (unsigned long long)info.allocationSize,info.memoryTypeIndex,a->ret);
        if (a->ret==VK_SUCCESS) bind_object(id,VK_OBJECT_TYPE_DEVICE_MEMORY,(uintptr_t)local);
        return;
    }
    void *ptr=lab_reserve(current->id,id,info.allocationSize);
    CHECK(ptr);
    PFN_vkGetMemoryHostPointerPropertiesEXT query=(PFN_vkGetMemoryHostPointerPropertiesEXT)
        vkGetDeviceProcAddr(a->device,"vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT props={.sType=VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    CHECK(query && query(a->device,HOST_RAM,ptr,&props)==VK_SUCCESS);
    fprintf(stderr,"LAB ctx=%u BO bytes=%llu type=%u compatible=0x%x\n",current->id,
        (unsigned long long)info.allocationSize,info.memoryTypeIndex,props.memoryTypeBits);
    CHECK(props.memoryTypeBits & (1u<<info.memoryTypeIndex));
    VkImportMemoryHostPointerInfoEXT host={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType=HOST_RAM,.pHostPointer=ptr,.pNext=info.pNext};
    info.pNext=&host;
    VkDeviceMemory mem=NULL;
    a->ret=vkAllocateMemory(a->device,&info,NULL,&mem);
    if (a->ret!=VK_SUCCESS) { lab_release(current->id,id); return; }
    bind_object(id,VK_OBJECT_TYPE_DEVICE_MEMORY,(uintptr_t)mem);
}
HANDLER(FreeMemory)
{
    UNWRAP(FreeMemory);
    if (!a->memory) return;
    uint64_t id=wire_handle((uintptr_t)a->memory,VK_OBJECT_TYPE_DEVICE_MEMORY);
    vkFreeMemory(a->device,a->memory,NULL);
    forget_native((uintptr_t)a->memory);
    expire_exports(current,id);
    lab_release(current->id,id);
}
MAKE(CreateCommandPool,VkCommandPool,COMMAND_POOL,pCommandPool,a->device,a->pCreateInfo,NULL)
DROP(CommandPool,commandPool)
MAKE(CreateFence,VkFence,FENCE,pFence,a->device,a->pCreateInfo,NULL)
DROP(Fence,fence)
RESULT(ResetFences,a->device,a->fenceCount,a->pFences)
RESULT(GetFenceStatus,a->device,a->fence)
HANDLER(AllocateCommandBuffers)
{
    UNWRAP(AllocateCommandBuffers);
    VkCommandBuffer native[64];
    uint32_t count=a->pAllocateInfo->commandBufferCount;
    CHECK(count && count<=64);
    a->ret=vkAllocateCommandBuffers(a->device,a->pAllocateInfo,native);
    if (a->ret==VK_SUCCESS)
        for (unsigned i=0;i<count;i++)
            bind_object((uintptr_t)a->pCommandBuffers[i],VK_OBJECT_TYPE_COMMAND_BUFFER,(uintptr_t)native[i]);
}
RESULT(BeginCommandBuffer,a->commandBuffer,a->pBeginInfo)
RESULT(EndCommandBuffer,a->commandBuffer)
DO(CmdFillBuffer,a->commandBuffer,a->dstBuffer,a->dstOffset,a->size,a->data)
DO(CmdPipelineBarrier,a->commandBuffer,a->srcStageMask,a->dstStageMask,a->dependencyFlags,
   a->memoryBarrierCount,a->pMemoryBarriers,a->bufferMemoryBarrierCount,a->pBufferMemoryBarriers,
   a->imageMemoryBarrierCount,a->pImageMemoryBarriers)
#define BUFFER_HANDLERS ON(CreateBuffer),ON(GetBufferMemoryRequirements2),ON(BindBufferMemory2), \
    ON(DestroyBuffer),ON(AllocateMemory),ON(FreeMemory),ON(CreateCommandPool),ON(DestroyCommandPool), \
    ON(CreateFence),ON(DestroyFence),ON(ResetFences),ON(GetFenceStatus),ON(AllocateCommandBuffers), \
    ON(BeginCommandBuffer),ON(EndCommandBuffer),ON(CmdFillBuffer),ON(CmdPipelineBarrier)
