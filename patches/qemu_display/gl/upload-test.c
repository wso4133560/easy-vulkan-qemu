/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/uio.h>
#include "evq_upload.h"

int main(void)
{
    enum { W = 37, H = 25, B = 4 * W * H };
    uint8_t src[B], canonical[B], images[2][B], have[B];
    struct iovec v[] = {{src, 17}, {src+17, 557}, {src+574, B-574}};
    EvqUpload u = { .w=W, .h=H, .pixels=have };
    int target = 0;
    memset(canonical, 0x7d, B);
    memset(images, 0, sizeof(images));
    memset(src, 0x7d, B);
    assert(!evq_gather(&u, v, 2, 0, 0, 0, W, H));
    assert(!evq_gather(&u, v, 3, UINT64_MAX, 0, 0, 1, 1));
    assert(!evq_gather(&u, v, 3, 0, UINT32_MAX, 0, 5, 5));
    assert(!evq_gather(&u, v, 3, 0, 1, 1, 0, 5));
    assert(!evq_gather(&u, v, 3, 0, 1, 1, W, 1));
    assert(evq_gather(&u, v, 3, 0, 0, 0, W, H));
    memset(src, 0xfe, B);
    assert(!memcmp(have, canonical, B));
    for (int i = 0; i < 2000; ++i) {
        if ((i % 19) != 1) {
            for (int j = 0; j <= i % 3; ++j) {
                int w = 1 + rand() % 15, h = 1 + rand() % 9;
                int x = rand() % (W-w+1), y = rand() % (H-h+1);
                size_t offset = (y*W+x)*4;
                memset(src, rand() & 255, B);
                for (int k = 0; k < h; ++k) {
                    memcpy(canonical+offset+k*W*4, src+offset+k*W*4, w*4);
                }
                assert(evq_gather(&u, v, 3, offset, x, y, w, h));
                memset(src, 0xcd, B);
            }
        }
        EvqArea a = u.need[target];
        if (a.x2) {
            for (int k=a.y; k<(int)a.y2; ++k) {
                int p=(k*W+a.x)*4;
                memcpy(images[target]+p, have+p, (a.x2-a.x)*4);
            }
            u.need[target]=(EvqArea){0};
        }
        assert(!memcmp(images[target],canonical,B));
        if (i%5) {
            target ^= 1;
        }
    }
    puts("PASS staged IOV, invalid input, 2000 updates, skipped handoff, no-op flush");
}
