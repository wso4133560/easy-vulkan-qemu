/* Synchronous compute path for guest/vulkan-probe/vk-readback.c. */
MAKE(CreateDescriptorSetLayout,VkDescriptorSetLayout,DESCRIPTOR_SET_LAYOUT,pSetLayout,a->device,a->pCreateInfo,NULL)
MAKE(CreateDescriptorPool,VkDescriptorPool,DESCRIPTOR_POOL,pDescriptorPool,a->device,a->pCreateInfo,NULL)
MAKE(CreatePipelineLayout,VkPipelineLayout,PIPELINE_LAYOUT,pPipelineLayout,a->device,a->pCreateInfo,NULL)
MAKE(CreateShaderModule,VkShaderModule,SHADER_MODULE,pShaderModule,a->device,a->pCreateInfo,NULL)
DROP(DescriptorSetLayout,descriptorSetLayout)
static void clear_sets(VkDescriptorPool pool)
{
    if (!pool) return;
    for (unsigned i=0;i<MAX_OBJECTS;i++)
        if (table[i].pool==pool && table[i].owner==current->device) table[i]=(LabObject){0};
}
HANDLER(DestroyDescriptorPool)
{
    UNWRAP(DestroyDescriptorPool);
    vkDestroyDescriptorPool(a->device,a->descriptorPool,NULL);
    clear_sets(a->descriptorPool);
    forget_native((uintptr_t)a->descriptorPool);
}
HANDLER(ResetDescriptorPool)
{
    UNWRAP(ResetDescriptorPool);
    a->ret=vkResetDescriptorPool(a->device,a->descriptorPool,a->flags);
    if (a->ret==VK_SUCCESS) clear_sets(a->descriptorPool);
}
DROP(PipelineLayout,pipelineLayout)
DROP(ShaderModule,shaderModule)
DROP(Pipeline,pipeline)
HANDLER(AllocateDescriptorSets)
{
    UNWRAP(AllocateDescriptorSets);
    VkDescriptorSet set=NULL;
    CHECK(a->pAllocateInfo && a->pAllocateInfo->descriptorSetCount==1 && a->pDescriptorSets);
    a->ret=vkAllocateDescriptorSets(a->device,a->pAllocateInfo,&set);
    if (a->ret==VK_SUCCESS) {
        bind_object((uintptr_t)*a->pDescriptorSets,VK_OBJECT_TYPE_DESCRIPTOR_SET,(uintptr_t)set);
        media_object((uintptr_t)set,VK_OBJECT_TYPE_DESCRIPTOR_SET)->pool=a->pAllocateInfo->descriptorPool;
    }
}
DO(UpdateDescriptorSets,a->device,a->descriptorWriteCount,a->pDescriptorWrites,
   a->descriptorCopyCount,a->pDescriptorCopies)
HANDLER(CreateComputePipelines)
{
    UNWRAP(CreateComputePipelines);
    VkPipeline pipeline=NULL;
    CHECK(a->createInfoCount==1 && a->pPipelines && a->pCreateInfos);
    a->ret=vkCreateComputePipelines(a->device,a->pipelineCache,1,a->pCreateInfos,NULL,&pipeline);
    if (a->ret==VK_SUCCESS)
        bind_object((uintptr_t)*a->pPipelines,VK_OBJECT_TYPE_PIPELINE,(uintptr_t)pipeline);
}
DO(CmdBindPipeline,a->commandBuffer,a->pipelineBindPoint,a->pipeline)
DO(CmdBindDescriptorSets,a->commandBuffer,a->pipelineBindPoint,a->layout,a->firstSet,
   a->descriptorSetCount,a->pDescriptorSets,a->dynamicOffsetCount,a->pDynamicOffsets)
HANDLER(CmdPushConstants)
{
    UNWRAP(CmdPushConstants);
    CHECK(a->pValues && a->size==4 && !a->offset && a->stageFlags==VK_SHADER_STAGE_COMPUTE_BIT);
    vkCmdPushConstants(a->commandBuffer,a->layout,a->stageFlags,a->offset,a->size,a->pValues);
}
HANDLER(FreeCommandBuffers)
{
    UNWRAP(FreeCommandBuffers);
    vkFreeCommandBuffers(a->device,a->commandPool,a->commandBufferCount,a->pCommandBuffers);
    for (unsigned i=0;i<a->commandBufferCount;i++)
        forget_native((uintptr_t)a->pCommandBuffers[i]);
}
DO(CmdDispatch,a->commandBuffer,a->groupCountX,a->groupCountY,a->groupCountZ)
DO(CmdCopyBuffer,a->commandBuffer,a->srcBuffer,a->dstBuffer,a->regionCount,a->pRegions)
RESULT(ResetCommandBuffer,a->commandBuffer,a->flags)
RESULT(QueueWaitIdle,a->queue)
RESULT(DeviceWaitIdle,a->device)
HANDLER(QueueSubmit)
{
    UNWRAP(QueueSubmit);
    CHECK(a->submitCount<=8);
    for (unsigned i=0; i<a->submitCount; ++i) {
        const VkSubmitInfo *s=&a->pSubmits[i];
        const VkTimelineSemaphoreSubmitInfo *t=NULL;
        for (const VkBaseInStructure *p=s->pNext;p;p=p->pNext)
            if (p->sType==VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) t=(const void *)p;
        for (unsigned j=0;j<s->waitSemaphoreCount;j++)
            check_wait(s->pWaitSemaphores[j],t && j<t->waitSemaphoreValueCount?t->pWaitSemaphoreValues[j]:0);
        for (unsigned j=0;j<s->signalSemaphoreCount;j++) mark_signal(s->pSignalSemaphores[j]);
    }
    a->ret=vkQueueSubmit(a->queue,a->submitCount,a->pSubmits,a->fence);
    if (a->ret==VK_SUCCESS) a->ret=vkQueueWaitIdle(a->queue);
    CHECK(a->ret==VK_SUCCESS);
    for (unsigned i=0;i<a->submitCount;i++)
        for (unsigned j=0;j<a->pSubmits[i].commandBufferCount;j++)
            media_submitted(a->pSubmits[i].pCommandBuffers[j]);
    current->submits++;
}
HANDLER(WaitForFences)
{
    UNWRAP(WaitForFences);
    a->ret=vkWaitForFences(a->device,a->fenceCount,a->pFences,a->waitAll,
                           a->timeout>5000000000ULL?5000000000ULL:a->timeout);
}
#define COMPUTE_HANDLERS ON(CreateDescriptorSetLayout),ON(CreateDescriptorPool),ON(CreatePipelineLayout), \
    ON(CreateShaderModule),ON(DestroyDescriptorSetLayout),ON(DestroyDescriptorPool),ON(DestroyPipelineLayout), \
    ON(DestroyShaderModule),ON(DestroyPipeline),ON(AllocateDescriptorSets),ON(UpdateDescriptorSets), \
    ON(CreateComputePipelines),ON(CmdBindPipeline),ON(CmdBindDescriptorSets),ON(CmdPushConstants), \
    ON(CmdDispatch),ON(CmdCopyBuffer),ON(ResetCommandBuffer),ON(QueueWaitIdle),ON(DeviceWaitIdle), \
    ON(QueueSubmit),ON(WaitForFences),ON(FreeCommandBuffers)
