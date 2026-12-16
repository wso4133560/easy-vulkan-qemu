/* SPDX-License-Identifier: GPL-2.0-or-later
 * One credit reserved until the main loop consumes the borrowed access unit.
 * Main owns owner/timer and all RFB state. Worker owns the encoder. Job and
 * pool transfer exclusively through queue push and BH scheduling. No join.
 */
typedef struct EvqEvent {
    int64_t offer, compose, input, begin, queued, wake, ready, done, consume;
    int64_t lock, append, first, last, ack;
    uint64_t seq, slot, ticket, end, size, depth, reset, generation, pts;
    EvqStages codec;
} EvqEvent;

typedef struct EvqLog {
    unsigned used, samples, delays;
    EvqEvent row[4096];
    /* Diagnostic only. Include merged compositions and timer service gaps.
     * Pair wall and monotonic clocks for the built-in VirtIO trace. */
    struct {
        int64_t begin, composed, input, wall, sampled;
    } sample[8192];
    struct {
        int64_t previous, now;
    } delay[1024];
    QEMUTimer *pulse;
    int64_t last;
} EvqLog;

static void evq_pulse(void *opaque)
{
    EvqLog *log = opaque;
    int64_t now = g_get_monotonic_time();

    if (log->last && now - log->last >= 5000) {
        if (log->delays < G_N_ELEMENTS(log->delay)) {
            log->delay[log->delays].previous = log->last;
            log->delay[log->delays].now = now;
        }
        log->delays++;
    }
    log->last = now;
    timer_mod(log->pulse, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 2);
}

typedef struct EvqAsync {
    VncConnection *owner;
    QEMUBH *bh;
    QEMUTimer *timer;
    GAsyncQueue *jobs;
    EvqPool pool;
    EvqAvcOutput packet;
    EvqEvent event;
    unsigned slot, delay, fail;
    bool force, ok, trace;
    uint64_t seq;
} EvqAsync;

static unsigned evq_workers; /* main loop only, includes retiring workers */
static char evq_quit;

static void evq_write_sample(VncConnection *vc, int64_t start, size_t n)
{
    int64_t now = g_get_monotonic_time();
    size_t bytes = vc->vs.output.offset;

    vc->writes++;
    vc->partial += n < bytes;
    vc->max_output = MAX(vc->max_output, bytes);
    vc->write_us += now - start;
    vc->max_write_us = MAX(vc->max_write_us, now - start);
    vc->wire += n;
    if (vc->events && n) {
        for (unsigned i = vc->events->used; i; i--) {
            EvqEvent *e = &vc->events->row[i - 1];
            if (e->last) {
                break;
            }
            if (!e->first && vc->wire > e->end - e->size) {
                e->first = now;
            }
            if (vc->wire >= e->end) {
                e->last = now;
            }
        }
    }
}

static void evq_ack_sample(VncState *vs, uint64_t ticket)
{
    EvqLog *log = container_of(vs, VncConnection, vs)->events;
    for (unsigned i = log ? log->used : 0; i; i--) {
        if (log->row[i - 1].ticket == ticket) {
            log->row[i - 1].ack = g_get_monotonic_time();
            break;
        }
    }
}

static void evq_log_close(VncConnection *vc)
{
    EvqLog *log = vc->events;
    if (!log) {
        return;
    }
    /* Diagnostic sockets only. No per-frame synchronous I/O during playback. */
    timer_free(log->pulse);
    for (unsigned i = 0; i < MIN(log->samples, G_N_ELEMENTS(log->sample)); i++) {
        fprintf(stderr, "EVQ-S %u %ld %ld %ld %ld %ld\n", i + 1,
                log->sample[i].begin, log->sample[i].composed,
                log->sample[i].input, log->sample[i].wall, log->sample[i].sampled);
    }
    for (unsigned i = 0; i < MIN(log->delays, G_N_ELEMENTS(log->delay)); i++) {
        fprintf(stderr, "EVQ-J %ld %ld\n", log->delay[i].previous, log->delay[i].now);
    }
    info_report("EVQ-Probe samples=%u delays=%u truncated=%d", log->samples,
                log->delays, log->samples > G_N_ELEMENTS(log->sample) ||
                log->delays > G_N_ELEMENTS(log->delay));
    for (unsigned i = 0; i < log->used; ++i) {
        EvqEvent *e = &log->row[i];
        EvqStages *t = &e->codec;
        fprintf(stderr, "EVQ-T %lu %lu %lu %lu %lu %lu %lu %lu %lu"
                " %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld"
                " %ld %ld %ld %ld %ld %ld %ld %ld %ld\n",
                e->seq, e->slot, e->ticket, e->size, e->depth, e->reset,
                e->generation, e->pts, e->end,
                e->offer, e->compose, e->input, e->begin, e->queued, e->wake,
                e->ready, t->start, t->opened, t->registered, t->mapped,
                t->submit, t->locked, t->copied, t->unlocked, t->unmapped,
                e->done, e->consume, e->lock, e->append, e->first, e->last, e->ack);
    }
    info_report("EVQ-Trace rows=%u overflow=%d", log->used, vc->frames > log->used);
    g_free(log);
    vc->events = NULL;
}

