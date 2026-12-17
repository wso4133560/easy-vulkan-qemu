/* DXVK uses the KHR names for commands promoted after Vulkan 1.3. */
#define DEVICE_CMD(name,symbol,...) HANDLER(name) { \
    UNWRAP(name); \
    PFN_vk##symbol command=(PFN_vk##symbol)vkGetDeviceProcAddr(current->device,"vk" #symbol); \
    CHECK(command); command(__VA_ARGS__); }
DO(CmdSetLineWidth,a->commandBuffer,a->lineWidth)
DO(CmdSetDepthBias,a->commandBuffer,a->depthBiasConstantFactor,a->depthBiasClamp,a->depthBiasSlopeFactor)
DO(CmdSetBlendConstants,a->commandBuffer,a->blendConstants)
DO(CmdSetDepthBounds,a->commandBuffer,a->minDepthBounds,a->maxDepthBounds)
DO(CmdSetStencilCompareMask,a->commandBuffer,a->faceMask,a->compareMask)
DO(CmdSetStencilWriteMask,a->commandBuffer,a->faceMask,a->writeMask)
DO(CmdSetStencilReference,a->commandBuffer,a->faceMask,a->reference)
DO(CmdBindIndexBuffer,a->commandBuffer,a->buffer,a->offset,a->indexType)
DO(CmdBindVertexBuffers,a->commandBuffer,a->firstBinding,a->bindingCount,a->pBuffers,a->pOffsets)
DO(CmdSetCullMode,a->commandBuffer,a->cullMode)
DO(CmdSetFrontFace,a->commandBuffer,a->frontFace)
DO(CmdSetPrimitiveTopology,a->commandBuffer,a->primitiveTopology)
DEVICE_CMD(CmdBindIndexBuffer2,CmdBindIndexBuffer2KHR,a->commandBuffer,a->buffer,a->offset,a->size,a->indexType)
DO(CmdBindVertexBuffers2,a->commandBuffer,a->firstBinding,a->bindingCount,a->pBuffers,a->pOffsets,a->pSizes,a->pStrides)
DO(CmdSetDepthTestEnable,a->commandBuffer,a->depthTestEnable)
DO(CmdSetDepthWriteEnable,a->commandBuffer,a->depthWriteEnable)
DO(CmdSetDepthCompareOp,a->commandBuffer,a->depthCompareOp)
DO(CmdSetDepthBoundsTestEnable,a->commandBuffer,a->depthBoundsTestEnable)
DO(CmdSetStencilTestEnable,a->commandBuffer,a->stencilTestEnable)
DO(CmdSetStencilOp,a->commandBuffer,a->faceMask,a->failOp,a->passOp,a->depthFailOp,a->compareOp)
DO(CmdSetRasterizerDiscardEnable,a->commandBuffer,a->rasterizerDiscardEnable)
DO(CmdSetDepthBiasEnable,a->commandBuffer,a->depthBiasEnable)
DO(CmdSetPrimitiveRestartEnable,a->commandBuffer,a->primitiveRestartEnable)
DEVICE_CMD(CmdSetRasterizationSamplesEXT,CmdSetRasterizationSamplesEXT,a->commandBuffer,a->rasterizationSamples)
DEVICE_CMD(CmdSetSampleMaskEXT,CmdSetSampleMaskEXT,a->commandBuffer,a->samples,a->pSampleMask)
DEVICE_CMD(CmdSetAlphaToCoverageEnableEXT,CmdSetAlphaToCoverageEnableEXT,a->commandBuffer,a->alphaToCoverageEnable)
DEVICE_CMD(CmdSetDepthClipEnableEXT,CmdSetDepthClipEnableEXT,a->commandBuffer,a->depthClipEnable)
DEVICE_CMD(CmdSetSampleLocationsEnableEXT,CmdSetSampleLocationsEnableEXT,a->commandBuffer,a->sampleLocationsEnable)
DEVICE_CMD(CmdSetLineRasterizationModeEXT,CmdSetLineRasterizationModeEXT,a->commandBuffer,a->lineRasterizationMode)
DEVICE_CMD(CmdSetVertexInputEXT,CmdSetVertexInputEXT,a->commandBuffer,a->vertexBindingDescriptionCount,a->pVertexBindingDescriptions,a->vertexAttributeDescriptionCount,a->pVertexAttributeDescriptions)
DEVICE_CMD(CmdBindDescriptorSets2,CmdBindDescriptorSets2KHR,a->commandBuffer,a->pBindDescriptorSetsInfo)
DEVICE_CMD(CmdPushConstants2,CmdPushConstants2KHR,a->commandBuffer,a->pPushConstantsInfo)
DEVICE_CMD(CmdSetRenderingAttachmentLocations,CmdSetRenderingAttachmentLocationsKHR,a->commandBuffer,a->pLocationInfo)
DEVICE_CMD(CmdSetRenderingInputAttachmentIndices,CmdSetRenderingInputAttachmentIndicesKHR,a->commandBuffer,a->pInputAttachmentIndexInfo)
DO(CmdDrawIndexed,a->commandBuffer,a->indexCount,a->instanceCount,a->firstIndex,a->vertexOffset,a->firstInstance)
#define DRAW_HANDLERS ON(CmdDrawIndexed),ON(CmdSetLineWidth),ON(CmdSetDepthBias),ON(CmdSetBlendConstants),\
    ON(CmdSetDepthBounds),ON(CmdSetStencilCompareMask),ON(CmdSetStencilWriteMask),\
    ON(CmdSetStencilReference),ON(CmdBindIndexBuffer),ON(CmdBindVertexBuffers),\
    ON(CmdSetCullMode),ON(CmdSetFrontFace),ON(CmdSetPrimitiveTopology),\
    ON(CmdBindIndexBuffer2),ON(CmdBindVertexBuffers2),ON(CmdSetDepthTestEnable),\
    ON(CmdSetDepthWriteEnable),ON(CmdSetDepthCompareOp),ON(CmdSetDepthBoundsTestEnable),\
    ON(CmdSetStencilTestEnable),ON(CmdSetStencilOp),ON(CmdSetRasterizerDiscardEnable),\
    ON(CmdSetDepthBiasEnable),ON(CmdSetPrimitiveRestartEnable),ON(CmdSetRasterizationSamplesEXT),\
    ON(CmdSetSampleMaskEXT),ON(CmdSetAlphaToCoverageEnableEXT),ON(CmdSetDepthClipEnableEXT),\
    ON(CmdSetSampleLocationsEnableEXT),ON(CmdSetLineRasterizationModeEXT),ON(CmdSetVertexInputEXT),\
    ON(CmdBindDescriptorSets2),ON(CmdPushConstants2),ON(CmdSetRenderingAttachmentLocations),\
    ON(CmdSetRenderingInputAttachmentIndices)
