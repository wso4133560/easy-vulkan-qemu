/* WDDM 2.x private, CPU-visible sources. This path requires the paired
 * miniport handshake. Lock2 mappings live until Unlock2, never LockCb.
 * No runtime callback, caller-owned pointer or KMT handle enters the worker. */
#include "window_wire.h"
_Static_assert(sizeof(evq_frame_wire)==64 && sizeof(evq_frame_binding)==32, "frame ABI");
struct evq_async_slot {
   UINT stream, index, seq, generation, width, height;
   D3DKMT_HANDLE allocation, target;
   ULONGLONG cookie, target_cookie;
   void *mapped;
   evq_frame_wire *wire;
   ID3D11Texture2D *stage;
   ID3D11DeviceContext1 *context;
   ID3D11Fence *fence;
   PTP_WORK work;
   HANDLE timer;
   bool rgba, delay, retired;
};

static LONG64 frame_read(volatile LONG64 *p)
{
   return InterlockedCompareExchange64(p,0,0);
}

static void frame_event(struct evq_async_slot *s, UINT64 t, UINT kind, UINT status)
{
   vgpuAv1TraceEnd(t,kind,s->stream,s->seq,s->generation,s->index,status);
}

static void frame_pause(struct evq_async_slot *s)
{
   LARGE_INTEGER due = {.QuadPart=-2000};
   if (s->timer && SetWaitableTimer(s->timer,&due,0,NULL,NULL,FALSE))
      WaitForSingleObject(s->timer,2);
   else Sleep(1);
}

static void CALLBACK frame_write(PTP_CALLBACK_INSTANCE instance, PVOID data, PTP_WORK work)
{
   (void)instance;
   (void)work;
   struct evq_async_slot *s = data;
   UINT64 t = vgpuAv1TraceBegin();
   ULONGLONG deadline = GetTickCount64()+100;
   UINT64 value;
   while ((value=ID3D11Fence_GetCompletedValue(s->fence)) < s->generation &&
          GetTickCount64()<deadline && !frame_read(&s->wire->rejected))
      frame_pause(s);
   bool ok = evq_copy_complete(value,s->generation);
   frame_event(s,t,95,ok);
   if (s->delay && s->generation <= 2) Sleep(9);
   D3D11_MAPPED_SUBRESOURCE m = {0};
   if (ok && !frame_read(&s->wire->rejected) &&
       SUCCEEDED(ID3D11DeviceContext1_Map(s->context,(ID3D11Resource *)s->stage,0,D3D11_MAP_READ,0,&m))) {
      ok = evq_copy_rows(s->mapped,m.pData,m.RowPitch,s->width,s->height,s->rgba);
      ID3D11DeviceContext1_Unmap(s->context,(ID3D11Resource *)s->stage,0);
   } else ok=false;
   // Timestamp immediately before the release store. Thus a Present return
   // earlier than this record proves the producer had not signalled yet.
   frame_event(s,t,91,ok);
   if (ok) InterlockedExchange64(&s->wire->written,s->generation);
   else InterlockedExchange64(&s->wire->rejected,s->generation);
}

static bool frame_retire(struct evq_async_slot *s)
{
   if (!s->generation || s->retired) return true;
   UINT64 t = vgpuAv1TraceBegin();
   WaitForThreadpoolWorkCallbacks(s->work,FALSE);
   ULONGLONG deadline = GetTickCount64()+(frame_read(&s->wire->route)==10 ? 6 : 180);
   while (!frame_read(&s->wire->rejected) && frame_read(&s->wire->consumed)!=s->generation &&
          GetTickCount64()<deadline) frame_pause(s);
   UINT route = (UINT)frame_read(&s->wire->route);
   bool ok = evq_frame_valid(s->stream,s->index,frame_read(&s->wire->stream),frame_read(&s->wire->index)) &&
      evq_frame_state(s->generation,frame_read(&s->wire->issued),frame_read(&s->wire->written),
                      frame_read(&s->wire->rejected)) == 1 &&
      frame_read(&s->wire->consumed)==s->generation && route>=1 && route<=(s->target ? 4u : 3u);
   s->retired=true;
   if (!ok) frame_event(s,t,96,route);
   frame_event(s,t,93,ok ? route + 4*(UINT)!!frame_read(&s->wire->waited) : 0);
   return ok;
}