static void evq_send(VncConnection *vc, EvqAvcOutput pkt, bool force, EvqEvent *e)
{
    VncState *vs = &vc->vs;
    EvqTexture *tex = vc->texture;

    assert(vc->flow.active && !evq_flow_full(&vc->flow));
    vc->frames++;
    vc->bytes += pkt.count;
    if (e) {
        e->consume = g_get_monotonic_time();
    }
    vnc_lock_output(vs);
    if (e) {
        e->lock = g_get_monotonic_time();
        e->size = vs->output.offset;
    }
    vnc_write_u8(vs, VNC_MSG_SERVER_FRAMEBUFFER_UPDATE);
    vnc_write_u8(vs, 0);
    vnc_write_u16(vs, 1);
    vnc_framebuffer_update(vs, 0, 0, tex->w, tex->h, EVQ_AVC_ENCODING);
    vnc_write_u32(vs, pkt.count);
    vnc_write_u32(vs, pkt.flags);
    vnc_write(vs, pkt.bytes, pkt.count);
    evq_vnc_frame_published(vs);
    if (force) {
        vs->force_update_offset = vs->output.offset;
    }
    if (e && vc->events->used < G_N_ELEMENTS(vc->events->row)) {
        e->append = g_get_monotonic_time();
        e->size = vs->output.offset - e->size;
        e->end = vc->wire + vs->output.offset;
        e->ticket = vc->flow.serial;
        e->depth = vc->flow.live;
        e->reset = pkt.flags;
        vc->events->row[vc->events->used++] = *e;
    }
    vnc_unlock_output(vs);
    vnc_flush(vs);
}

static void evq_failed(VncConnection *vc)
{
    VncState *vs = &vc->vs;
    vc->failures++;
    error_report("EVQ-GL failed, returning to CPU path");
    evq_gl_leave(vs);
    vs->update = VNC_STATE_UPDATE_FORCE;
    evq_vnc_notify(vs->vd, vnc_should_update(vs), true);
}

static void evq_timeout(void *opaque)
{
    EvqAsync *a = opaque;
    if (a->owner) {
        error_report("EVQ-GL encoder timeout, quarantining generation");
        evq_failed(a->owner);
    }
}

static void evq_complete(void *opaque)
{
    EvqAsync *a = opaque;
    VncConnection *vc = a->owner;

    if (!vc) {
        /* An obsolete generation never publishes to a new subscription. */
        g_async_queue_push(a->jobs, &evq_quit);
        return;
    }
    timer_del(a->timer);
    assert(vc->async == a && vc->reserved == 1);
    vc->reserved = 0;
    if (vc->vs.disconnecting || !vc->vs.ioc) {
        evq_gl_leave(&vc->vs);
    } else if (!a->ok) {
        evq_failed(vc);
    } else {
        evq_send(vc, a->packet, a->force, a->trace ? &a->event : NULL);
        evq_gl_wake(&vc->vs, EVQ_DONE);
    }
}

static void evq_retired(void *opaque)
{
    EvqAsync *a = opaque;
    qemu_bh_delete(a->bh);
    g_async_queue_unref(a->jobs);
    g_free(a);
    evq_workers--;
}

static void *evq_encode_thread(void *opaque)
{
    EvqAsync *a = opaque;
    EvqAvc *encoder = NULL;
    EvqPool *p = &a->pool;
    EvqEvent *e = &a->event;

    while (g_async_queue_pop(a->jobs) != &evq_quit) {
        if (a->trace) {
            e->wake = g_get_monotonic_time();
        }
        a->ok = p->ready(p);
        if (a->trace) {
            e->ready = g_get_monotonic_time();
            if (a->delay) {
                g_usleep(a->delay * 1000);
            }
        }
        if (a->fail == a->seq) {
            a->ok = false;
        }
        a->ok = a->ok &&
                evq_avc_timed(&encoder, p->w, p->h, p->names[a->slot],
                              a->force, &a->packet, a->trace ? &e->codec : NULL);
        if (a->trace) {
            e->done = g_get_monotonic_time();
        }
        qemu_bh_schedule(a->bh);
    }
    evq_avc_close(&encoder);
    if (p->destroy) {
        p->destroy(p);
    }
    aio_bh_schedule_oneshot(qemu_get_aio_context(), evq_retired, a);
    return NULL;
}

static void evq_stop(VncConnection *vc)
{
    EvqAsync *a = vc->async;
    if (a) {
        vc->async = NULL;
        a->owner = NULL;
        timer_free(a->timer);
        if (!vc->reserved) {
            g_async_queue_push(a->jobs, &evq_quit);
        }
        vc->reserved = 0;
    }
    vc->pending_gl = false;
}

static EvqAsync *evq_start(VncConnection *vc)
{
    QemuThread thread;
    EvqAsync *a;
    if (evq_workers >= 2) {
        return NULL;
    }
    evq_workers++;
    a = vc->async = g_new0(EvqAsync, 1);
    a->owner = vc;
    a->trace = vc->vs.vd->evq_trace;
    a->delay = vc->vs.vd->evq_delay;
    a->fail = vc->vs.vd->evq_fail;
    a->jobs = g_async_queue_new();
    a->bh = qemu_bh_new(evq_complete, a);
    a->timer = timer_new_ms(QEMU_CLOCK_REALTIME, evq_timeout, a);
    qemu_thread_create(&thread, "evq-nvenc", evq_encode_thread, a, QEMU_THREAD_DETACHED);
    return a;
}
