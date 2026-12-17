#pragma once
#include "vn_cs.h"

#define VN_TRACE_FUNC() ((void)0)

struct vn_ring {
    uint8_t reply[MAX_PACKET];
    uint32_t commands;
};
struct vn_ring_submit_command {
    struct vn_cs_encoder enc;
    struct vn_cs_decoder dec;
    size_t expected;
};

static inline struct vn_cs_encoder *
vn_ring_submit_command_init(struct vn_ring *ring, struct vn_ring_submit_command *s,
                            void *data, size_t size, size_t reply_size)
{
    CHECK(size && size <= MAX_PACKET && reply_size <= MAX_PACKET);
    s->enc.out = (struct writer){data, size, 0};
    s->expected = reply_size;
    return &s->enc;
}

static inline void vn_ring_submit_command(struct vn_ring *ring, struct vn_ring_submit_command *s)
{
    struct writer *w = &s->enc.out;
    CHECK(w->used == w->capacity);
#ifdef EVQ_GUEST
    guest_submit(w->base, w->used, ring->reply, s->expected);
    uint32_t n = s->expected;
#else
    send_packet(w->base, w->used);
    uint32_t n = receive_packet(ring->reply);
#endif
    CHECK(n <= s->expected && (n != 0) == (s->expected != 0));
    s->dec.in = (struct reader){ring->reply, n};
    ring->commands++;
}

static inline struct vn_cs_decoder *
vn_ring_get_command_reply(struct vn_ring *ring, struct vn_ring_submit_command *s)
{ return &s->dec; }

static inline void vn_ring_free_command_reply(struct vn_ring *ring, struct vn_ring_submit_command *s)
{ CHECK(!s->dec.in.left); }