static void frame_free(PTRITON_DEVICE dev, struct evq_async_slot *s)
{
   if (!s) return;
   if (s->work) {
      WaitForThreadpoolWorkCallbacks(s->work,FALSE);
      CloseThreadpoolWork(s->work);
   }
   if (s->timer) CloseHandle(s->timer);
   if (s->stage) ID3D11Texture2D_Release(s->stage);
   if (s->fence) ID3D11Fence_Release(s->fence);
   if (s->context) ID3D11DeviceContext1_Release(s->context);
   // Never reuse timed-out storage. The OS retains the allocations pinned
   // by a submitted packet, even when the resource owner closes its handle.
   if (s->mapped && dev) {
      D3DDDICB_UNLOCK2 u = {.hAllocation=s->allocation};
      if (FAILED(dev->KTCallbacks.pfnUnlock2Cb(dev->hRTDevice.handle,&u)))
         frame_event(s,vgpuAv1TraceBegin(),94,13);
   }
   if (s->target && dev) {
      D3DDDICB_DEALLOCATE da={0};
      da.NumAllocations=1;
      da.HandleList=&s->target;
      if (FAILED(dev->KTCallbacks.pfnDeallocateCb(dev->hRTDevice.handle,&da)))
         frame_event(s,vgpuAv1TraceBegin(),94,15);
   }
   if (s->allocation && dev) {
      D3DDDICB_DEALLOCATE da = {0};
      da.NumAllocations=1;
      da.HandleList=&s->allocation;
      if (FAILED(dev->KTCallbacks.pfnDeallocateCb(dev->hRTDevice.handle,&da)))
         frame_event(s,vgpuAv1TraceBegin(),94,14);
   }
   free(s);
}

static void frame_release(PTRITON_DEVICE dev, PTRITON_RESOURCE r)
{
   for (UINT k=0;k<VGPU_BLT_SOURCE_RING;k++) {
      struct evq_async_slot *s = r->evqAsync[k];
      if (s) {
         frame_retire(s);
         frame_free(dev,s);
         r->evqAsync[k]=NULL;
      }
   }
   r->evqAsyncNext=0;
}

static struct evq_async_slot *frame_create(PTRITON_DEVICE dev, D3D11_TEXTURE2D_DESC d,
                                            UINT k, UINT *reason)
{
   *reason=1;
   if (!dev->KTCallbacks.pfnLock2Cb || !dev->KTCallbacks.pfnUnlock2Cb) return NULL;
   struct evq_async_slot *s = calloc(1,sizeof(*s));
   if (!s) return NULL;
   s->stream=vgpuAv1TraceId();
   s->index=k;
   s->width=d.Width;
   s->height=d.Height;
   s->context=dev->pCtx1;
   ID3D11DeviceContext1_AddRef(s->context);
   s->work=CreateThreadpoolWork(frame_write,s,NULL);
   s->timer=CreateWaitableTimerExW(NULL,NULL,2,TIMER_ALL_ACCESS);
   if (!s->work || !s->stream) goto fail;
   *reason=2;
   ID3D11Multithread *mt = NULL;
   if (FAILED(ID3D11DeviceContext1_QueryInterface(dev->pCtx1,&IID_ID3D11Multithread,(void **)&mt)) || !mt)
      goto fail;
   ID3D11Multithread_SetMultithreadProtected(mt,TRUE);
   BOOL protectedCtx=ID3D11Multithread_GetMultithreadProtected(mt);
   ID3D11Multithread_Release(mt);
   if (!protectedCtx) goto fail;
   *reason=3;
   ID3D11Device5 *d5=NULL;
   if (FAILED(ID3D11Device1_QueryInterface(dev->pDev1,&IID_ID3D11Device5,(void **)&d5)) || !d5) goto fail;
   HRESULT hr=ID3D11Device5_CreateFence(d5,0,D3D11_FENCE_FLAG_NONE,&IID_ID3D11Fence,(void **)&s->fence);
   ID3D11Device5_Release(d5);
   if (FAILED(hr) || !s->fence) goto fail;
   *reason=4;
   d.MipLevels=d.ArraySize=1;
   d.Usage=D3D11_USAGE_STAGING;
   d.BindFlags=d.MiscFlags=0;
   d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
   if (FAILED(ID3D11Device1_CreateTexture2D(dev->pDev1,&d,NULL,&s->stage))) goto fail;
   *reason=5;
   ULONGLONG cookie=0;
   s->allocation=vgpu_blt_alloc_internal(dev,d.Width,d.Height,&cookie);
   if (!s->allocation || !cookie) goto fail;
   *reason=6;
   D3DDDICB_LOCK2 l={.hAllocation=s->allocation};
   if (FAILED(dev->KTCallbacks.pfnLock2Cb(dev->hRTDevice.handle,&l)) || !l.pData) goto fail;
   s->mapped=l.pData;
   s->wire=(evq_frame_wire *)((BYTE *)l.pData+EVQ_FRAME_BYTES(d.Width,d.Height));
   memset(s->wire,0,sizeof(*s->wire));
   InterlockedExchange64(&s->wire->stream,s->stream);
   InterlockedExchange64(&s->wire->index,k);
   *reason=7;
   VIOGPU_ESCAPE esc={0};
   evq_frame_binding b={cookie,EVQ_FRAME_V1,s->stream,k,d.Width,d.Height,0};
   esc.Type=EVQ_FRAME_BIND;
   esc.DataLength=sizeof(b);
   memcpy(&esc.Id,&b,sizeof(b));
   if (FAILED(tritonKmEscape(&dev->Km,&esc))) goto fail;
   *reason=8;
   memcpy(&b,&esc.Id,sizeof(b));
   if (b.accepted!=EVQ_FRAME_V1) goto fail;
   s->cookie=cookie;
   if (window_mode()==WINDOW_QUEUE || window_mode()==WINDOW_QUEUE_DELAY ||
       window_mode()==WINDOW_POOL_QUEUE || window_mode()==WINDOW_POOL_DELAY) {
      *reason=16;
      s->target=vgpu_blt_alloc_internal(dev,d.Width,d.Height,&s->target_cookie);
      if (!s->target || !s->target_cookie) goto fail;
   }
   return s;
fail:
   frame_free(dev,s);
   return NULL;
}

