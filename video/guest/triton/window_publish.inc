/* Explicit gpu-sync/gpu-wait paths for an unmodified shared present source.
 * The worker only observes the inner D3D11 fence and signals a private KMT
 * handle. No runtime callbacks, DDI object pointers or atlas writes there. */
#include "window_region.h"
#include "window_flush.h"

struct evq_publish_slot {
   evq_owner owner;
   UINT stream,seq;
   ID3D11Resource *image;
   ID3D11Fence *producer;
   struct evq_flush flush;
   HANDLE timer;
   PTP_WORK work;
   D3DKMT_HANDLE wait_handle,signal_handle;
   PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal;
   PFND3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy;
   volatile LONG result;
   bool dispatched;
};
struct evq_publisher {
   ID3D11DeviceContext4 *ctx;
   struct evq_publish_slot slots[EVQ_PUBLISH_SLOTS];
   unsigned next,seq;
   bool disabled;
};

static void publish_log(struct evq_publish_slot *s,UINT64 start,UINT kind,UINT a,UINT b)
{
   vgpuAv1TraceEnd(start,kind,s->stream,s->seq,s->owner.generation,a,b);
}
static NTSTATUS publish_signal(struct evq_publish_slot *s,UINT64 value)
{
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU a={0};
   a.hDevice=vgpu_kmt.device;
   a.ObjectCount=1;
   a.ObjectHandleArray=&s->signal_handle;
   a.FenceValueArray=&value;
   return s->signal(&a);
}

static bool publish_open(PTRITON_DEVICE d,struct evq_publish_slot *s)
{
   InitOnceExecuteOnce(&vgpu_kmt.once,vgpu_kmt_init,NULL,NULL);
   HMODULE gdi=GetModuleHandleW(L"gdi32.dll");
   if (!gdi || !vgpu_kmt.device || !d->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb ||
       !d->KTCallbacks.pfnCreateSynchronizationObject2Cb ||
       !d->KTCallbacks.pfnDestroySynchronizationObjectCb) return false;
   PFND3DKMT_SHAREOBJECTS share=(void *)GetProcAddress(gdi,"D3DKMTShareObjects");
   PFND3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 open=(void *)GetProcAddress(gdi,"D3DKMTOpenSyncObjectFromNtHandle2");
   s->signal=(void *)GetProcAddress(gdi,"D3DKMTSignalSynchronizationObjectFromCpu");
   s->destroy=(void *)GetProcAddress(gdi,"D3DKMTDestroySynchronizationObject");
   if (!share || !open || !s->signal || !s->destroy) return false;
   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 a={0};
   a.Info.Type=D3DDDI_MONITORED_FENCE;
   a.Info.Flags.Shared=1;
   a.Info.Flags.NtSecuritySharing=1;
   if (FAILED(d->KTCallbacks.pfnCreateSynchronizationObject2Cb(d->hRTDevice.handle,&a)) ||
       !a.hSyncObject) return false;
   s->wait_handle=a.hSyncObject;
   OBJECT_ATTRIBUTES attr={.Length=sizeof(attr)};
   HANDLE nt=NULL;
   if (!NT_SUCCESS(share(1,&a.hSyncObject,&attr,GENERIC_ALL,&nt)) || !nt) return false;
   D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 o={.hNtHandle=nt,.hDevice=vgpu_kmt.device};
   NTSTATUS hr=open(&o);
   CloseHandle(nt);
   if (!NT_SUCCESS(hr) || !o.hSyncObject) return false;
   s->signal_handle=o.hSyncObject;
   return NT_SUCCESS(publish_signal(s,1));
}

static bool publish_complete(struct evq_publish_slot *s)
{
   UINT64 start=vgpuAv1TraceBegin();
   ULONGLONG limit=GetTickCount64()+2000;
   UINT polls=0;
   UINT64 value;
   while ((value=ID3D11Fence_GetCompletedValue(s->producer))<s->owner.generation &&
          GetTickCount64()<limit) {
      LARGE_INTEGER due={.QuadPart=-1500};
      if (s->timer && SetWaitableTimer(s->timer,&due,0,NULL,NULL,FALSE))
         WaitForSingleObject(s->timer,2);
      else Sleep(1);
      ++polls;
   }
   bool ready=evq_copy_complete(value,s->owner.generation);
   publish_log(s,start,126,polls,ready);
   return ready;
}

