/* SPDX-License-Identifier: GPL-2.0-or-later
 * Included by ui/vnc.c. All callbacks run on the display main loop, never
 * the encoder. Only a complete update transferred into output earns a fence.
 */
#include "qemu/bswap.h"

#define EVQ_FENCE_ENCODING (-312)
#define EVQ_CONTINUOUS_ENCODING (-313)
#define EVQ_FENCE_MSG 248
#define EVQ_CONTINUOUS_MSG 150
#define EVQ_FENCE_REQUEST (1U << 31)
#define EVQ_FENCE_BEFORE 1U
#define EVQ_FENCE_AFTER 2U

static EvqFlow *evq_flow(VncState *vs)
{
    return &container_of(vs, VncConnection, vs)->flow;
}

/* Caller holds the output lock. RFB Fence has three padding bytes. */
static void evq_write_fence(VncState *vs, uint32_t flags,
                            const uint8_t *data, uint8_t length)
{
    vnc_write_u32(vs, (uint32_t)EVQ_FENCE_MSG << 24);
    vnc_write_u32(vs, flags);
    vnc_write_u8(vs, length);
    if (length) {
        vnc_write(vs, data, length);
    }
}

static void evq_write_ticket(VncState *vs, uint64_t ticket)
{
    uint8_t data[8];

    stq_be_p(data, ticket);
    evq_write_fence(vs, EVQ_FENCE_REQUEST | EVQ_FENCE_BEFORE, data, sizeof(data));
}

/* Called by vnc_jobs_consume_buffer() with the output lock held. Even on
 * a page flip, bytes already merged into the output will reach the client. */
void evq_vnc_frame_published(VncState *vs)
{
    EvqFlow *f = evq_flow(vs);

    if (vs->disconnecting || !vs->ioc) {
        return;
    }
    f->have_frame = true;
    if (f->active) {
        uint64_t ticket = evq_flow_publish(f);

        assert(ticket);
        evq_write_ticket(vs, ticket);
    }
}

static void evq_end_continuous(VncState *vs)
{
    vnc_lock_output(vs);
    vnc_write_u8(vs, EVQ_CONTINUOUS_MSG);
    vnc_unlock_output(vs);
    vnc_flush(vs);
}

/* Changing a clipped region must recover pixels on the same bitmap bit as
 * the previous left or right edge, including when returning to pull mode. */
static void evq_invalidate_region(VncState *vs)
{
    vnc_set_area_dirty(vs->dirty, vs->vd, 0, 0,
                       vnc_width(vs->vd), vnc_height(vs->vd));
    vs->has_dirty = 1;
}

static void evq_offer_continuous(VncState *vs, bool capable)
{
    EvqFlow *f = evq_flow(vs);
    bool end = f->active && !capable;
    uint64_t probe = evq_flow_offer(f, capable);

    if (end) {
        evq_invalidate_region(vs);
        evq_end_continuous(vs);
    }
    if (probe) {
        vnc_lock_output(vs);
        evq_write_ticket(vs, probe);
        vnc_unlock_output(vs);
        vnc_flush(vs);
    }
}

static void evq_client_fence(VncState *vs, uint8_t *data)
{
    EvqFlow *f = evq_flow(vs);
    uint32_t flags = read_u32(data, 4);
    uint8_t size = data[8];

    if (flags & EVQ_FENCE_REQUEST) {
        if (!(f->ready || f->probe)) {
            vnc_client_error(vs);
            return;
        }
        if (flags & EVQ_FENCE_BEFORE) {
            vnc_jobs_join(vs);
        }
        vnc_lock_output(vs);
        evq_write_fence(vs, flags & (EVQ_FENCE_BEFORE | EVQ_FENCE_AFTER),
                        data + 9, size);
        vnc_unlock_output(vs);
        vnc_flush(vs);
    } else if (size == 8) {
        EvqFlowReply reply = evq_flow_ack(f, ldq_be_p(data + 9));

        if (reply == EVQ_INVITE) {
            evq_end_continuous(vs);
        } else if (reply == EVQ_RELEASED) {
            evq_vnc_notify(vs->vd, vnc_should_update(vs),
                           vs->has_dirty || vs->update == VNC_STATE_UPDATE_FORCE);
        }
    }
}

static void evq_client_continuous(VncState *vs, uint8_t *data)
{
    EvqFlow *f = evq_flow(vs);
    bool enable = data[1] != 0;
    EvqFlowRect old = f->area;
    bool active = f->active;

    if (!f->ready) {
        vnc_client_error(vs);
        return;
    }
    /* Publish the previous job using the subscription it was queued for. */
    vnc_jobs_join(vs);
    evq_flow_subscribe(f, enable, lduw_be_p(data + 2), lduw_be_p(data + 4),
                       lduw_be_p(data + 6), lduw_be_p(data + 8));
    if ((active || enable) && vs->update == VNC_STATE_UPDATE_INCREMENTAL) {
        vs->update = VNC_STATE_UPDATE_NONE;
    }
    if ((!f->have_frame && enable) ||
        (active && (!enable || old.x != f->area.x || old.y != f->area.y ||
                    old.w != f->area.w || old.h != f->area.h))) {
        evq_invalidate_region(vs);
    }
    if (!enable) {
        evq_end_continuous(vs);
    }
    evq_vnc_notify(vs->vd, vnc_should_update(vs),
                   vs->has_dirty || vs->update == VNC_STATE_UPDATE_FORCE);
}

static int evq_collect_region(VncState *vs, VncJob *job, EvqFlowRect r)
{
    unsigned first = r.x / VNC_DIRTY_PIXELS_PER_BIT;
    unsigned last = DIV_ROUND_UP(r.x + r.w, VNC_DIRTY_PIXELS_PER_BIT);
    bool dirty = false;

    if (!r.w || !r.h) {
        return 0;
    }
    for (unsigned y = r.y; y < r.y + r.h; ++y) {
        if (find_next_bit(vs->dirty[y], last, first) < last) {
            bitmap_clear(vs->dirty[y], first, last - first);
            dirty = true;
        }
    }
    return dirty ? vnc_job_add_rect(job, r.x, r.y, r.w, r.h) : 0;
}
