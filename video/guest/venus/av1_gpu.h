#ifndef EVQ_VENUS_AV1_GPU_H
#define EVQ_VENUS_AV1_GPU_H
#include "av1.h"
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

enum evq_av1_output {
    EVQ_OUTPUT_CPU = 0, EVQ_OUTPUT_COPY = 1, EVQ_OUTPUT_ASYNC = 2, EVQ_OUTPUT_DIRECT = 3
};

/* Borrowed until close. Only the caller creates/destroys the logical device.
 * The optional lock pair serializes access to a shared video submit queue. */
typedef struct {
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    void *user;
    void (*lock)(void *user);
    void (*unlock)(void *user);
} evq_av1_gpu;

typedef struct {
    VkImage image;
    VkExtent2D size;
    VkFormat format;
    VkImageUsageFlags usage;
    VkImageCreateFlags flags;
    VkImageLayout layout;
    uint32_t layer, layers, concurrent, shared;
    /* The graphics producer signals ready before returning the texture.
     * Video waits on it, writes the image, then signals done for its reader.
     * Each timeline may have only one outstanding writer for a given value. */
    VkSemaphore timeline;
    /* Null means use timeline for both directions. An independent producer
     * fence has its own value domain and must outlive the video submission. */
    VkSemaphore ready_timeline;
    uint64_t ready, done;
    /* Optional lifetime token. On successful submission the decoder retains
     * one reference until this work retires. Direct arrays are retained for
     * as long as they are used for references, including between submits. */
    void *owner;
    void (*retain)(void *owner);
    void (*release)(void *owner);
} evq_av1_target;

/* Attach once, before first submit, to a deferred decoder opened on the
 * corresponding adapter. The queue must be dedicated to video + transfer. */
int evq_av1_attach(evq_av1 *d, const evq_av1_gpu *gpu, enum evq_av1_output mode,
                   evq_av1_error *err);
int evq_av1_submit_gpu(evq_av1 *d, const void *picture, uint32_t picture_bytes,
                       const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                       uint32_t size, const evq_av1_target *target, evq_av1_error *err);
enum evq_av1_output evq_av1_output_mode(const evq_av1 *d);
/* Logical bitstream buffer capacity, excluding driver allocation overhead. */
uint64_t evq_av1_input_bytes(const evq_av1 *d);
int evq_av1_drain(evq_av1 *d, evq_av1_error *err);
#ifdef __cplusplus
}
#endif
#endif