static VOID CALLBACK publish_notify(PTP_CALLBACK_INSTANCE instance,PVOID data,PTP_WORK work)
{
   (void)instance;(void)work;
   struct evq_publish_slot *s=data;
   bool ready=publish_complete(s);
   UINT64 t=vgpuAv1TraceBegin();
   /* On a lost device never forge a successful completion. A queued wait
    * belongs to that device and must be torn down by the OS. */
   NTSTATUS status=ready ? publish_signal(s,(UINT64)s->owner.generation+1) : (NTSTATUS)0xc0000001u;
   if (ready && !NT_SUCCESS(status)) status=publish_signal(s,(UINT64)s->owner.generation+1);
   publish_log(s,t,127,ready,(UINT)status);
   InterlockedExchange(&s->result,NT_SUCCESS(status) ? 1 : -1);
}

static bool publish_init(PTRITON_DEVICE d,struct evq_publisher *p,struct evq_publish_slot *s,bool async)
{
   if (!p->ctx && FAILED(ID3D11DeviceContext1_QueryInterface(d->pCtx1,&IID_ID3D11DeviceContext4,
                                                              (void **)&p->ctx))) return false;
   if (s->producer) return true;
   /* DXVK delivers Flush1 callbacks through submission completion. Avoid
    * another timeline and repeated counter queries in the synchronous
    * path. A failure to allocate the event keeps the original fence path. */
   if (!async && window_event && evq_flush_open(&s->flush)) {
      if (!s->stream) s->stream=vgpuAv1TraceId();
      return s->stream!=0;
   }
   if (s->flush.event) return false;
   ID3D11Device5 *dev=NULL;
   if (FAILED(ID3D11Device1_QueryInterface(d->pDev1,&IID_ID3D11Device5,(void **)&dev))) return false;
   HRESULT hr=ID3D11Device5_CreateFence(dev,0,D3D11_FENCE_FLAG_NONE,&IID_ID3D11Fence,(void **)&s->producer);
   ID3D11Device5_Release(dev);
   if (FAILED(hr) || !s->producer) return false;
   s->timer=CreateWaitableTimerExW(NULL,NULL,2,TIMER_ALL_ACCESS);
   s->stream=vgpuAv1TraceId();
   if (async) {
      s->work=CreateThreadpoolWork(publish_notify,s,NULL);
      if (!s->work || !publish_open(d,s)) return false;
   }
   return s->stream!=0;
}

/* The DDI thread owns leases and reference counts. Only the result crosses
 * threads. Join before reusing a timeline or dropping its retained image. */
static bool publish_join(struct evq_publish_slot *s)
{
   if (!s->owner.active) return true;
   if (s->owner.submitting) return false;
   if (s->dispatched) WaitForThreadpoolWorkCallbacks(s->work,FALSE);
   s->dispatched=false;
   if (InterlockedCompareExchange(&s->result,0,0)!=1) return false;
   if (!evq_retire(&s->owner,s->owner.generation,true)) return false;
   ID3D11Resource_Release(s->image);s->image=NULL;
   return true;
}

static void publish_destroy(PTRITON_DEVICE d,struct evq_publisher *p)
{
   if (!p) return;
   for (unsigned i=0;i<EVQ_PUBLISH_SLOTS;i++) {
      struct evq_publish_slot *s=&p->slots[i];
      if (s->work) {
         WaitForThreadpoolWorkCallbacks(s->work,FALSE);
         CloseThreadpoolWork(s->work);
      }
      if (s->image) ID3D11Resource_Release(s->image);
      if (s->producer) ID3D11Fence_Release(s->producer);
      evq_flush_close(&s->flush);
      if (s->timer) CloseHandle(s->timer);
      if (s->signal_handle) {
         D3DKMT_DESTROYSYNCHRONIZATIONOBJECT a={.hSyncObject=s->signal_handle};
         if (!NT_SUCCESS(s->destroy(&a))) publish_log(s,vgpuAv1TraceBegin(),130,7,0);
      }
      if (s->wait_handle) {
         D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT a={.hSyncObject=s->wait_handle};
         if (FAILED(d->KTCallbacks.pfnDestroySynchronizationObjectCb(d->hRTDevice.handle,&a)))
            publish_log(s,vgpuAv1TraceBegin(),130,8,0);
      }
   }
   if (p->ctx) ID3D11DeviceContext4_Release(p->ctx);
   free(p);
}

