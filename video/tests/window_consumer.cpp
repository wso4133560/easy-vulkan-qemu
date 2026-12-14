// Compile the miniport's actual ticket code with a fake clock and CPU surface.
// A simulated producer may only run outside the allocation lock.
#include <cstdlib>
#include <cstdint>
#include <mutex>
#include <functional>
#include <initializer_list>
using LONG64=int64_t; using LONG=int32_t; using ULONGLONG=uint64_t;
using UCHAR=unsigned char; using UINT=unsigned; using INT=int; using BOOLEAN=bool;
using PVOID=void*; struct RECT {LONG left,top,right,bottom;}; struct LARGE_INTEGER { LONG64 QuadPart; };
#define C_ASSERT(x) static_assert(x)
#define PAGED_CODE() ((void)0)
#define TRUE true
#define FALSE false
#define KernelMode 0
#include "../guest/triton/window_wire.h"
static void check(bool b){ if(!b) std::abort(); }
static LONG64 InterlockedCompareExchange64(volatile LONG64 *p,LONG64 a,LONG64 b){
    auto t=*p; if(t==b)*p=a; return t;
}
static void InterlockedExchange64(volatile LONG64 *p,LONG64 x){*p=x;}
static void InterlockedExchange(volatile LONG *p,LONG x){*p=x;}
[[maybe_unused]] static LONG InterlockedIncrement(volatile LONG *p){auto n=*p+1;*p=n;return n;}
static LONG64 InterlockedIncrement64(volatile LONG64 *p){auto n=*p+1;*p=n;return n;}
static ULONGLONG now;
static ULONGLONG KeQueryInterruptTime(){return now;}
static evq_frame_wire *producer;
static void KeDelayExecutionThread(int,bool,LARGE_INTEGER *delay){
    now-=delay->QuadPart;
    if(producer){producer->written=producer->issued;producer=nullptr;}
}
static bool IsLinear32BppVirtioFormat(int f){return f==1;}
using KEVENT=bool;
enum { SynchronizationEvent, Executive, IO_NO_INCREMENT, STATUS_SUCCESS=0 };
static void KeInitializeEvent(KEVENT* e,int,bool set){*e=set;}
static void KeSetEvent(KEVENT* e,int,bool){*e=true;}
static void KeClearEvent(KEVENT* e){*e=false;}
static std::function<void()> duringWait;
static int KeWaitForSingleObject(KEVENT* e,int,int,bool,LARGE_INTEGER* sleep){
    if (duringWait) {auto run=duringWait;duringWait={};run();}
    if (*e){*e=false;return STATUS_SUCCESS;}
    now-=sleep->QuadPart;return 1;
}
struct VioGpuAllocation {
    LONG m_WindowWatch=0,m_WindowCopied=0;
    KEVENT m_FrameReady;
    BOOLEAN FrameNotify(const evq_frame_request &);
    bool m_IsBlob=false,m_IsShared=false,m_IsPrimary=false,mapped=true,fail=false;
    struct {UINT width=4,height=4,format=1;} m_3dOptions;
    struct {uint32_t pixels[16]={}; evq_frame_wire wire={};} storage;
    ULONGLONG m_Size=sizeof(storage);
    LONG m_FrameStream=0;UINT m_FrameIndex=0,m_FrameActive=0,m_FrameLast=0;
    LONG64 m_FrameOrder=0,m_LastWindowCopy=0;
    std::mutex mu;
    auto LockGuard(){return std::lock_guard<std::mutex>(mu);}
    bool IsFrameSource()const{return m_FrameStream!=0;}
    bool IsCoherent()const{return true;}
    PVOID CpuMapLocked(){return mapped?&storage:nullptr;}
    evq_frame_wire *FrameMap();
#ifdef EVQ_REAL_BLT
    BOOLEAN CanCpuBltTo(VioGpuAllocation*);
#else
    bool CanCpuBltTo(VioGpuAllocation *dst){return dst!=this;}
#endif
    BOOLEAN FramePair(VioGpuAllocation*,const evq_frame_request&);
    BOOLEAN FrameBind(const evq_frame_binding &);
    UINT FrameClaim();
    void FrameMark(UINT);
    void FrameEnd(UINT,BOOLEAN,UINT,BOOLEAN);
    BOOLEAN FrameCopy(VioGpuAllocation*,const RECT*,UINT,INT,INT,UINT,UINT);
#ifdef EVQ_REAL_BLT
    BOOLEAN CpuBltTo(VioGpuAllocation*,const RECT*,UINT,INT,INT,UINT=0);
#else
    bool CpuBltTo(VioGpuAllocation *dst,const RECT*,UINT,INT,INT,UINT n=0){
        if(fail)return false;
        check(!n || (storage.wire.written==n && storage.wire.consumed<n));
        dst->storage.pixels[0]=storage.pixels[0];return true;
    }
#endif
};
#include "../guest/window_present/window_consumer.inc"
#ifdef EVQ_REAL_BLT
#include "window_copy_cases.inc"
#else
int main(){
    check(!evq_frame_shape(0,3)&&!evq_frame_shape(65535,65535));
    check(!evq_frame_next(EVQ_FRAME_MAX,EVQ_FRAME_MAX+1));
    VioGpuAllocation slots[3],dst;
    for(UINT i=0;i<3;++i){
        auto &a=slots[i];auto &w=a.storage.wire;w.stream=i+1;w.index=i;
        evq_frame_binding b={123,EVQ_FRAME_V1,i+1,i,4,4,0};
        a.m_Size--;check(!a.FrameBind(b));a.m_Size++;
        w.index=3;check(!a.FrameBind(b));w.index=i;
        check(a.FrameBind(b)&&!a.FrameBind(b));w.issued=1;
        evq_frame_request rq={1,2,EVQ_FRAME_V1,i+1,i,1,4,4,0,0};
        check(a.FramePair(&dst,rq) && !a.FramePair(&a,rq));
        dst.m_IsShared=true;check(!a.FramePair(&dst,rq));dst.m_IsShared=false;
        rq.stream+=3;check(!a.FramePair(&dst,rq));
        check(a.FrameClaim()==1 && !a.FrameClaim());a.storage.pixels[0]=100+i;
    }
    for(UINT i : {2u,0u,1u}){
        auto &a=slots[i];auto &w=a.storage.wire;
        producer=&w;
        check(a.FrameCopy(&dst,nullptr,1,0,0,1,i+1));
        check(w.consumed==1 && w.waited==1 && w.route==i+1 && dst.storage.pixels[0]==100+i);
        check(!a.FrameCopy(&dst,nullptr,1,0,0,1,i+1));
        w.issued=3;check(!a.FrameClaim());w.issued=2;check(a.FrameClaim()==2);
        if(i==0)w.written=3; // wrong generation
        if(i==1){w.written=2;a.fail=true;}
        // Slot 2 times out with an old "written" event.
        check(!a.FrameCopy(&dst,nullptr,1,0,0,2,i+1));
        check(w.consumed==1 && w.rejected==2 && dst.storage.pixels[0]==100+i);
        w.written=2;check(!a.FrameCopy(&dst,nullptr,1,0,0,2,i+1));
    }
    check(now>=1200000);
    VioGpuAllocation src;
    auto &w=src.storage.wire;w.stream=17;w.index=1;
    evq_frame_binding b={123,EVQ_FRAME_V1,17,1,4,4,0};
    check(src.FrameBind(b));w.issued=1;
    evq_frame_request r={123,0,EVQ_FRAME_V1,17,1,1,4,4,0,0};
    check(src.FrameClaim()==1 && !src.FrameNotify(r));
    w.written=1;r.index=2;check(!src.FrameNotify(r));r.index=1;
    check(src.FrameNotify(r) && src.m_FrameReady);
    check(src.FrameCopy(&dst,nullptr,1,0,0,1,4) && src.FrameNotify(r));
    w.issued=2;
    check(src.FrameClaim()==2 && !src.m_FrameReady && !src.FrameNotify(r));
    src.storage.pixels[0]=1234;
    duringWait=[&]{
        // The allocation lock must be free so the notifier can re-enter.
        check(src.mu.try_lock());src.mu.unlock();
        w.written=2;r.ticket=2;check(src.FrameNotify(r));
    };
    check(src.FrameCopy(&dst,nullptr,1,0,0,2,4) && w.consumed==2 && w.waited==1);
    check(dst.storage.pixels[0]==1234 && !duringWait);
    w.issued=3;src.storage.pixels[0]=2222;
    check(src.FrameClaim()==3);
    // Fake a spurious wake. The old release store cannot grant permission.
    src.m_FrameReady=true;
    check(!src.FrameCopy(&dst,nullptr,1,0,0,3,4) && w.consumed==2 && w.rejected==3);
    check(dst.storage.pixels[0]==1234);
    for(unsigned scenario=0;scenario<3;scenario++){
        VioGpuAllocation fail;
        auto &sig=fail.storage.wire;
        sig.stream=b.stream;sig.index=b.index;
        check(fail.FrameBind(b));sig.issued=1;
        check(fail.FrameClaim()==1);
        if(scenario==0)fail.FrameEnd(1,false,3,false);
        if(scenario==1)fail.mapped=false;
        if(scenario==2)sig.index=2;
        sig.written=1;
        check(!fail.FrameCopy(&dst,nullptr,1,0,0,1,4));
        check(!sig.consumed && !fail.m_FrameActive && dst.storage.pixels[0]==1234);
    }
}
#endif
