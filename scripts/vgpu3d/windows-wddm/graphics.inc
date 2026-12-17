/* Resource setup and transfer operations used by the isolated DXVK probe. */
DO(GetDeviceBufferMemoryRequirements,a->device,a->pInfo,a->pMemoryRequirements)
HANDLER(GetBufferDeviceAddress)
{
    UNWRAP(GetBufferDeviceAddress);
    CHECK(a->pInfo && a->pInfo->buffer);
    a->ret=vkGetBufferDeviceAddress(a->device,a->pInfo);
    CHECK(a->ret);
}
DO(CmdBlitImage2,a->commandBuffer,a->pBlitImageInfo)
DO(CmdResolveImage2,a->commandBuffer,a->pResolveImageInfo)
DO(CmdCopyImage,a->commandBuffer,a->srcImage,a->srcImageLayout,a->dstImage,a->dstImageLayout,
   a->regionCount,a->pRegions)
DO(CmdExecuteCommands,a->commandBuffer,a->commandBufferCount,a->pCommandBuffers)
DO(CmdBeginQuery,a->commandBuffer,a->queryPool,a->query,a->flags)
DO(CmdEndQuery,a->commandBuffer,a->queryPool,a->query)
DO(CmdCopyQueryPoolResults,a->commandBuffer,a->queryPool,a->firstQuery,a->queryCount,
   a->dstBuffer,a->dstOffset,a->stride,a->flags)
