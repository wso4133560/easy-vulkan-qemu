/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EVQ_VNC_H
#define EVQ_VNC_H
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>

/* Main-loop state only. The QEMU encoder and socket throttle remain authoritative. */
typedef struct EvqVncPace {
    bool enabled, bands, pending;
    int64_t active_until;
} EvqVncPace;

enum { EVQ_VNC_KICK_MS = 2, EVQ_VNC_RETRY_MS = 6 };

static inline bool evq_vnc_wake(const EvqVncPace *p, bool writable, bool queued)
{
    return p->enabled && writable && (p->pending || queued);
}

/* Called after a successful server surface refresh, never on a trylock miss.
 * A display which does not push damage still needs a bounded polling tail. */
static inline int evq_vnc_interval(EvqVncPace *p, int64_t now,
                                   bool activity, bool ready, int previous,
                                   int base, int step, int idle)
{
    p->pending = false;
    if (activity) {
        p->active_until = now + 160;
    }
    if (now < p->active_until) {
        return ready && base > 12 ? 12 : base;
    }
    if (previous < base) {
        return base;
    }
    return previous >= idle - step ? idle : previous + step;
}

static inline unsigned evq_vnc_count(unsigned long v)
{
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_popcountl(v);
#else
    unsigned n = 0;
    while (v) {
        ++n;
        v &= v - 1;
    }
    return n;
#endif
}

/* 'width' counts dirty bitmap bits, NOT pixels. Only OR in additional bits.
 * Reject thin/sparse bands and bound the added lossless work per band.
 * Rows outside the client width and stride padding are left untouched. */
static inline void evq_vnc_bands(unsigned long *map, unsigned stride,
                                unsigned width, unsigned height)
{
    const unsigned bits = sizeof(unsigned long) * CHAR_BIT;
    const unsigned words = (width + bits - 1) / bits;
    const unsigned long tail = width % bits ? (1UL << (width % bits)) - 1 : ~0UL;
    if (!words || words > stride) {
        return;
    }
    for (unsigned y = 0; y < height; y += 8) {
        unsigned rows = height - y < 8 ? height - y : 8;
        unsigned long *band = map + y * stride;
        unsigned before = 0, after = 0;
        for (unsigned w = 0; w < words; ++w) {
            unsigned long merged = 0;
            unsigned long mask = w + 1 == words ? tail : ~0UL;
            for (unsigned r = 0; r < rows; ++r) {
                unsigned long value = band[r * stride + w] & mask;
                merged |= value;
                before += evq_vnc_count(value);
            }
            after += evq_vnc_count(merged) * rows;
        }
        if (before < 32 || before == after || after * 2 > before * 3) {
            continue;
        }
        for (unsigned w = 0; w < words; ++w) {
            unsigned long merged = 0;
            for (unsigned r = 0; r < rows; ++r) {
                merged |= band[r * stride + w];
            }
            merged &= w + 1 == words ? tail : ~0UL;
            for (unsigned r = 0; r < rows; ++r) {
                band[r * stride + w] |= merged;
            }
        }
    }
}
#endif

