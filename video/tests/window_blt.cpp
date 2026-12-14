#include <cstdint>
#include <cstring>
#include <cstdlib>
#include "../guest/triton/window_blt.h"
#include "../guest/triton/plane_storage.h"

int main() {
    if (!evq_video_extent(960,540,1280,720,1024,736) ||
        !evq_video_extent(853,480,1280,720,1024,736) ||
        evq_video_extent(960,545,1280,720,1024,736) ||
        evq_video_extent(1024,576,1280,720,1024,576) ||
        evq_video_extent(1280,720,1280,720,1024,736) ||
        evq_video_extent(960,540,0,0,1024,736)) return 20;
    // Cover every legal two-slot state, both replacement directions and
    // pending exact matches. Matches originate in the full D3D descriptor.
    for (unsigned q=0; q<4; ++q) for (unsigned r=0; r<4; ++r)
    for (unsigned m=0; m<4; ++m) for (unsigned n=0; n<2; ++n) {
        auto p = evq_pair_choose(m,q,r,n);
        if (p.slot>1) return 13;
        unsigned bit = 1u << p.slot;
        if ((q&r) || (m&q) || q==3) {
            if (p.op!=EVQ_PAIR_SKIP) return 14;
        } else if (m&r) {
            if (p.op!=EVQ_PAIR_TAKE || !(m&r&bit)) return 15;
        } else {
            if (p.op!=EVQ_PAIR_PREPARE || (q&bit)) return 16;
            if ((q|r)!=3 && (r&bit)) return 17;
            if ((q==0 && (r==3 || !r)) && p.slot!=n) return 18;
        }
    }
    if (!evq_copy_complete(12,12) || !evq_copy_complete(80,20) ||
        evq_copy_complete(UINT64_MAX,2) || evq_copy_complete(1,2) ||
        evq_copy_complete(100,0)) return 19;
    if (!evq_spare_size(2048,1024) || evq_spare_size(2048,1025) ||
        evq_spare_size(128,720) || evq_spare_size(0xffffffffu,0xfffffffeu) ||
        evq_spare_replace(true,false,0,20) || evq_spare_replace(false,true,20,10) ||
        evq_spare_replace(false,true,20,20) || !evq_spare_replace(false,true,10,20) ||
        !evq_spare_replace(false,false,30,20)) return 12;
    // The private back buffer can replace its single-layer companion
    // only when their formats, extents and subresource shapes agree.
    evq_blt_key k1 = {960,540,87};
    if (!evq_private_source(k1,k1,1,0,1,1) ||
        evq_private_source(k1,k1,4,0,1,1) || evq_private_source(k1,k1,1,1,1,1) ||
        evq_private_source(k1,k1,1,0,2,1) || evq_private_source(k1,k1,1,0,1,2) ||
        evq_private_source(k1,{960,540,28},1,0,1,1) ||
        evq_private_source(k1,{992,540,87},1,0,1,1) ||
        evq_private_source(k1,{960,538,87},1,0,1,1) ||
        evq_private_source({0,0,87},{0,0,87},1,0,1,1)) return 11;
    // Warm destinations require no allocation to overlap with a worker.
    if (evq_blt_worker(true,false) || !evq_blt_worker(true,true) ||
        !evq_blt_worker(false,false)) return 9;
    // Bound packed NV12 residency. A single layer is never a packing candidate.
    if (!evq_pack_planes(1280,720,14) || evq_pack_planes(1920,1080,14) ||
        evq_pack_planes(1280,720,1) || evq_pack_planes(1281,720,14) ||
        evq_pack_planes(1280,0,14) || evq_pack_planes(1280,720,2048) ||
        evq_pack_planes(0xfffffffeu,0xfffffffeu,2048)) return 10;
    uint32_t src[] = {0x44332211,0xff654321,0xdeadbeef,0x13572468,0x446688aa,0};
    uint32_t dst[5] = {0,0,0,0,0xcafebabe};
    if (evq_copy_rows(dst,src,7,2,2,false)) return 1;
    if (evq_copy_rows(nullptr,src,12,2,2,false)) return 2;
    if (!evq_copy_rows(dst,src,12,2,2,false) || dst[2]!=src[3] || dst[3]!=src[4]) return 3;
    if (!evq_copy_rows(dst,src,12,2,2,true) || dst[0]!=0x44112233 || dst[2]!=0x13682457) return 4;
    if (!evq_copy_rows(dst,src,8,2,2,false) || memcmp(dst,src,16) || dst[4]!=0xcafebabe) return 5;
    evq_blt_key warm = evq_reserve(988,692,87);
    if (!evq_fits(warm,960,540,87) || !evq_fits(warm,992,704,87) ||
        evq_fits(warm,960,540,28) || evq_fits(warm,1025,704,87)) return 7;
    if (evq_reserve(1920,1080,87).height != 1088 ||
        evq_reserve(2048,1023,87).height != 1024 ||
        evq_reserve(2097,1000,87).width != 2097) return 8;
    evq_blt_key k = {960,540,87};
    if (!evq_matches(k,960,540,87) || evq_matches(k,961,540,87) ||
        evq_matches(k,960,520,87) || evq_matches(k,960,540,28)) return 6;
}
