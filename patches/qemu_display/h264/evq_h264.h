/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EVQ_H264_H
#define EVQ_H264_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

enum {
    EVQ_AVC_ENCODING = 50,
    EVQ_AVC_RESET_ALL = 2,
    EVQ_AVC_MAX_PACKET = 16 * 1024 * 1024
};

/* One 4:2:0 full desktop per update. Never round a client's visible size. */
static inline bool evq_h264_geometry(int w, int h)
{
    return w >= 160 && w <= 4096 && h >= 96 && h <= 2160 && !((w | h) & 1);
}

static inline unsigned evq_h264_prefix(const uint8_t *p, size_t n)
{
    if (n < 3 || p[0] || p[1]) {
        return 0;
    }
    if (p[2] == 1) {
        return 3;
    }
    return n >= 4 && !p[2] && p[3] == 1 ? 4 : 0;
}

/* noVNC 1.7 treats a slice as one picture. Validate the entire access unit
 * before publishing even the rectangle header. This checks packet boundaries,
 * not the compressed pixels, which are checked with a separate decoder. */
static inline bool evq_h264_packet(const uint8_t *data, size_t size, bool refresh)
{
    bool sps = false, pps = false;
    unsigned slice = 0;
    size_t pos = 0;

    if (!data || !size || size > EVQ_AVC_MAX_PACKET) {
        return false;
    }
    while (pos < size) {
        unsigned prefix = evq_h264_prefix(data + pos, size - pos);
        if (!prefix || slice) {
            return false;
        }
        pos += prefix;
        if (pos >= size || (data[pos] & 0x80)) {
            return false;
        }
        unsigned type = data[pos] & 31;
        size_t begin = pos++;
        while (pos < size && !evq_h264_prefix(data + pos, size - pos)) {
            pos++;
        }
        if (pos - begin < 2) {
            return false;
        }
        switch (type) {
        case 7:
            if (pos - begin < 4) {
                return false;
            }
            sps = true;
            break;
        case 8:
            pps = true;
            break;
        case 6: /* SEI */
            break;
        case 1:
        case 5:
            slice = type;
            break;
        default:
            return false;
        }
    }
    return slice && (!refresh || (slice == 5 && sps && pps));
}

typedef struct EvqAvc EvqAvc;
typedef struct EvqAvcOutput {
    const uint8_t *bytes;
    size_t count;
    uint32_t flags;
} EvqAvcOutput;

/* The returned packet belongs to the session until the next encode/close.
 * Input is a tightly packed little-endian BGRX snapshot of the whole desktop.
 * Callers discard a failed session, and must not publish partial output. */
bool evq_avc_encode(EvqAvc **session, int width, int height,
                    const uint8_t *bgrx, bool refresh, EvqAvcOutput *packet);
void evq_avc_close(EvqAvc **session);

#endif
