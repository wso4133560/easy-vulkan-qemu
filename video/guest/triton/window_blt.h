/* Tight BGRA destination, byte-pitched guest staging texture. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct { uint32_t width, height, format; } evq_blt_key;

static inline bool evq_matches(evq_blt_key k, uint32_t w, uint32_t h, uint32_t fmt)
{
    return k.width == w && k.height == h && k.format == fmt;
}

static inline bool evq_copy_rows(void *dst, const void *src, uint32_t pitch,
                                 uint32_t w, uint32_t h, bool rgba)
{
    if (!dst || !src || !w || !h || w > pitch / 4 || h > SIZE_MAX / pitch) return false;
    size_t row = (size_t)w * 4;
    if (!rgba && pitch == row) {
        memcpy(dst, src, row * h);
        return true;
    }
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *s = (const uint8_t *)src + (size_t)y * pitch;
        uint8_t *d = (uint8_t *)dst + y * row;
        if (!rgba) memcpy(d, s, row);
        else for (size_t i = 0; i < row; i += 4) {
            d[i] = s[i+2];
            d[i+1] = s[i+1];
            d[i+2] = s[i];
            d[i+3] = s[i+3];
        }
    }
    return true;
}

/* Reserve a 64-pixel size class on the first window blit. Adjacent sizes
 * (client area, child video window, browser chrome) share one unmapped
 * scratch surface. Never round past the per-entry cache budget. */
#define EVQ_BLT_MAX_PIXELS 2097152u
static inline evq_blt_key evq_reserve(uint32_t w, uint32_t h, uint32_t fmt)
{
    evq_blt_key k = {w,h,fmt};
    if (w >= 256 && h >= 256 && w <= 16384 && h <= 16384) {
        uint32_t x = (w + 63u) & ~63u, y = (h + 63u) & ~63u;
        if ((uint64_t)x*y <= EVQ_BLT_MAX_PIXELS) {
            k.width = x;
            k.height = y;
        }
    }
    return k;
}

static inline bool evq_fits(evq_blt_key k, uint32_t w, uint32_t h, uint32_t fmt)
{
    return k.format == fmt && w && h && w <= k.width && h <= k.height;
}

/* In adaptive mode only dispatch when destination allocation can overlap
 * with the source map. Every path still copies and unmaps the current frame. */
static inline bool evq_blt_worker(bool adaptive, bool allocate)
{
    return !adaptive || allocate;
}

/* mip 0 of a private, unshared back buffer can stand in for its export
 * companion for CPU readback. Never bypass an MSAA resolve or a shape
 * conversion. The KMD still gets the coherent copy of this exact frame. */
static inline bool evq_private_source(evq_blt_key src, evq_blt_key companion,
                                      uint32_t samples, uint32_t quality,
                                      uint32_t mips, uint32_t layers)
{
    return src.width && src.height && samples == 1 && !quality &&
           mips == 1 && layers == 1 &&
           evq_matches(companion, src.width, src.height, src.format);
}

/* One unpublished 32-bit color image per device, at most 8 MiB logical.
 * A smaller video plane must not repeatedly evict the larger window. */
static inline bool evq_spare_size(uint32_t width, uint32_t height)
{
    return width >= 256 && height >= 256 &&
           (uint64_t)width * height <= EVQ_BLT_MAX_PIXELS;
}

static inline bool evq_spare_replace(bool pending, bool ready,
                                      uint32_t old_area, uint32_t new_area)
{
    return !pending && (!ready || old_area < new_area);
}

/* A device may present a window and a child video surface concurrently.
 * Bit i refers to descriptor slot i. A matching pending allocation must
 * neither block the DDI nor trigger another speculative allocation. */
enum evq_pair_op { EVQ_PAIR_SKIP, EVQ_PAIR_TAKE, EVQ_PAIR_PREPARE };
typedef struct { enum evq_pair_op op; unsigned slot; } evq_pair_plan;

static inline evq_pair_plan evq_pair_choose(unsigned matches, unsigned pending,
                                            unsigned ready, unsigned next)
{
    matches &= 3u;
    pending &= 3u;
    ready &= 3u;
    evq_pair_plan skip = { EVQ_PAIR_SKIP, 0 };
    if ((pending & ready) || (matches & pending)) return skip;
    if (matches & ready) {
        evq_pair_plan hit = { EVQ_PAIR_TAKE, (matches & ready & 1u) ? 0u : 1u };
        return hit;
    }
    unsigned eligible = 3u & ~(pending | ready);
    if (!eligible) eligible = 3u & ~pending;
    if (!eligible) return skip;
    next &= 1u;
    evq_pair_plan prep = { EVQ_PAIR_PREPARE, (eligible & (1u << next)) ? next : next ^ 1u };
    return prep;
}

/* GetCompletedValue returns UINT64_MAX on device removal. It is never
 * permission to consume a mapped pointer. Only Map can grant CPU access. */
static inline bool evq_copy_complete(uint64_t value, uint64_t ticket)
{
    return ticket && value != UINT64_MAX && value >= ticket;
}

/* Only accept a strictly smaller candidate close to the aspect ratio
 * of the decoded picture. Allow at most two pixels of rounding per axis.
 * A hint never relaxes the exact descriptor check when taking a texture. */
static inline bool evq_video_extent(uint32_t w, uint32_t h, uint32_t frame_w,
                                    uint32_t frame_h, uint32_t outer_w, uint32_t outer_h)
{
    if (!frame_w || !frame_h || w > outer_w || h > outer_h ||
        (w == outer_w && h == outer_h) || !evq_spare_size(w,h)) return false;
    uint64_t a = (uint64_t)w * frame_h, b = (uint64_t)h * frame_w;
    return (a > b ? a - b : b - a) <= 2ull * (frame_w > frame_h ? frame_w : frame_h);
}
