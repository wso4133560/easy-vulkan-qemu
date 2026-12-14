#include "pipeline.h"
#include <stdio.h>

#define EXPECT(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define HANDLE(T, x) ((T)(uintptr_t)(x))

int main(void)
{
    EXPECT(evq_bitstream_stride(3, 1, 256) == 65536);
    EXPECT(evq_bitstream_stride(3, 65536, 65536) == 65536);
    EXPECT(!evq_bitstream_stride(3, 65537, 256));
    EXPECT(!evq_bitstream_stride(3, 1, 131072));
    EXPECT(!evq_bitstream_stride(3, 1, UINT64_MAX));
    EXPECT(!evq_bitstream_stride(3, 1, 0));
    EXPECT(!evq_bitstream_stride(3, 1, 3));
    EXPECT(!evq_bitstream_stride(1, 1, 256));
    EXPECT(!evq_bitstream_stride(0, 1, 256));
    EXPECT(!evq_bitstream_stride(4, 1, 256));
    EXPECT(evq_bitstream_capacity(1, 256) == 65536);
    EXPECT(evq_bitstream_capacity(65536, 256) == 65536);
    EXPECT(evq_bitstream_capacity(65537, 256) == 131072);
    EXPECT(evq_bitstream_capacity(300, 262144) == 262144);
    EXPECT(evq_bitstream_capacity(EVQ_BITSTREAM, 64) == EVQ_BITSTREAM);
    EXPECT(!evq_bitstream_capacity(EVQ_BITSTREAM + 1, 64));
    EXPECT(!evq_bitstream_capacity(0, 1));
    EXPECT(!evq_bitstream_capacity(8, 0));
    EXPECT(!evq_bitstream_capacity(8, 3));
    EXPECT(!evq_bitstream_capacity(2, UINT32_MAX));
    const VkExtent2D size = {1280, 720};
    evq_av1_target t = {
        .image = HANDLE(VkImage, 1), .size = {1280, 720}, .layers = 1,
        .layout = VK_IMAGE_LAYOUT_GENERAL, .format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT, .concurrent = 1,
        .timeline = HANDLE(VkSemaphore, 2), .ready = 1, .done = 2,
    };
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_COPY) == EVQ_OUTPUT_COPY);
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_ASYNC) == EVQ_OUTPUT_ASYNC);
    /* Single-slice Chromium shared images cannot serve as an entire DPB. */
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT) == EVQ_OUTPUT_ASYNC);
    t.layer = 1;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_ASYNC));
    t.layers = 16;
    t.usage |= VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT) == EVQ_OUTPUT_DIRECT);
    t.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT) == EVQ_OUTPUT_ASYNC);
    t.flags = 0;
    t.layers = 8;
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT) == EVQ_OUTPUT_ASYNC);
    t.layers = 16;
    t.shared = 1;
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT) == EVQ_OUTPUT_ASYNC);
    t.shared = 0;
    t.size.height = 718;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_COPY));
    t.size.height = 720;
    t.concurrent = 0;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_ASYNC));
    t.concurrent = 1;
    t.done = t.ready;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT));
    /* Independent producer/consumer timelines need not be numerically ordered. */
    t.ready_timeline = HANDLE(VkSemaphore, 7);
    t.ready = 251;
    t.done = 1;
    EXPECT(evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT) == EVQ_OUTPUT_DIRECT);
    t.done = 0;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT));
    t.done = 1;
    t.ready_timeline = t.timeline;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_DIRECT));
    t.ready_timeline = VK_NULL_HANDLE;
    t.ready = 1;
    t.done = 2;
    t.format = VK_FORMAT_R8_UNORM;
    EXPECT(!evq_target_path(&t, size, size, EVQ_OUTPUT_COPY));

    /* A new session may bind another type of output. A live session cannot
     * migrate DPB ownership just because a caller changed the next view. */
    EXPECT(evq_valid_rebind(EVQ_OUTPUT_DIRECT, EVQ_OUTPUT_ASYNC, 0));
    EXPECT(evq_valid_rebind(EVQ_OUTPUT_ASYNC, EVQ_OUTPUT_DIRECT, 0));
    EXPECT(!evq_valid_rebind(EVQ_OUTPUT_DIRECT, EVQ_OUTPUT_ASYNC, 1));
    EXPECT(!evq_valid_rebind(EVQ_OUTPUT_ASYNC, EVQ_OUTPUT_DIRECT, 1));
    EXPECT(!evq_valid_rebind(EVQ_OUTPUT_DIRECT, EVQ_OUTPUT_COPY, 0));
    EXPECT(!evq_valid_rebind(EVQ_OUTPUT_CPU, EVQ_OUTPUT_DIRECT, 0));
    evq_surface_set state = {0};
    t.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    t.layer = 12;
    EXPECT(evq_surface_accept(&state, &t, 3, 0));
    EXPECT(state.layers[3] == 12 && state.active == 8);
    t.layer = 7;
    EXPECT(evq_surface_accept(&state, &t, 5, 8));
    EXPECT(state.layers[5] == 7 && state.active == 40);
    t.layer = 12;
    EXPECT(!evq_surface_accept(&state, &t, 4, 40)); /* still a live ref */
    EXPECT(state.active == 40);
    EXPECT(evq_surface_accept(&state, &t, 4, 32)); /* released */
    EXPECT(state.active == 48 && state.layers[4] == 12);
    t.image = HANDLE(VkImage, 7);
    EXPECT(!evq_surface_accept(&state, &t, 0, 32)); /* never switch arrays in a sequence */
    EXPECT(!evq_surface_accept(&state, &t, 0, 0));
    EXPECT(!evq_surface_accept(&state, &t, EVQ_DPB, 0));
    puts("video surface selection, timeline and DPB ownership passed");
    return 0;
}
