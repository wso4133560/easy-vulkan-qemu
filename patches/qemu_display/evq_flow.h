/* Per-connection RFB ContinuousUpdates / Fence state. Main loop only.
 * A Fence response tracks protocol progress, not display presentation.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef EVQ_FLOW_H
#define EVQ_FLOW_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define EVQ_FLOW_LIMIT 2

typedef struct EvqFlowRect {
    uint16_t x, y, w, h;
} EvqFlowRect;

typedef struct EvqFlow {
    bool ready, active, have_frame;
    EvqFlowRect area;
    uint64_t serial, probe, pending[EVQ_FLOW_LIMIT];
    unsigned live, peak;
    uint64_t sent, acked;
} EvqFlow;

typedef enum EvqFlowReply {
    EVQ_IGNORED, EVQ_INVITE, EVQ_RELEASED
} EvqFlowReply;

static inline uint64_t evq_flow_next(EvqFlow *f)
{
    if (!++f->serial) {
        ++f->serial;
    }
    return f->serial;
}

static inline void evq_flow_stop(EvqFlow *f)
{
    f->active = false;
    f->live = 0;
    memset(f->pending, 0, sizeof(f->pending));
    /* Never rewind serial. Older responses can still be in the socket. */
}

static inline uint64_t evq_flow_offer(EvqFlow *f, bool capable)
{
    if (!capable) {
        evq_flow_stop(f);
        f->ready = false;
        f->probe = 0;
    } else if (!f->ready && !f->probe) {
        f->probe = evq_flow_next(f);
        return f->probe;
    }
    return 0;
}

static inline bool evq_flow_subscribe(EvqFlow *f, bool enable, uint16_t x,
                                      uint16_t y, uint16_t w, uint16_t h)
{
    if (!f->ready) {
        return false;
    }
    if (enable) {
        f->active = true;
        f->area.x = x;
        f->area.y = y;
        f->area.w = w;
        f->area.h = h;
    } else {
        evq_flow_stop(f);
    }
    return true;
}

static inline EvqFlowRect evq_flow_clip(const EvqFlow *f, unsigned w, unsigned h)
{
    EvqFlowRect r = f->area;

    r.w = r.x >= w ? 0 : (r.w > w - r.x ? w - r.x : r.w);
    r.h = r.y >= h ? 0 : (r.h > h - r.y ? h - r.y : r.h);
    return r;
}

static inline bool evq_flow_full(const EvqFlow *f)
{
    return f->live >= EVQ_FLOW_LIMIT;
}

static inline uint64_t evq_flow_publish(EvqFlow *f)
{
    if (!f->active || evq_flow_full(f)) {
        return 0;
    }
    for (unsigned i = 0; i < EVQ_FLOW_LIMIT; ++i) {
        if (!f->pending[i]) {
            f->pending[i] = evq_flow_next(f);
            if (++f->live > f->peak) {
                f->peak = f->live;
            }
            ++f->sent;
            return f->pending[i];
        }
    }
    return 0;
}

static inline EvqFlowReply evq_flow_ack(EvqFlow *f, uint64_t id)
{
    if (!id) {
        return EVQ_IGNORED;
    }
    if (f->probe == id) {
        f->probe = 0;
        f->ready = true;
        return EVQ_INVITE;
    }
    for (unsigned i = 0; i < EVQ_FLOW_LIMIT; ++i) {
        if (f->pending[i] == id) {
            f->pending[i] = 0;
            --f->live;
            ++f->acked;
            return EVQ_RELEASED;
        }
    }
    return EVQ_IGNORED;
}

#endif