DO(CmdWriteTimestamp,a->commandBuffer,a->pipelineStage,a->queryPool,a->query)
DO(CmdResetEvent2,a->commandBuffer,a->event,a->stageMask)
DO(CmdWaitEvents2,a->commandBuffer,a->eventCount,a->pEvents,a->pDependencyInfos)
DO(GetDescriptorSetLayoutSupport,a->device,a->pCreateInfo,a->pSupport)
DO(GetImageMemoryRequirements2,a->device,a->pInfo,a->pMemoryRequirements)
DO(GetImageSubresourceLayout,a->device,a->image,a->pSubresource,a->pLayout)
RESULT(BindImageMemory2,a->device,a->bindInfoCount,a->pBindInfos)
RESULT(ResetCommandPool,a->device,a->commandPool,a->flags)
HANDLER(CreateImageView)
{
    UNWRAP(CreateImageView);
    VkImageView view=NULL;
    CHECK(a->pView && a->pCreateInfo);
    a->ret=vkCreateImageView(a->device,a->pCreateInfo,NULL,&view);
    if (a->ret!=VK_SUCCESS) return;
    bind_object((uintptr_t)*a->pView,VK_OBJECT_TYPE_IMAGE_VIEW,(uintptr_t)view);
    if (media.ready && !media.desktop && a->device==media.dev) {
        LabObject *image=media_object((uintptr_t)a->pCreateInfo->image,VK_OBJECT_TYPE_IMAGE);
        if (image) media_object((uintptr_t)view,VK_OBJECT_TYPE_IMAGE_VIEW)->capture_image=image->capture_image;
    }
}
MAKE(CreateBufferView,VkBufferView,BUFFER_VIEW,pView,a->device,a->pCreateInfo,NULL)
MAKE(CreateSampler,VkSampler,SAMPLER,pSampler,a->device,a->pCreateInfo,NULL)
MAKE(CreatePipelineCache,VkPipelineCache,PIPELINE_CACHE,pPipelineCache,a->device,a->pCreateInfo,NULL)
MAKE(CreateQueryPool,VkQueryPool,QUERY_POOL,pQueryPool,a->device,a->pCreateInfo,NULL)
MAKE(CreateEvent,VkEvent,EVENT,pEvent,a->device,a->pCreateInfo,NULL)
DROP(Image,image)
DROP(ImageView,imageView)
DROP(BufferView,bufferView)
DROP(Sampler,sampler)
DROP(QueryPool,queryPool)
DROP(Event,event)
DROP(PipelineCache,pipelineCache)
DO(CmdClearColorImage,a->commandBuffer,a->image,a->imageLayout,a->pColor,a->rangeCount,a->pRanges)
DO(CmdClearDepthStencilImage,a->commandBuffer,a->image,a->imageLayout,a->pDepthStencil,a->rangeCount,a->pRanges)
DO(CmdCopyBuffer2,a->commandBuffer,a->pCopyBufferInfo)
DO(CmdCopyImage2,a->commandBuffer,a->pCopyImageInfo)
HANDLER(CmdCopyImageToBuffer2)
{
    UNWRAP(CmdCopyImageToBuffer2);
    const VkCopyImageToBufferInfo2 *p=a->pCopyImageToBufferInfo;
    media_desktop(a->commandBuffer,p);
    vkCmdCopyImageToBuffer2(a->commandBuffer,p);
}
DO(CmdCopyBufferToImage2,a->commandBuffer,a->pCopyBufferToImageInfo)
DO(CmdCopyImageToBuffer,a->commandBuffer,a->srcImage,a->srcImageLayout,a->dstBuffer,a->regionCount,a->pRegions)
DO(CmdCopyBufferToImage,a->commandBuffer,a->srcBuffer,a->dstImage,a->dstImageLayout,a->regionCount,a->pRegions)
DO(CmdUpdateBuffer,a->commandBuffer,a->dstBuffer,a->dstOffset,a->dataSize,a->pData)
HANDLER(CmdBeginRendering)
{
    UNWRAP(CmdBeginRendering);
    const VkRenderingInfo *info=a->pRenderingInfo;
    vkCmdBeginRendering(a->commandBuffer,info);
    if (media.ready && !media.desktop && current->device==media.dev && info->colorAttachmentCount==1 &&
        info->renderArea.extent.width==256 && info->renderArea.extent.height==256 && !info->flags) {
        const VkRenderingAttachmentInfo *att=info->pColorAttachments;
        LabObject *view=media_object((uintptr_t)att->imageView,VK_OBJECT_TYPE_IMAGE_VIEW);
        if (view && view->capture_image && att->storeOp==VK_ATTACHMENT_STORE_OP_STORE) {
            media.rendering=a->commandBuffer;
            media.source=view->capture_image;
            media.layout=att->imageLayout;
        }
    }
}
HANDLER(CmdEndRendering)
{
    UNWRAP(CmdEndRendering);
    vkCmdEndRendering(a->commandBuffer);
    if (media.rendering==a->commandBuffer && media.dev==current->device) {
        media.rendering=NULL;
        media_copy(a->commandBuffer,media.source,media.layout);
    }
}
DO(CmdClearAttachments,a->commandBuffer,a->attachmentCount,a->pAttachments,a->rectCount,a->pRects)
DO(CmdResetQueryPool,a->commandBuffer,a->queryPool,a->firstQuery,a->queryCount)
DO(ResetQueryPool,a->device,a->queryPool,a->firstQuery,a->queryCount)
HANDLER(CreateGraphicsPipelines)
{
    UNWRAP(CreateGraphicsPipelines);
    VkPipeline native[64]={0};
    CHECK(a->pCreateInfos && a->pPipelines && a->createInfoCount && a->createInfoCount<=64);
    a->ret=vkCreateGraphicsPipelines(a->device,a->pipelineCache,a->createInfoCount,
                                     a->pCreateInfos,NULL,native);
    if (a->ret!=VK_SUCCESS)
        fprintf(stderr,"LAB ctx=%u graphics result=%d\n",current->id,a->ret);
    for (unsigned i=0;i<a->createInfoCount;i++)
        if (native[i]) bind_object((uintptr_t)a->pPipelines[i],VK_OBJECT_TYPE_PIPELINE,(uintptr_t)native[i]);
}
MAKE(CreateRenderPass,VkRenderPass,RENDER_PASS,pRenderPass,a->device,a->pCreateInfo,NULL)
MAKE(CreateRenderPass2,VkRenderPass,RENDER_PASS,pRenderPass,a->device,a->pCreateInfo,NULL)
MAKE(CreateFramebuffer,VkFramebuffer,FRAMEBUFFER,pFramebuffer,a->device,a->pCreateInfo,NULL)
DROP(RenderPass,renderPass)
DROP(Framebuffer,framebuffer)
DO(CmdWriteTimestamp2,a->commandBuffer,a->stage,a->queryPool,a->query)
DO(CmdSetViewportWithCount,a->commandBuffer,a->viewportCount,a->pViewports)
DO(CmdSetScissorWithCount,a->commandBuffer,a->scissorCount,a->pScissors)
DO(CmdSetViewport,a->commandBuffer,a->firstViewport,a->viewportCount,a->pViewports)
DO(CmdSetScissor,a->commandBuffer,a->firstScissor,a->scissorCount,a->pScissors)
DO(CmdSetEvent2,a->commandBuffer,a->event,a->pDependencyInfo)
DO(CmdDraw,a->commandBuffer,a->vertexCount,a->instanceCount,a->firstVertex,a->firstInstance)
#define GRAPHICS_HANDLERS ON(GetDeviceBufferMemoryRequirements),ON(GetDeviceImageMemoryRequirements), \
    ON(GetDescriptorSetLayoutSupport),ON(GetImageMemoryRequirements2),ON(GetImageSubresourceLayout), \
    ON(BindImageMemory2),ON(ResetCommandPool),ON(CreateImage),ON(CreateImageView),ON(CreateBufferView), \
    ON(CreateSampler),ON(CreatePipelineCache),ON(CreateQueryPool),ON(CreateEvent),ON(DestroyImage), \
    ON(DestroyImageView),ON(DestroyBufferView),ON(DestroySampler),ON(DestroyQueryPool),ON(DestroyEvent), \
    ON(DestroyPipelineCache),ON(CmdClearColorImage),ON(CmdClearDepthStencilImage),ON(CmdCopyBuffer2), \
    ON(CmdCopyImage2),ON(CmdCopyImageToBuffer2),ON(CmdCopyBufferToImage2),ON(CmdCopyImageToBuffer), \
    ON(CmdCopyBufferToImage),ON(CmdUpdateBuffer),ON(CmdBeginRendering),ON(CmdEndRendering), \
    ON(CmdClearAttachments),ON(CmdResetQueryPool),ON(ResetQueryPool),ON(CreateGraphicsPipelines), \
    ON(CreateRenderPass),ON(CreateRenderPass2),ON(CreateFramebuffer),ON(DestroyRenderPass), \
    ON(DestroyFramebuffer),ON(ResetDescriptorPool),ON(CmdWriteTimestamp2),ON(CmdSetViewportWithCount), \
    ON(CmdSetScissorWithCount),ON(CmdSetViewport),ON(CmdSetScissor),ON(CmdSetEvent2),ON(CmdDraw), \
    ON(GetBufferDeviceAddress),ON(CmdBlitImage2),ON(CmdResolveImage2),ON(CmdCopyImage), \
    ON(CmdExecuteCommands),ON(CmdBeginQuery),ON(CmdEndQuery),ON(CmdCopyQueryPoolResults), \
    ON(CmdWriteTimestamp),ON(CmdResetEvent2),ON(CmdWaitEvents2)
