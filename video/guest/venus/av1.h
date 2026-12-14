#ifndef EVQ_VENUS_AV1_H
#define EVQ_VENUS_AV1_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct evq_av1 evq_av1;
typedef struct evq_av1_error {
    const char *where; /* static storage */
    int32_t result;
} evq_av1_error;

/* One serial decoder per D3D11 decoder. Never borrows a DXVA input past submit.
 * VENUS_ONLY prevents accidentally benchmarking a native/software adapter. */
enum {
    EVQ_AV1_VENUS_ONLY = 1,
    /* Validate the adapter, queue, dimensions and format now. Create the
     * private logical device/session only for a valid compressed picture. */
    EVQ_AV1_DEFER_RESOURCES = 2
};
/* Optional borrowed instance and physical device from the owning DXVK
 * device. The caller guarantees their lifetime through evq_av1_close.
 * The video queue and logical device remain private to this decoder. */
typedef struct evq_av1_adapter {
    void *instance;
    void *physical;
} evq_av1_adapter;
/* Optional CPU wall-time observer. Called synchronously on the submitter.
 * No callback or data pointer is retained across a successful restart. */
enum evq_av1_event {
    EVQ_REALIZE = 2, EVQ_QUEUE = 3, EVQ_FENCE = 4, EVQ_RETIRE = 11, EVQ_INPUT = 31
};
typedef void (*evq_av1_observer)(void *user, enum evq_av1_event event, int begin);
void evq_av1_observe(evq_av1 *decoder, evq_av1_observer observer, void *user);
int evq_av1_available(const evq_av1_adapter *adapter);
int evq_av1_open_on(evq_av1 **out, uint32_t width, uint32_t height, unsigned flags,
                    const evq_av1_adapter *adapter, evq_av1_error *error);
/* Retire all frame references. Reuse only on this device at the same
 * resolution. The next submit must issue a video coding RESET. */
int evq_av1_restart(evq_av1 *decoder, uint32_t width, uint32_t height);
int evq_av1_open(evq_av1 **out, uint32_t width, uint32_t height, unsigned flags,
                 evq_av1_error *error);
void evq_av1_close(evq_av1 *decoder);
const char *evq_av1_device(const evq_av1 *decoder);

/* On success, the tightly packed NV12 output is valid through EndFrame, until
 * the next submit or close. A failed submit must not be published or retried
 * on another backend mid-GOP. */
int evq_av1_submit(evq_av1 *decoder, const void *picture, uint32_t picture_bytes,
                   const void *tiles, uint32_t tile_bytes, const uint8_t *data,
                   uint32_t size, const uint8_t **output, evq_av1_error *error);
#ifdef __cplusplus
}
#endif
#endif
