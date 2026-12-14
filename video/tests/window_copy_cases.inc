// Extra integration fixture for a checksum-verified, prepared miniport.
// The producer can complete only after the simulated caller has returned.
// Both the ticket code and the pixel-copy implementation come from the driver.
#include <cstring>
#include <algorithm>
#include <cstdio>
using SIZE_T=std::size_t;
#define RtlCopyMemory std::memcpy
#define min(a,b) std::min<LONG>(a,b)
#define max(a,b) std::max<LONG>(a,b)
#include "window_cpu_blt.inc"
#undef max
#undef min
#undef RtlCopyMemory

static constexpr RECT full={0,0,4,4};
static void bind_slot(VioGpuAllocation &a,UINT index) {
    auto &w=a.storage.wire;
    w.stream=index+1;w.index=index;
    evq_frame_binding b={123,EVQ_FRAME_V1,index+1,index,4,4,0};
    check(a.FrameBind(b));w.issued=1;check(a.FrameClaim()==1);
}
static void fill_pixels(VioGpuAllocation &a,UINT frame) {
    for(UINT i=0;i<16;++i)a.storage.pixels[i]=(frame<<8)|i;
}
static void expect_pixels(const VioGpuAllocation &a,UINT frame) {
    for(UINT i=0;i<16;++i)check(a.storage.pixels[i]==((frame<<8)|i));
}

int main() {
    // Three source buffers target the same surface. A later claim that
    // finishes first must never be overwritten by an older packet.
    constexpr UINT order[6][3]={{0,1,2},{0,2,1},{1,0,2},{1,2,0},{2,0,1},{2,1,0}};
    unsigned accepted=0,stale=0;
    for(UINT batch=0;batch<600;++batch) {
        VioGpuAllocation src[3],dst;
        fill_pixels(dst,0);
        for(UINT i=0;i<3;++i)bind_slot(src[i],i);
        UINT last=0;
        for(UINT i:order[batch%6]) {
            auto &a=src[i];
            UINT frame=batch*3+i+1;
            check(!a.storage.wire.written && !a.storage.wire.consumed);
            duringWait=[&]{
                expect_pixels(dst,last);
                fill_pixels(a,frame);
                a.storage.wire.written=1;
                evq_frame_request msg={123,0,EVQ_FRAME_V1,i+1,i,1,4,4,0,0};
                check(a.FrameNotify(msg));
            };
            bool done=a.FrameCopy(&dst,&full,1,0,0,1,4);
            check(!duringWait && done==(frame>last));
            check(a.storage.wire.waited==1 && a.storage.wire.consumed==done);
            if(done){last=frame;++accepted;}else{check(a.storage.wire.rejected==1);++stale;}
            expect_pixels(dst,last);
            check(!a.FrameCopy(&dst,&full,1,0,0,1,4));
            expect_pixels(dst,last);
        }
        check(last==batch*3+3);
    }
    // Route 1/2/3 use the system Blt rectangles, not the private full frame.
    for(UINT route=1;route<=3;++route) {
        VioGpuAllocation a,dst;
        bind_slot(a,0);fill_pixels(a,1);fill_pixels(dst,0);
        producer=&a.storage.wire;
        RECT crop={1,1,3,3};
        check(a.FrameCopy(&dst,&crop,1,0,0,1,route));
        for(UINT i=0;i<16;++i){
            bool inside=i%4>=1 && i%4<3 && i/4>=1 && i/4<3;
            check(dst.storage.pixels[i]==((inside?256u:0u)|i));
        }
        auto &w=a.storage.wire;
        w.issued=2;check(a.FrameClaim()==2);
        w.written=3;
        auto before=dst.storage;
        check(!a.FrameCopy(&dst,&full,1,0,0,2,route));
        check(w.rejected==2 && w.consumed==1 && !std::memcmp(&before,&dst.storage,sizeof(before)));
    }
    check(accepted==1100 && stale==700);
    std::printf("CPU Blt: 1800 delayed packets, %u accepted, %u stale rejected, 3 crop checks passed\n",accepted,stale);
}
