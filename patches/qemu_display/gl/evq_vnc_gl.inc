/* SPDX-License-Identifier: GPL-2.0-or-later
 * Opt-in, dedicated egl-headless. One whole-desktop H.264 subscriber only.
 * Keep the latest composite on the GPU when both RFB credits are in use.
 */
#include "evq_async.inc"

static void evq_gl_leave(VncState *vs)
{
    VncConnection *vc = container_of(vs, VncConnection, vs);
    EvqTexture *tex = vc->texture;

    if (!tex) {
        return;
    }
    vc->session_frames = 0;
    /* Detach producer FBOs before the idle worker can delete its names.
     * A busy job can only complete via the main loop, after this call. */
    vc->texture = NULL;
    vc->avc_refresh = true;
    if (tex->bind(tex)) {
        evq_avc_close(&vc->gl_encoder);
        /* Refresh the backing surface exactly once before returning to
         * bitmap consumers, including a new client on a static desktop. */
        tex->restore(tex, true, vc->reserved != 0);
        vc->snapshots++;
        evq_invalidate_region(vs);
    } else {
        error_report("EVQ-GL error rebinding during detach");
        vc->failures++;
        vc->gl_encoder = NULL;
        tex->abandon(tex);
    }
    evq_stop(vc);
}

void evq_gl_detach(EvqTexture *tex)
{
    VncDisplay *vd;
    VncState *vs;

    QTAILQ_FOREACH(vd, &vnc_displays, next) {
        QTAILQ_FOREACH(vs, &vd->clients, next) {
            if (container_of(vs, VncConnection, vs)->texture == tex) {
                evq_gl_leave(vs);
            }
        }
    }
}

static void evq_gl_new_viewer(QemuConsole *con)
{
    VncDisplay *vd;
    VncState *vs;

    QTAILQ_FOREACH(vd, &vnc_displays, next) {
        if (vd->dcl.con == con) {
            QTAILQ_FOREACH(vs, &vd->clients, next) {
                evq_gl_leave(vs);
            }
        }
    }
}

static int evq_gl_publish(VncState *vs);

/* Main loop only. The GL producer owns pending_gl until successful handoff.
 * Retain both pending damage and any force request across a busy worker,
 * a full credit window or output throttling. No send from the display hook. */
static void evq_gl_wake(VncState *vs, EvqTrigger trigger)
{
    VncConnection *vc = container_of(vs, VncConnection, vs);

    if (!vs->vd->evq_submit || !vc->texture) {
        if (trigger != EVQ_WRITABLE) {
            evq_vnc_notify(vs->vd, vnc_should_update(vs),
                           vs->has_dirty || vs->update == VNC_STATE_UPDATE_FORCE);
        }
        return;
    }
    if (vs->disconnecting || !vs->ioc || !vc->flow.active ||
        (!vc->pending_gl && vs->update != VNC_STATE_UPDATE_FORCE) ||
        !vnc_should_update(vs)) {
        return;
    }
    if (evq_gl_publish(vs)) {
        vc->submitted[trigger]++;
    }
}

bool evq_gl_offer(QemuConsole *con, DisplaySurface *ds, EvqTexture *tex)
{
    VncDisplay *vd;
    VncState *vs, *one = NULL;
    VncConnection *vc;
    unsigned count = 0;
    EvqFlowRect rect;

    QTAILQ_FOREACH(vd, &vnc_displays, next) {
        if (vd->dcl.con == con) {
            QTAILQ_FOREACH(vs, &vd->clients, next) {
                one = vs;
                ++count;
            }
        }
    }
    if (count != 1) {
        evq_gl_detach(tex);
        return false;
    }
    vs = one;
    vd = vs->vd;
    vc = container_of(vs, VncConnection, vs);
    rect = evq_flow_clip(&vc->flow, tex->w, tex->h);
    if (!vd->evq_gl || !vd->evq_h264 || !vd->pace.enabled || !vc->flow.active ||
        !vs->ioc || vs->disconnecting || vd->ds != ds || vc->failures ||
        vs->client_pf.depth != 24 || vs->vnc_encoding != EVQ_AVC_ENCODING ||
        qatomic_read(&vc->avc_disabled) || vs->job_update != VNC_STATE_UPDATE_NONE ||
        !evq_h264_geometry(tex->w, tex->h) || vs->client_width != tex->w ||
        vs->client_height != tex->h || rect.x || rect.y ||
        rect.w != tex->w || rect.h != tex->h) {
        evq_gl_leave(vs);
        vc->reads++;
        if (vc->flow.active) {
            vc->active_reads++;
        }
        return false;
    }
    vc->texture = tex;
    tex->tracing = vd->evq_trace;
    if (vd->evq_trace && !vc->events) {
        static uint64_t next_connection;
        vc->connection_id = ++next_connection;
        vc->events = g_new0(EvqLog, 1);
        vc->events->pulse = timer_new_ms(QEMU_CLOCK_REALTIME, evq_pulse, vc->events);
        evq_pulse(vc->events);
    }
    if (vc->events) {
        EvqLog *log = vc->events;
        unsigned i = log->samples++;
        vc->last_offer = g_get_monotonic_time();
        if (i < G_N_ELEMENTS(log->sample)) {
            log->sample[i].begin = tex->begin;
            log->sample[i].composed = tex->composite;
            log->sample[i].input = vc->last_offer;
            log->sample[i].wall = g_get_real_time();
            log->sample[i].sampled = g_get_monotonic_time();
        }
    }
    vc->during_encode += vc->reserved != 0;
    vc->offered++;
    vc->merged += vc->pending_gl;
    vc->pending_gl = true;
    vs->has_dirty = 1;
    if (vd->evq_submit) {
        evq_gl_wake(vs, EVQ_COMPOSE);
    } else {
        vd->pace.pending = true;
        evq_vnc_notify(vd, vnc_should_update(vs), true);
    }
    return true;
}