/* Called under presentLock. A NULL return selects the original CPU path.
 * The real GPU producer has already issued all writes to this image. */
void *vgpuPublishBegin(PTRITON_DEVICE d,PTRITON_RESOURCE src,BOOL simple,
                       const RECT *rects,UINT count)
{
   enum window_path mode=window_mode();
   if (mode!=WINDOW_GPU_WAIT && mode!=WINDOW_GPU_SYNC) return NULL;
   UINT64 start=vgpuAv1TraceBegin();
   bool async=mode==WINDOW_GPU_WAIT;
   UINT why=1;
   if (!simple || !src->IsShared || src->IsOpened || src->pPresentCompanion ||
       src->IsPresentable || !src->pResource || !src->hKMAllocation || !d->pCtx1 ||
       !d->pDev1 || !d->presentLockInit || !d->hKMContext || vgpu_tearcheck_enabled()) goto fallback;
   D3D11_TEXTURE2D_DESC desc;
   ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src->pResource,&desc);
   why=2;
   if (desc.MipLevels!=1 || desc.ArraySize!=1 || desc.SampleDesc.Count!=1 || desc.SampleDesc.Quality ||
       desc.Usage!=D3D11_USAGE_DEFAULT || !desc.Width || !desc.Height ||
       desc.Width>65535 || desc.Height>65535 || desc.CPUAccessFlags ||
       (!vgpu_is_bgra8(desc.Format) && !vgpu_is_rgba8(desc.Format))) goto fallback;
   evq_region area={0};
   why=3;
   if (count>256 || (count && !rects)) goto fallback;
   if (!count) area=(evq_region){0,0,desc.Width,desc.Height};
   for (UINT i=0;i<count;i++)
      if (!evq_region_add(&area,rects[i].left,rects[i].top,rects[i].right,rects[i].bottom,
                          desc.Width,desc.Height)) goto fallback;
   why=4;
   struct window_state *state=window_get(d,mode);
   if (!state) goto fallback;
   if (!state->publisher) state->publisher=calloc(1,sizeof(*state->publisher));
   struct evq_publisher *p=state->publisher;
   if (!p || p->disabled) goto fallback;
   UINT conflicts=0;
   uintptr_t key=(uintptr_t)src->pResource;
   unsigned idx=EVQ_PUBLISH_SLOTS;
   unsigned reusable=EVQ_PUBLISH_SLOTS;
   why=5;
   for (unsigned i=0;i<EVQ_PUBLISH_SLOTS;i++) {
      unsigned k=(p->next+i)%EVQ_PUBLISH_SLOTS;
      struct evq_publish_slot *old=&p->slots[k];
      if (evq_region_conflict(&old->owner,key,src->hKMAllocation,area)) {
         ++conflicts;
         if (old->owner.submitting) goto fallback;
         if (!publish_join(old)) { p->disabled=true; goto fallback; }
      }
      if (old->owner.submitting) continue;
      if (reusable==EVQ_PUBLISH_SLOTS) reusable=k;
      if (idx==EVQ_PUBLISH_SLOTS && (!old->owner.active ||
          InterlockedCompareExchange(&old->result,0,0)!=0)) idx=k;
   }
   if (idx==EVQ_PUBLISH_SLOTS) idx=reusable;
   if (idx==EVQ_PUBLISH_SLOTS) goto fallback;
   struct evq_publish_slot *s=&p->slots[idx];
   why=6;
   if (!publish_join(s) || !publish_init(d,p,s,async) ||
       !evq_claim(&s->owner,key,src->hKMAllocation,area)) {
      p->disabled=true;
      goto fallback;
   }
   s->seq=++p->seq;
   p->next=(idx+1)%EVQ_PUBLISH_SLOTS;
   s->image=src->pResource;
   ID3D11Resource_AddRef(s->image);
   InterlockedExchange(&s->result,0);
   HRESULT hr=S_OK;
   if (s->flush.event) {
      if (!evq_flush_arm(&s->flush,s->owner.generation))
         hr=E_FAIL;
      else
         ID3D11DeviceContext4_Flush1(p->ctx,D3D11_CONTEXT_TYPE_ALL,s->flush.event);
   } else {
      hr=ID3D11DeviceContext4_Signal(p->ctx,s->producer,s->owner.generation);
   }
   if (FAILED(hr)) {
      p->disabled=true;
      evq_returned(&s->owner,s->owner.generation);
      publish_log(s,start,130,9,(UINT)hr);
      return NULL;
   }
   publish_log(s,start,124,desc.Width,desc.Height);
   publish_log(s,start,131,area.l|(area.t<<16),area.r|(area.b<<16));
   publish_log(s,start,132,count,conflicts);
   return s;
