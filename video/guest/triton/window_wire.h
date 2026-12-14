/* Private, opt-in coherent Blt trailer. Both endpoints use interlocked
 * release/acquire operations. Only the allocation owner can initiate a slot.
 * No addresses, strides, or region offsets are supplied by the peer. */
#pragma once
#define EVQ_FRAME_QUEUE 0x7653u
#define EVQ_FRAME_READY 0x7654u
typedef struct evq_frame_request {
    unsigned long long src, dst;
    unsigned int version, stream, index, ticket, width, height, accepted, reserved;
} evq_frame_request;
#define EVQ_FRAME_BIND 0x7651u
#define EVQ_FRAME_V1 0x31514645u
#define EVQ_FRAME_MAX 0x7ffffffeu
#define EVQ_FRAME_BYTES(w,h) ((((unsigned long long)(w)*(h)*4u)+63u)&~63ull)
typedef struct evq_frame_binding {
    unsigned long long cookie;
    unsigned int version, stream, index, width, height, accepted;
} evq_frame_binding;
typedef struct evq_frame_wire {
    volatile LONG64 stream, index, issued, written;
    volatile LONG64 consumed, rejected, waited, route;
} evq_frame_wire;
static inline int evq_frame_shape(unsigned int w, unsigned int h) {
    return w && h && w <= 4096 && h <= 4096 && w*h <= 2097152;
}
static inline int evq_frame_next(unsigned long long previous, unsigned long long issued) {
    return issued && issued <= EVQ_FRAME_MAX && previous + 1 == issued;
}
static inline int evq_frame_valid(unsigned long long stream, unsigned int index,
                                  unsigned long long observed, unsigned long long observedIndex) {
    return stream && index < 3 && observed == stream && observedIndex == index;
}
static inline int evq_frame_state(unsigned int ticket, unsigned long long issued,
                                  unsigned long long written, unsigned long long rejected) {
    if (!ticket || ticket > EVQ_FRAME_MAX || issued != ticket ||
        rejected || written > issued || written+1 < issued) return -1;
    return written == issued ? 1 : 0;
}

/* Read-only diagnostic snapshot. All counters are scoped to this device
 * or a private, coherent allocation already open on the calling device. */
#define EVQ_FRAME_PROBE 0x7655u
typedef struct evq_frame_probe {
    unsigned long long cookie;
    unsigned int version, accepted;
    unsigned int blt, flip, render, other;
    unsigned int matched, generated, copied, flags;
} evq_frame_probe;
