/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EVQ_UPLOAD_H
#define EVQ_UPLOAD_H

typedef struct EvqArea {
    uint32_t x, y, x2, y2;
} EvqArea;

/*
 * Main-loop only. The lifetime of this state is the EGL display, not the
 * async job. Pixels are gathered ONCE in place of vrend's temporary gather.
 * No guest mapping or staging pointer may reach the encoder.
 */
typedef struct EvqUpload {
    uint8_t *pixels;
    uint32_t w, h, source, names[2];
    EvqArea need[2];
    bool available, blocked, unpublished;
    struct EvqSnapshot *pending;
    uint64_t transfers, full, gathered, uploads, uploaded, draws, skips;
    uint64_t sessions, restores, errors, bypass, rows, multi, core;
    void (*release)(struct EvqUpload *u);
} EvqUpload;

static inline void evq_include(EvqArea *a, uint32_t x, uint32_t y,
                               uint32_t w, uint32_t h)
{
    if (!a->x2 || x < a->x) {
        a->x = x;
    }
    if (!a->x2 || y < a->y) {
        a->y = y;
    }
    if (a->x2 < x + w) {
        a->x2 = x + w;
    }
    if (a->y2 < y + h) {
        a->y2 = y + h;
    }
}

/* Validate every byte before changing the last valid image. Advance through
 * the backing vectors only once, including rows split across guest pages.
 * The caller limits the dimensions to 4096x4096. */
static inline bool evq_gather(EvqUpload *u, const struct iovec *v, unsigned n,
                              uint64_t off, uint32_t x, uint32_t y,
                              uint32_t w, uint32_t h)
{
    uint64_t pitch = (uint64_t)u->w * 4, span, limit;
    size_t i = 0, row = (size_t)w * 4;
    uint8_t *dst;

    if (!v || !u->pixels || !w || !h || u->w > 4096 || u->h > 4096 ||
        w > u->w || h > u->h || x > u->w - w || y > u->h - h) {
        return false;
    }
    span = (h - 1) * pitch + row;
    if (off > UINT64_MAX - span) {
        return false;
    }
    limit = off + span;
    for (; i < n && limit; i++) {
        if (!v[i].iov_base && v[i].iov_len) {
            return false;
        }
        limit = v[i].iov_len >= limit ? 0 : limit - v[i].iov_len;
    }
    if (limit) {
        return false;
    }
    dst = u->pixels + y * pitch + x * 4;
    i = 0;
    for (uint32_t k = 0; k < h; k++) {
        size_t done = 0;
        while (done < row) {
            while (off >= v[i].iov_len) {
                off -= v[i++].iov_len;
            }
            size_t len = v[i].iov_len - off;
            if (len > row - done) {
                len = row - done;
            }
            memcpy(dst + k * pitch + done, (const uint8_t *)v[i].iov_base + off, len);
            off += len;
            done += len;
        }
        off += pitch - row;
    }
    evq_include(&u->need[0], x, y, w, h);
    evq_include(&u->need[1], x, y, w, h);
    u->unpublished = true;
    u->transfers++;
    u->gathered += row * h;
    u->full += w == u->w && h == u->h;
    u->multi += n > 1;
    return true;
}
#endif