static D3DKMT_HANDLE frame_present(PTRITON_DEVICE dev, PTRITON_RESOURCE r, ID3D11Resource *image,
                                   D3D11_TEXTURE2D_DESC d, bool rgba, UINT stamp[8])
{
   UINT reason=0;
   UINT64 t=vgpuAv1TraceBegin();
   struct window_state *state=window_get(dev,WINDOW_ADAPTIVE);
   if (!state || r->evqAsyncBlocked || state->async_failed || !stamp || !evq_frame_shape(d.Width,d.Height) ||
       d.SampleDesc.Count!=1 || d.SampleDesc.Quality || d.ArraySize!=1 || d.MipLevels!=1) return 0;
   const bool pooled=window_mode()==WINDOW_POOL_QUEUE || window_mode()==WINDOW_POOL_DELAY;
   unsigned id=EVQ_POOL_NONE;
   UINT owner=0,how=0;
   struct evq_async_slot *s=NULL;
   if (!pooled && r->evqAsync[0] && (r->evqAsync[0]->width!=d.Width || r->evqAsync[0]->height!=d.Height))
      frame_release(dev,r);
   UINT k=r->evqAsyncNext;
   if (pooled) {
      evq_blt_key key={d.Width,d.Height,d.Format};
      id=evq_pool_find(&state->pool,key,rgba,k);
      if (id==EVQ_POOL_NONE) id=window_place(dev,state,key);
      reason=32;
      if (id==EVQ_POOL_NONE) goto fail;
      s=state->storage[id].frame;
      owner=window_owner(r);
      if (s) {
         how=state->pool.entries[id].owner==owner ? 1 : 2;
         if (!s->retired || !s->target || frame_read(&s->wire->consumed)!=s->generation ||
             frame_read(&s->wire->rejected) || frame_read(&s->wire->written)!=s->generation) goto fail;
      } else {
         s=frame_create(dev,d,k,&reason);
         if (!s) goto fail;
         state->storage[id].frame=s;
      }
      reason=33;
      if (!evq_pool_start(&state->pool,id,key,rgba,k,s->stream,s->generation,owner)) {
         if (!how) window_drop_entry(dev,state,id);
         goto fail;
      }
      window_stamp(stamp,s->stream,0,s->generation+1,k,id,s->target_cookie,owner);
   } else {
      s=r->evqAsync[k];
      if (!s) s=r->evqAsync[k]=frame_create(dev,d,k,&reason);
      if (!s) goto fail;
      reason=9;
      if (!frame_retire(s) || s->generation>=EVQ_FRAME_MAX) {
         frame_free(dev,s);r->evqAsync[k]=NULL;
         goto fail;
      }
   }
   reason=10;
   ID3D11DeviceContext4 *c4=NULL;
   if (FAILED(ID3D11DeviceContext1_QueryInterface(dev->pCtx1,&IID_ID3D11DeviceContext4,(void **)&c4)) || !c4)
      goto fail;
   const UINT n=s->generation+1;
   D3D11_BOX box={0,0,0,d.Width,d.Height,1};
   ID3D11DeviceContext1_CopySubresourceRegion(dev->pCtx1,(ID3D11Resource *)s->stage,0,0,0,0,image,0,&box);
   HRESULT hr=ID3D11DeviceContext4_Signal(c4,s->fence,n);
   ID3D11DeviceContext4_Release(c4);
   if (FAILED(hr)) {reason=11;goto fail;}
   s->seq=++state->sequence;
   s->rgba=rgba;
   s->generation=n;
   s->retired=false;
   s->delay=window_mode()==WINDOW_POOL_DELAY || window_mode()==WINDOW_DELAY || window_mode()==WINDOW_QUEUE_DELAY;
   stamp[0]=s->stream;stamp[1]=s->seq;stamp[2]=n;stamp[3]=k;
   ULONGLONG observed=s->target ? s->target_cookie : s->cookie;
   stamp[5]=(UINT)observed; stamp[6]=(UINT)(observed>>32);
   if (pooled) vgpuAv1TraceEnd(t,100,s->stream,s->seq,n,owner,how);
   InterlockedExchange64(&s->wire->route,10);
   InterlockedExchange64(&s->wire->issued,n);
   frame_event(s,t,90,n==1 ? 2 : 1);
   vgpuAv1TraceEnd(t,97,s->stream,s->seq,n,d.Width,d.Height);
   SubmitThreadpoolWork(s->work);
   if (s->target) {
      // With no proof that the system presents this allocation through our
      // Blt DDI, send the private copy to the miniport explicitly. LockCb
      // serializes reuse of the final target with its prior Windows reader.
      D3DDDICB_LOCK lock={0};
      lock.hAllocation=s->target;
      lock.Flags.WriteOnly=1;
      reason=17;
      if (FAILED(dev->KTCallbacks.pfnLockCb(dev->hRTDevice.handle,&lock))) {
         goto fail;
      }
      if (pooled) vgpuWindowObserve(dev,state->storage[id].last,109);
      evq_frame_request request={s->cookie,s->target_cookie,EVQ_FRAME_V1,s->stream,k,n,d.Width,d.Height,0,0};
      VIOGPU_ESCAPE esc={0};
      esc.Type=EVQ_FRAME_QUEUE;
      esc.DataLength=sizeof(request);
      memcpy(&esc.Id,&request,sizeof(request));
      UINT64 q=vgpuAv1TraceBegin();
      HRESULT submitted=tritonKmEscape(&dev->Km,&esc);
      memcpy(&request,&esc.Id,sizeof(request));
      bool accepted=SUCCEEDED(submitted) && request.accepted==EVQ_FRAME_V1;
      frame_event(s,q,98,accepted);
      if (accepted) {
         // Only the DDI caller may use runtime callbacks. A worker can
         // complete while we queue the private request. Publish before wake.
         WaitForThreadpoolWorkCallbacks(s->work,FALSE);
         UINT64 wake=vgpuAv1TraceBegin();
         request.dst=0;
         request.accepted=0;
         esc.Type=EVQ_FRAME_READY;
         memcpy(&esc.Id,&request,sizeof(request));
         HRESULT hrWake=tritonKmEscape(&dev->Km,&esc);
         memcpy(&request,&esc.Id,sizeof(request));
         frame_event(s,wake,99,SUCCEEDED(hrWake) && request.accepted==EVQ_FRAME_V1);
      }
      bool done=accepted && frame_retire(s);
      D3DDDICB_UNLOCK unlock={0};
      unlock.NumAllocations=1;
      unlock.phAllocations=&s->target;
      HRESULT released=dev->KTCallbacks.pfnUnlockCb(dev->hRTDevice.handle,&unlock);
      if (!done || FAILED(released)) {
         reason=!accepted ? 18 : !done ? 19 : 20;
         goto fail;
      }
      r->evqAsyncNext=(k+1)%VGPU_BLT_SOURCE_RING;
      return s->target;
   }
   // A runtime may elide a present entirely (e.g. hidden windows).
   // A slot has to prove that its first packet reached the actual KMD copy.
   if (n==1) {
      WaitForThreadpoolWorkCallbacks(s->work,FALSE);
      if (frame_read(&s->wire->written)!=n) {reason=12; stamp[0]=0; goto fail;}
   }
   r->evqAsyncNext=(k+1)%VGPU_BLT_SOURCE_RING;
   return s->allocation;
fail:
   if (stamp[4]) window_end_lease(state,stamp,false);
   stamp[0]=0;
   vgpuAv1TraceEnd(t,94,0,0,r->Av1Id,k,reason);
   r->evqAsyncBlocked=TRUE;
   if (reason<4) state->async_failed=true;
   return 0;
}