static int evq_gl_publish(VncState *vs)
{
    VncConnection *vc = container_of(vs, VncConnection, vs);
    EvqTexture *tex = vc->texture;
    EvqAvcOutput pkt;
    bool force = vs->update == VNC_STATE_UPDATE_FORCE;
    EvqEvent sample = { 0 };
    EvqEvent *e = vc->events ? &sample : NULL;
    EvqAsync *a = NULL;
    bool ok;

    if (e) {
        e->seq = vc->offered;
        e->offer = tex->begin;
        e->compose = tex->composite;
        e->input = vc->last_offer;
        e->begin = g_get_monotonic_time();
        e->generation = vc->snapshots + 1;
        e->pts = ++vc->session_frames;
    }
    if (vs->vd->evq_async) {
        a = vc->async ? vc->async : evq_start(vc);
        if (!a) {
            evq_failed(vc);
            return 0;
        }
    }
    ok = tex->bind(tex);
    if (ok) {
        if (a) {
            a->force = force;
            if (vs->vd->evq_double) {
                ok = tex->handoff(tex, &a->pool, &a->slot);
            } else {
                a->slot = a->seq % 3;
                ok = tex->copy(tex, &a->pool, a->slot);
            }
            a->seq++;
        } else {
            ok = evq_avc_timed(&vc->gl_encoder, tex->w, tex->h, tex->name,
                               force, &pkt, e ? &e->codec : NULL);
        }
        tex->restore(tex, false, false);
    }
    if (!ok) {
        evq_failed(vc);
        return 0;
    }
    vs->update = VNC_STATE_UPDATE_NONE;
    vs->has_dirty = 0;
    vc->pending_gl = false;
    if (a) {
        vc->reserved = 1;
        if (vs->vd->evq_double) {
            vc->handoffs++;
        } else {
            vc->copies++;
        }
        if (e) {
            e->slot = a->slot;
            e->queued = g_get_monotonic_time();
            a->event = *e;
        }
        timer_mod(a->timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 1000);
        g_async_queue_push(a->jobs, a);
    } else {
        if (e) {
            e->done = g_get_monotonic_time();
        }
        evq_send(vc, pkt, force, e);
    }
    return 1;
}

static void evq_gl_finish(VncConnection *vc)
{
    evq_gl_leave(&vc->vs);
    evq_log_close(vc);
    if (vc->offered) {
        if (vc->vs.vd->evq_submit) {
            uint64_t *n = vc->submitted;
            info_report("EVQ-Submit compose=%" PRIu64 " done=%" PRIu64
                        " ack=%" PRIu64 " force=%" PRIu64 " writable=%" PRIu64
                        " poll=%" PRIu64 " bypass=%" PRIu64,
                        n[EVQ_COMPOSE], n[EVQ_DONE], n[EVQ_ACK], n[EVQ_FORCE],
                        n[EVQ_WRITABLE], n[EVQ_POLL], vc->direct_refresh);
        }
        if (vc->vs.vd->evq_double) {
            info_report("EVQ-Double handoffs=%" PRIu64, vc->handoffs);
        }
        info_report("EVQ-Async on=%d copies=%lu merged=%lu writes=%lu partial=%lu"
                    " wire=%lu peak_bytes=%lu write_us=%ld max_write_us=%ld"
                    " overlap=%lu connection=%lu",
                    vc->vs.vd->evq_async, vc->copies, vc->merged, vc->writes,
                    vc->partial, vc->wire, vc->max_output, vc->write_us, vc->max_write_us,
                    vc->during_encode, vc->connection_id);
    }
    if (vc->flow.sent || vc->offered) {
        info_report("EVQ-GL on=%d offered=%" PRIu64 " frames=%" PRIu64
                    " bytes=%" PRIu64 " reads=%" PRIu64 " active_reads=%" PRIu64
                    " snapshots=%" PRIu64 " failures=%" PRIu64,
                    vc->vs.vd->evq_gl, vc->offered, vc->frames, vc->bytes,
                    vc->reads, vc->active_reads, vc->snapshots, vc->failures);
    }
}
