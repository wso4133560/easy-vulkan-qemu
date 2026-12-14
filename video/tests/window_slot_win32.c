/* Run the real slot worker on Windows. Fake only the GPU and mapped bytes. */
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include "../guest/triton/window_blt.h"
#define VGPU_BLT_SOURCE_RING 3
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failure at %d: %s\n", __LINE__, #expr); abort(); } } while (0)
typedef struct { UINT64 value; } ID3D11Fence;
typedef int ID3D11Device5;
typedef struct { struct window_slot *vgpuSlots[3]; } resource, *PTRITON_RESOURCE;
typedef struct { void *pDev1; } device, *PTRITON_DEVICE;
struct window_state { void *copy_context; };
struct window_job {
    UINT seq;
    bool nonblocking, ok;
    HANDLE locked, gpuReady;
    uint32_t frame;
    uint32_t *destination;
    bool mapFails, delayedWrite;
};
static UINT ids, fences;
static bool noFence, noSignal;
static UINT vgpuAv1TraceId(void) { return ++ids; }
static UINT64 vgpuAv1TraceBegin(void) { return 0; }
static void vgpuAv1TraceEnd(UINT64 start, UINT kind, UINT id, UINT seq, UINT generation, UINT index, UINT status)
{
    (void)start; (void)kind; (void)id; (void)seq; (void)generation; (void)index; (void)status;
}
static int IID_ID3D11Device5, IID_ID3D11Fence;
static HRESULT ID3D11Device1_QueryInterface(void *d, void *iid, void **out)
{
    (void)iid; *out=d; return S_OK;
}
#define D3D11_FENCE_FLAG_NONE 0
static HRESULT ID3D11Device5_CreateFence(ID3D11Device5 *d, int start, int flags, void *iid, void **out)
{
    (void)d; (void)start; (void)flags; (void)iid;
    if (noFence) return E_FAIL;
    *out = calloc(1,sizeof(ID3D11Fence));
    CHECK(*out); ++fences;
    return S_OK;
}
static void ID3D11Device5_Release(ID3D11Device5 *d) { (void)d; }
static void ID3D11Fence_Release(ID3D11Fence *f) { free(f); --fences; }
static HRESULT ID3D11DeviceContext4_Signal(void *c, ID3D11Fence *f, UINT64 n)
{
    (void)c;
    if (noSignal) return E_FAIL;
    f->value=n;
    return S_OK;
}
static UINT64 ID3D11Fence_GetCompletedValue(ID3D11Fence *f) { return f->value; }
static void CALLBACK window_read(PTP_CALLBACK_INSTANCE i, PVOID data, PTP_WORK w)
{
    (void)i; (void)w;
    struct window_job *j=data;
    CHECK(WaitForSingleObject(j->gpuReady,3000)==WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(j->locked,3000)==WAIT_OBJECT_0);
    if (j->mapFails) return;
    if (j->delayedWrite) Sleep(400);
    uint32_t row[4]={j->frame,j->frame+1,j->frame+2,j->frame+3};
    j->ok=evq_copy_rows(j->destination,row,sizeof(row),4,1,false);
}
#include "../guest/triton/window_slot.inc"

int main(void)
{
    int factory=1;
    device d={&factory};
    struct window_state ctx={&factory};
    resource r={0};
    HANDLE start[3];
    uint32_t pixels[3][4]={{0}};
    for (unsigned k=0;k<3;k++) {
        start[k]=CreateEventW(NULL,FALSE,FALSE,NULL);
        CHECK(start[k]);
    }
    for (unsigned frame=1;frame<=120;frame++) {
        noSignal=frame==22;
        noFence=frame==61;
        for (unsigned k=0;k<3;k++) {
            struct window_slot *s=window_slot_begin(&d,&ctx,&r,k);
            CHECK(s && !window_slot_begin(&d,&ctx,&r,k));
            CHECK(s->request.generation==(frame-1)%60+1);
            s->job=(struct window_job){.seq=frame,.locked=s->locked,.gpuReady=start[k],
                 .destination=pixels[k],.frame=frame*100+k*10,.mapFails=frame==8&&k==2};
            window_slot_submit(s,&ctx);
            CHECK(s->issued==(frame<=60&&!noSignal));
            if (frame==12&&k==0) s->gpu->value=UINT64_MAX;
            SubmitThreadpoolWork(s->work);
        }
        CHECK(WaitForSingleObject(r.vgpuSlots[0]->done,0)==WAIT_TIMEOUT);
        for (unsigned n=0;n<3;n++) {
            unsigned k=(n+frame)%3;
            struct window_slot *s=r.vgpuSlots[k];
            CHECK(SetEvent(start[k]));
            bool ok=window_slot_wait(s);
            bool valid=!s->job.mapFails && !(frame==12&&k==0);
            CHECK(ok==valid);
            CHECK(evq_window_finish(&s->stream,s->request,s->receipt,ok)==valid);
            if (valid) for (unsigned i=0;i<4;i++) CHECK(pixels[k][i]==frame*100+k*10+i);
            if (frame==8&&k==2) CHECK(pixels[k][0]==720);
        }
        if (!(frame%60)) {
            window_slots_destroy(&r);
            CHECK(!fences);
        }
    }
    /* Make the producer complete AFTER the caller's 250 ms timeout.
     * The caller must drain it, reject its late receipt, then start a new
     * generation with both events cleared even on the same allocation. */
    for (unsigned i=0;i<2;i++) {
        struct window_slot *s=window_slot_begin(&d,&ctx,&r,0);
        CHECK(s && s->request.generation==i+1);
        CHECK(!s->receipt.generation && !s->stream.published);
        CHECK(WaitForSingleObject(s->done,0)==WAIT_TIMEOUT);
        CHECK(WaitForSingleObject(s->locked,0)==WAIT_TIMEOUT);
        s->job=(struct window_job){.seq=121+i,.locked=s->locked,.gpuReady=start[0],
            .destination=pixels[0],.frame=13000+i,.delayedWrite=i==0};
        window_slot_submit(s,&ctx);
        CHECK(SetEvent(start[0]));
        SubmitThreadpoolWork(s->work);
        bool ok=window_slot_wait(s);
        CHECK(ok==(i!=0) && pixels[0][0]==13000+i);
        CHECK(evq_window_match(s->request,s->receipt));
        CHECK(evq_window_finish(&s->stream,s->request,s->receipt,ok)==ok);
        CHECK(!s->stream.pending && s->stream.published==(i?2u:0u));
    }
    window_slots_destroy(&r);
    CHECK(!fences);
    for (int i=0;i<3;i++) CloseHandle(start[i]);
    puts("362 jobs passed: timeout and retry, delayed GPU, independent ring, missing fence, signal failure, Map error, device lost, resize");
    return 0;
}
