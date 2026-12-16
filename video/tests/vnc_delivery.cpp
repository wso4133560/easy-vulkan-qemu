#include "evq_vnc.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
    EvqVncPace p{};
    CHECK(!evq_vnc_wake(&p, true, true));
    p.enabled = true;
    CHECK(!evq_vnc_wake(&p, false, true)); // backpressure
    CHECK(!evq_vnc_wake(&p, true, false));
    CHECK(evq_vnc_wake(&p, true, true));   // request after damage
    p.pending = true;
    CHECK(evq_vnc_wake(&p, true, false));  // damage after request
    CHECK(!evq_vnc_wake(&p, false, false));
    CHECK(evq_vnc_interval(&p, 100, true, true, 180, 30, 50, 3000) <= 16);
    CHECK(!p.pending);
    CHECK(evq_vnc_interval(&p, 167, false, true, 12, 30, 50, 3000) <= 16);
    CHECK(evq_vnc_interval(&p, 170, false, false, 12, 30, 50, 3000) >= 30);
    CHECK(evq_vnc_interval(&p, 501, false, true, 30, 30, 50, 3000) == 80);
    CHECK(evq_vnc_interval(&p, 502, false, true, 2999, 30, 50, 3000) == 3000);
    CHECK(evq_vnc_interval(&p, 503, false, true, 2, 30, 50, 3000) >= 30);
    constexpr unsigned stride = 6, bits = sizeof(unsigned long) * 8;
    unsigned long band[8 * stride]{};
    for (int i=0; i<8; ++i) band[i*stride] = (i % 2) ? 0x3ffeUL : 0x7ffcUL;
    evq_vnc_bands(band, stride, 20, 8);
    for (int i=0; i<8; ++i) CHECK(band[i*stride] == 0x7ffeUL);
    unsigned long sparse[8] = {1};
    evq_vnc_bands(sparse, 1, 3, 8);
    for (int i=1; i<8; ++i) CHECK(!sparse[i]);
    std::mt19937 rng(23);
    for (unsigned round=0; round<500; ++round) {
        unsigned w = 1 + rng() % ((stride-1)*bits);
        unsigned h = 1 + rng() % 57;
        std::vector<unsigned long> a((h+1)*stride, ~0UL);
        for (unsigned y=0; y<h; ++y) {
            for (unsigned x=0; x<w; ++x)
                if (rng()%100 < (round%101)) a[y*stride+x/bits] &= ~(1UL<<(x%bits));
        }
        auto b=a;
        evq_vnc_bands(b.data(), stride, w, h);
        unsigned before=0, after=0;
        for (unsigned y=0; y<=h; ++y) {
            for (unsigned x=0; x<stride*bits; ++x) {
                unsigned i=y*stride+x/bits;
                bool old=a[i] & (1UL<<(x%bits)), now=b[i] & (1UL<<(x%bits));
                if (x>=w || y>=h) CHECK(old==now);
                else { CHECK(!old || now); before+=old; after+=now; }
            }
        }
        CHECK(after*2 <= before*3);
    }
}

