/* Eight-bit monotonic frame sequence plus input parity and a check digit.
 * Use deliberately separated RGB levels so 8-bit render target rounding
 * cannot transform a valid pixel into another sequence. */
#pragma once
#include <stdlib.h>
enum { frame_count = 240, max_inputs = 12 };

static inline void marker_rgb(int id, int state, int *red, int *green, int *blue) {
    *red = 32 + 12 * (id >> 4);
    *green = 32 + 12 * (id & 15);
    *blue = 32 + 8 * (id % 7) + 128 * (state & 1);
}

static inline int marker_decode(int red, int green, int blue, int *state) {
    int hi = (red - 32 + 6) / 12, lo = (green - 32 + 6) / 12;
    if (hi < 0 || hi > 15 || lo < 0 || lo > 15)
        return 0;
    int id = 16 * hi + lo;
    int r, g, b;
    *state = blue >= 128;
    marker_rgb(id, *state, &r, &g, &b);
    return id <= frame_count && abs(red - r) <= 2 && abs(green - g) <= 2 && abs(blue - b) <= 2 ? id
                                                                                               : 0;
}
/* Sampling cadence, recorded only between identified application frames.
 * Bucket upper edges are in tenths of milliseconds. */
struct sample_cadence {
    unsigned hist[20001];
    unsigned samples;
    double previous, longest;
};

static inline void sample_tick(struct sample_cadence *c, double now) {
    if (c->previous) {
        double elapsed = now - c->previous;
        int bucket = (int)(elapsed * 10) + 1;
        if (bucket < 0)
            bucket = 0;
        if (bucket > 20000)
            bucket = 20000;
        c->hist[bucket]++;
        c->samples++;
        if (elapsed > c->longest)
            c->longest = elapsed;
    }
    c->previous = now;
}

static inline double sample_p95(const struct sample_cadence *c) {
    unsigned cumulative = 0;
    for (unsigned i = 0; i <= 20000; i++) {
        cumulative += c->hist[i];
        if (cumulative * 100 >= c->samples * 95)
            return i / 10.0;
    }
    return 0;
}
