#ifndef EVQ_VENUS_PIPELINE_H
#define EVQ_VENUS_PIPELINE_H
#include "params.h"
#include "av1_gpu.h"

#define EVQ_NV12 VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
#define EVQ_VIDEO_USAGE (VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR)
enum { EVQ_INFLIGHT = 3, EVQ_SMALL_INPUT = 64 * 1024 };

/* The Vulkan alignment is a power of two. Grow a retired slot independently.
 * Never round a malformed packet past the 4 MiB DXVA limit. */
static inline uint32_t evq_bitstream_capacity(uint32_t bytes, uint32_t alignment)
{
    if (!bytes || bytes > EVQ_BITSTREAM || !alignment || alignment > EVQ_BITSTREAM ||
        (alignment & (alignment - 1))) return 0;
    uint32_t capacity = EVQ_SMALL_INPUT;
    while (capacity < bytes || capacity < alignment) capacity *= 2;
    return capacity;
}

/* An unsupported offset alignment just selects private offset-zero buffers. */
static inline uint32_t evq_bitstream_stride(uint32_t depth, uint32_t capacity, VkDeviceSize alignment)
{
    if (depth != EVQ_INFLIGHT || !capacity || capacity > EVQ_SMALL_INPUT ||
        !alignment || EVQ_SMALL_INPUT % alignment) return 0;
    return EVQ_SMALL_INPUT;
}

typedef struct {
    VkImage image;
    uint32_t count, active, layers[EVQ_DPB];
} evq_surface_set;

static inline enum evq_av1_output
evq_target_path(const evq_av1_target *t, VkExtent2D size, VkExtent2D extent, enum evq_av1_output mode)
{
    if (!t || !t->image || !t->timeline || !t->ready || !t->done ||
        ((!t->ready_timeline || t->ready_timeline == t->timeline) && t->done <= t->ready) ||
        t->layer >= t->layers || !t->concurrent || t->format != EVQ_NV12 ||
        t->size.width < size.width || t->size.height < size.height ||
        t->layout != VK_IMAGE_LAYOUT_GENERAL || !(t->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !!t->retain != !!t->release || !!t->retain != !!t->owner ||
        mode < EVQ_OUTPUT_COPY || mode > EVQ_OUTPUT_DIRECT)
        return EVQ_OUTPUT_CPU;
    /* On coincide-only devices without separate reference images, every
     * reference in a session must come from the same layered VkImage. */
    if (mode == EVQ_OUTPUT_DIRECT && (t->shared || t->flags || t->layers < EVQ_DPB ||
        (t->usage & EVQ_VIDEO_USAGE) != EVQ_VIDEO_USAGE ||
        t->size.width < extent.width || t->size.height < extent.height))
        return EVQ_OUTPUT_ASYNC;
    return mode;
}

/* Only these two paths have the same three-slot resources. Resetting a
 * session makes the reference set empty; never migrate live references. */
static inline int evq_valid_rebind(enum evq_av1_output from, enum evq_av1_output to, int initialized)
{
    return !initialized && ((from == EVQ_OUTPUT_DIRECT && to == EVQ_OUTPUT_ASYNC) ||
                            (from == EVQ_OUTPUT_ASYNC && to == EVQ_OUTPUT_DIRECT));
}

static inline int evq_surface_accept(evq_surface_set *s, const evq_av1_target *t,
                                     unsigned dst, uint32_t live)
{
    if (!s || !t || !t->image || t->layer >= t->layers || dst >= EVQ_DPB ||
        (live & ~s->active) || (live & (1u << dst)) ||
        (s->image && (t->image != s->image || t->layers != s->count)))
        return 0;
    for (unsigned i = 0; i < EVQ_DPB; i++)
        if ((live & (1u << i)) && s->layers[i] == t->layer) return 0;
    s->image = t->image;
    s->count = t->layers;
    s->active = live | (1u << dst);
    s->layers[dst] = t->layer;
    return 1;
}
#endif
