/* SPDX-License-Identifier: GPL-2.0-or-later
 * Run in a fresh temporary directory via check_pixels.py.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "evq_h264.h"

#ifdef NDEBUG
#error "The pixel test requires assertions"
#endif

static void pattern(uint8_t *fb, unsigned w, unsigned h, unsigned frame)
{
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            uint8_t *px = fb + 4 * (w * y + x);
            unsigned bar = x * 8 / w;
            px[0] = bar & 1 ? 235 : 20;
            px[1] = bar & 2 ? 235 : 20;
            px[2] = bar & 4 ? 235 : 20;
            px[3] = 0;
            if (y > h / 3 && y < 2 * h / 3 && x / 48 == frame) {
                px[0] = px[1] = px[2] = 127;
            }
        }
    }
}

int main(void)
{
    const unsigned sizes[][2] = {{1024, 768}, {1280, 720}, {1024, 768}};
    EvqAvc *session = NULL;
    EvqAvcOutput pkt = {0};
    uint8_t *fb = calloc(1280 * 768, 4);

    assert(fb);
    assert(!evq_avc_encode(&session, 641, 480, fb, false, &pkt));
    assert(!session && !pkt.bytes && !pkt.count);
    for (unsigned n = 0; n < 3; n++) {
        unsigned w = sizes[n][0], h = sizes[n][1];
        char filename[64];
        snprintf(filename, sizeof(filename), "pattern%u.h264", n);
        FILE *f = fopen(filename, "wbx");
        assert(f);
        for (unsigned i = 0; i < 16; i++) {
            bool key = !i || i == 8;

            pattern(fb, w, h, i);
            bool ok = evq_avc_encode(&session, w, h, fb, i == 8, &pkt);
            assert(ok && session && pkt.bytes && pkt.count);
            assert(pkt.flags == (key ? EVQ_AVC_RESET_ALL : 0));
            assert(evq_h264_packet(pkt.bytes, pkt.count, key));
            size_t written = fwrite(pkt.bytes, 1, pkt.count, f);
            assert(written == pkt.count);
            printf("%u,%u,%zu,%u\n", n, i, pkt.count, pkt.flags);
        }
        int rc = fclose(f);
        assert(rc == 0);
    }
    evq_avc_close(&session);
    evq_avc_close(&session);
    assert(!session);
    free(fb);
    return 0;
}
