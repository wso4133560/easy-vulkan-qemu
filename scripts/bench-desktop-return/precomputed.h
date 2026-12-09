/* All command buffers and one-use acquire semaphores exist before timing.
 * The image-acquisition semaphore orders each submission. Acquiring a WSI
 * image again also permits reuse of its corresponding present semaphore. */
static int run_precomputed(VkDevice dev, VkCommandPool pool, VkQueue q, VkSwapchainKHR swap,
                           VkRenderPass pass, VkFramebuffer *fb, VkSemaphore *drawn,
                           VkExtent2D size, uint32_t count, int srgb, HWND hwnd, int guest) {
    int rc = 1;
    VkSemaphore acquired[frame_count] = {0};
    uint32_t total = 2 * frame_count * count;
    VkCommandBuffer *commands = calloc(total, sizeof(*commands));
    CHECK(commands);
    VkCommandBufferAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandPool = pool,
                                         .commandBufferCount = total};
    VKOK(vkAllocateCommandBuffers(dev, &alloc, commands));
    VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (int id = 1; id <= frame_count; ++id) {
        VKOK(vkCreateSemaphore(dev, &sem, NULL, &acquired[id - 1]));
        for (int state = 0; state < 2; ++state) {
            int r, g, b;
            marker_rgb(id, state, &r, &g, &b);
            VkClearValue color = {
                .color.float32 = {channel(r, srgb), channel(g, srgb), channel(b, srgb), 1}};
            for (uint32_t idx = 0; idx < count; ++idx) {
                VkCommandBuffer cmd = commands[((id - 1) * 2 + state) * count + idx];
                VkCommandBufferBeginInfo begin = {
                    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
                VKOK(vkBeginCommandBuffer(cmd, &begin));
                VkRenderPassBeginInfo pb = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                            .renderPass = pass,
                                            .framebuffer = fb[idx],
                                            .renderArea = {{0, 0}, size},
                                            .clearValueCount = 1,
                                            .pClearValues = &color};
                vkCmdBeginRenderPass(cmd, &pb, VK_SUBPASS_CONTENTS_INLINE);
                vkCmdEndRenderPass(cmd);
                VKOK(vkEndCommandBuffer(cmd));
            }
        }
        if (!(id % 20))
            pump();
    }
    printf("PRECOMPUTED count=%u swap_images=%u target_fps=120\n", total, count);
    double next_frame = now_ms();
    for (int id = 1; id <= frame_count; ++id) {
        while (now_ms() < next_frame) {
            pump();
            Sleep(1);
        }
        next_frame = now_ms() + 1000.0 / 120.0;
        uint32_t idx;
        pump();
        VKOK(vkAcquireNextImageKHR(dev, swap, UINT64_C(5000000000), acquired[id - 1],
                                   VK_NULL_HANDLE, &idx));
        pump();
        if (guest && (id == 1 || id == 120 || id == frame_count)) {
            POINT pt = {32, 32};
            CHECK(WindowFromPoint(pt) == hwnd);
        }
        int state = keys & 1;
        VkCommandBuffer cmd = commands[((id - 1) * 2 + state) * count + idx];
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo sub = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .waitSemaphoreCount = 1,
                            .pWaitSemaphores = &acquired[id - 1],
                            .pWaitDstStageMask = &stage,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd,
                            .signalSemaphoreCount = 1,
                            .pSignalSemaphores = &drawn[idx]};
        VKOK(vkQueueSubmit(q, 1, &sub, VK_NULL_HANDLE));
        VkPresentInfoKHR pre = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                .waitSemaphoreCount = 1,
                                .pWaitSemaphores = &drawn[idx],
                                .swapchainCount = 1,
                                .pSwapchains = &swap,
                                .pImageIndices = &idx};
        VKOK(vkQueuePresentKHR(q, &pre));
        printf("PRESENT %d %d %.3f\n", id, state, now_ms());
    }
    rc = 0;
done:
    vkDeviceWaitIdle(dev);
    for (int i = 0; i < frame_count; ++i)
        if (acquired[i])
            vkDestroySemaphore(dev, acquired[i], NULL);
    free(commands);
    return rc;
}
