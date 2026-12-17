/* SPDX-License-Identifier: GPL-2.0-or-later
 * Included in ui/vnc-jobs.c. One mapping per VncConnection, owned by
 * its worker until vnc_jobs_join() finishes on disconnect.
 */
#include "qemu/uuid.h"

static bool evq_mapping_open(EvqMapping *map)
{
    QemuUUID uuid;
    char name[64] = "Local\\EVQ1-";
    size_t offset = strlen(name);

    qemu_uuid_generate(&uuid);
    memcpy(map->id, uuid.data, sizeof(map->id));
    for (unsigned i = 0; i < sizeof(map->id); i++) {
        snprintf(name + offset + 2 * i, 3, "%02x", map->id[i]);
    }
    map->handle = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                     0, EVQ_MAP_BYTES, name);
    if (!map->handle || GetLastError() == ERROR_ALREADY_EXISTS) {
        evq_mapping_close(map);
        return false;
    }
    map->base = MapViewOfFile(map->handle, FILE_MAP_WRITE, 0, 0, EVQ_MAP_BYTES);
    if (!map->base) {
        evq_mapping_close(map);
        return false;
    }
    return true;
}

/* Called with the display lock. A rejected job follows the standard Raw path.
 * Validate the entire job before touching shared memory or the RFB output.
 */
static bool evq_publish(VncState *vs, VncJob *job, EvqMapping *map)
{
    VncRectEntry *it;
    uint32_t count = 0;
    size_t used = 8;
    uint8_t *p;
    LONG seq;
    int stride;

    bool gpu = vs->vnc_encoding == EVQ_ENCODING_GPU;
    if ((!gpu && vs->vnc_encoding != EVQ_ENCODING_SHM) ||
        vs->client_width > pixman_image_get_width(vs->vd->server) ||
        vs->client_height != pixman_image_get_height(vs->vd->server)) {
        return false;
    }
    QLIST_FOREACH(it, &job->rectangles, next) {
        /* The backing width is rounded up to 16 pixels. Clip the final
         * block to the client's negotiated width, just like Raw. */
        if (!vnc_worker_clamp_rect(vs, job, &it->rect) || ++count > 65535) {
            return false;
        }
        used += 8 + (size_t)it->rect.w * it->rect.h * 4;
        if (used > EVQ_MAP_BYTES) {
            return false;
        }
    }
    if (!count) {
        return false;
    }
    if (gpu) {
        QemuUUID uuid;
        int status;
        if (map->gpu_failed) {
            return false;
        }
        stride = vnc_server_fb_stride(vs->vd);
        qemu_uuid_generate(&uuid);
        status = evq_gpu_begin(&map->gpu, uuid.data, vs->client_width,
                               vs->client_height, vnc_server_fb_ptr(vs->vd, 0, 0), stride);
        if (status == 2) {
            memcpy(map->gpu_id, uuid.data, sizeof(map->gpu_id));
        } else if (status == 1) {
            QLIST_FOREACH(it, &job->rectangles, next) {
                VncRect r = it->rect;
                evq_gpu_rect(map->gpu, r.x, r.y, r.w, r.h,
                             vnc_server_fb_ptr(vs->vd, r.x, r.y), stride);
            }
        }
        if (!status || !evq_gpu_end(map->gpu)) {
            map->gpu_failed = true;
            evq_gpu_close(map->gpu);
            map->gpu = NULL;
            return false;
        }
        vnc_framebuffer_update(vs, 0, 0, vs->client_width, vs->client_height,
                               EVQ_ENCODING_GPU);
        vnc_write(vs, map->gpu_id, sizeof(map->gpu_id));
        return true;
    }
    if (!map->base && !evq_mapping_open(map)) {
        return false;
    }
    /* Odd while writing, even when published. The Qt viewer requests the
     * next frame only after validating the completed copy. */
    InterlockedIncrement((volatile LONG *)map->base);
    memcpy(map->base + 4, &count, 4);
    p = map->base + 8;
    stride = vnc_server_fb_stride(vs->vd);
    QLIST_FOREACH(it, &job->rectangles, next) {
        VncRect r = it->rect;
        uint16_t rect[4] = { r.x, r.y, r.w, r.h };
        const uint8_t *src = vnc_server_fb_ptr(vs->vd, r.x, r.y);
        memcpy(p, rect, sizeof(rect));
        p += sizeof(rect);
        for (int row = 0; row < r.h; row++) {
            memcpy(p, src, r.w * 4);
            p += r.w * 4;
            src += stride;
        }
    }
    seq = InterlockedIncrement((volatile LONG *)map->base);
    vnc_framebuffer_update(vs, 0, 0, vs->client_width, vs->client_height,
                           EVQ_ENCODING_SHM);
    vnc_write(vs, map->id, sizeof(map->id));
    vnc_write_u32(vs, seq);
    vnc_write_u32(vs, used);
    return true;
}