fallback:
   vgpuAv1TraceEnd(start,130,0,0,0,why,(UINT)simple|((UINT)!!src->IsShared<<1)|
                   ((UINT)!!src->pPresentCompanion<<2)|((UINT)!!src->IsOpened<<3));
   return NULL;
}

/* Called under kmCtxLock, immediately before PresentCb. Never take presentLock
 * here. A rejected wait falls back to waiting for this exact GPU generation. */
HRESULT vgpuPublishWait(PTRITON_DEVICE d,void *opaque)
{
   struct evq_publish_slot *s=opaque;
   UINT64 t=vgpuAv1TraceBegin();
   if (s->work) {
      UINT64 value=ID3D11Fence_GetCompletedValue(s->producer);
      if (value<s->owner.generation) {
         UINT64 requested=(UINT64)s->owner.generation+1;
         D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait={0};
         wait.hContext=d->hKMContext;
         wait.ObjectCount=1;
         wait.ObjectHandleArray=&s->wait_handle;
         wait.MonitoredFenceValueArray=&requested;
         HRESULT hr=d->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb(d->hRTDevice.handle,&wait);
         if (hr==S_OK) {
            publish_log(s,t,125,1,0);
            s->dispatched=true;
            SubmitThreadpoolWork(s->work);
            return S_OK;
         }
         publish_log(s,t,130,10,(UINT)hr);
      }
   }
   bool done;
   if (s->flush.event) {
      BOOL notified=evq_flush_wait(&s->flush,s->owner.generation,2000);
      /* DXVK may retire submissions during device loss. Never turn that
       * notification into a successful presentation. */
      done=notified && ID3D11Device1_GetDeviceRemovedReason(d->pDev1)==S_OK;
      publish_log(s,t,133,notified,done);
      publish_log(s,t,126,0,done);
   } else {
      done=publish_complete(s);
   }
   InterlockedExchange(&s->result,done ? 1 : -1);
   publish_log(s,t,125,s->work ? 2 : 0,done ? 0 : 1);
   return done ? S_OK : DXGI_ERROR_DEVICE_REMOVED;
}

void vgpuPublishReturn(PTRITON_DEVICE d,void *opaque,UINT64 start,HRESULT hr)
{
   struct evq_publish_slot *s=opaque;
   publish_log(s,start,128,s->dispatched,SUCCEEDED(hr));
   EnterCriticalSection(&d->presentLock);
   struct window_state *state=d->WindowState;
   if (!evq_returned(&s->owner,s->owner.generation) || FAILED(hr)) {
      state->publisher->disabled=true;
      publish_log(s,vgpuAv1TraceBegin(),130,11,(UINT)hr);
   }
   LeaveCriticalSection(&d->presentLock);
}
