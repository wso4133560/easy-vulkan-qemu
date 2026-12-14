/* Experimental DXVK windowed present, serialized by the device present lock.
 * Synchronous paths for KMDs without the window handshake. Only the DDI caller
 * uses runtime callbacks. The worker owns the DXVK context during readback.
 * Join BEFORE unlock and present; no callback, mapped pointer, or borrowed
 * texture escapes the DDI. No predicted frame N-1 and no trailing frame.
 */
#include "window_pool.h"

enum window_path { WINDOW_ORIGINAL, WINDOW_WORKER, WINDOW_REUSE, WINDOW_INLINE, WINDOW_RESERVE, WINDOW_ADAPTIVE,
                   WINDOW_DIRECT, WINDOW_SUBMIT, WINDOW_SPARE, WINDOW_PAIR, WINDOW_FENCE, WINDOW_PAIR_FENCE, WINDOW_HINT, WINDOW_BUFFER, WINDOW_ASYNC, WINDOW_DELAY, WINDOW_QUEUE, WINDOW_QUEUE_DELAY, WINDOW_POOL, WINDOW_POOL_QUEUE, WINDOW_POOL_DELAY, WINDOW_GPU_SYNC, WINDOW_GPU_WAIT };

/* Independent of the producer fence choice. The existing one-slot
 * spare contains a fresh image, never a previously presented allocation. */
static BOOL window_refill, window_dual, window_event, window_defer, window_layout;
static BOOL CALLBACK window_choose(PINIT_ONCE once, PVOID param, PVOID *unused)
{
   (void)once;
   (void)unused;
   WCHAR value[16];
   DWORD n = GetEnvironmentVariableW(L"EVQ_WINDOW_BLT", value, ARRAYSIZE(value));
   if (n && n < ARRAYSIZE(value)) {
      enum window_path *mode = param;
      if (!wcscmp(value, L"gpu-sync")) *mode = WINDOW_GPU_SYNC;
      if (!wcscmp(value, L"gpu-wait")) *mode = WINDOW_GPU_WAIT;
      if (!wcscmp(value, L"pool")) *mode = WINDOW_POOL;
      if (!wcscmp(value, L"pool-queue")) *mode = WINDOW_POOL_QUEUE;
      if (!wcscmp(value, L"pool-delay")) *mode = WINDOW_POOL_DELAY;
      if (!wcscmp(value, L"queue")) *mode = WINDOW_QUEUE;
      if (!wcscmp(value, L"queue-delay")) *mode = WINDOW_QUEUE_DELAY;
      if (!wcscmp(value, L"async")) *mode = WINDOW_ASYNC;
      if (!wcscmp(value, L"async-delay")) *mode = WINDOW_DELAY;
      if (!wcscmp(value, L"buffer")) *mode = WINDOW_BUFFER;
      if (!wcscmp(value, L"worker")) *mode = WINDOW_WORKER;
      if (!wcscmp(value, L"reuse")) *mode = WINDOW_REUSE;
      if (!wcscmp(value, L"reserve")) *mode = WINDOW_RESERVE;
      if (!wcscmp(value, L"adaptive")) *mode = WINDOW_ADAPTIVE;
      if (!wcscmp(value, L"direct")) *mode = WINDOW_DIRECT;
      if (!wcscmp(value, L"submit")) *mode = WINDOW_SUBMIT;
      if (!wcscmp(value, L"spare")) *mode = WINDOW_SPARE;
      if (!wcscmp(value, L"hint")) *mode = WINDOW_HINT;
      if (!wcscmp(value, L"pair")) *mode = WINDOW_PAIR;
      if (!wcscmp(value, L"fence")) *mode = WINDOW_FENCE;
      if (!wcscmp(value, L"pair-fence")) *mode = WINDOW_PAIR_FENCE;
      if (!wcscmp(value, L"inline")) *mode = WINDOW_INLINE;
      if (*mode == WINDOW_GPU_SYNC || *mode == WINDOW_GPU_WAIT) {
         n = GetEnvironmentVariableW(L"EVQ_WINDOW_REFILL", value, ARRAYSIZE(value));
         window_refill = n == 1 && value[0] == L'1';
         window_layout = n == 6 && !wcscmp(value, L"layout");
         window_defer = window_layout || (n == 5 && !wcscmp(value, L"defer"));
         window_dual = window_defer || (n == 4 && !wcscmp(value, L"pool"));
      }
      if (*mode == WINDOW_GPU_SYNC) {
         n = GetEnvironmentVariableW(L"EVQ_WINDOW_COMPLETION", value, ARRAYSIZE(value));
         window_event = n == 5 && !wcscmp(value, L"event");
      }
   }
   return TRUE;
}

static enum window_path window_mode(void)
{
   static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
   static enum window_path mode;
   return InitOnceExecuteOnce(&once, window_choose, &mode, NULL) ? mode : WINDOW_ORIGINAL;
}

static bool window_adaptive(enum window_path path)
{
   return path == WINDOW_POOL || path == WINDOW_BUFFER || path == WINDOW_HINT || path == WINDOW_PAIR || path == WINDOW_PAIR_FENCE || path == WINDOW_FENCE ||
          path == WINDOW_SPARE || path == WINDOW_ADAPTIVE || path == WINDOW_DIRECT || path == WINDOW_SUBMIT;
}

BOOL vgpuWindowHintEnabled(void)
{
   return window_mode() == WINDOW_HINT;
}

BOOL vgpuWindowPairEnabled(void)
{
   enum window_path m = window_mode();
   return m == WINDOW_HINT || m == WINDOW_PAIR || m == WINDOW_PAIR_FENCE;
}

BOOL vgpuWindowDualEnabled(void)
{
   window_mode();
   return window_dual;
}

BOOL vgpuWindowDeferEnabled(void)
{
   window_mode();
   return window_defer;
}

BOOL vgpuWindowLayoutEnabled(void)
{
   window_mode();
   return window_layout;
}

BOOL vgpuWindowSpareEnabled(void)
{
   enum window_path mode = window_mode();
   return mode == WINDOW_SPARE || window_refill || window_dual || vgpuWindowPairEnabled();
}

struct window_cache {
   evq_blt_key key;
   ID3D11Texture2D *texture;
};
struct window_job {
   ID3D11DeviceContext1 *ctx;
   ID3D11Resource *texture;
   UINT width, height, id, seq;
   bool rgba, ok, nonblocking, bounded;
   void *dst;
   HANDLE locked;
   UINT64 start;
};
struct window_storage {
#ifdef EVQ_WINDOW_DIAGNOSTICS
   struct evq_gate *gate;
#endif
   struct evq_async_slot *frame;
   D3DKMT_HANDLE handle;
   ULONGLONG cookie;
   UINT last[8];
};
struct window_state {
   struct evq_publisher *publisher;
   evq_pool_table pool;
   struct window_storage storage[EVQ_POOL_SLOTS];
   struct window_cache cache[2];
   unsigned next, sequence;
   PTP_WORK work;
   HANDLE locked;
   ID3D11DeviceContext4 *copy_context;
   ID3D11Fence *completion;
   UINT64 serial;
   bool disabled, async_failed;
   struct window_job job;
};

static void CALLBACK window_read(PTP_CALLBACK_INSTANCE instance, PVOID data, PTP_WORK work)
{
   (void)instance;
   (void)work;
   struct window_job *j = data;
   D3D11_MAPPED_SUBRESOURCE m;
   UINT64 wait = vgpuAv1TraceBegin();
   /* The KMD cannot wait on our inner D3D fence. Map remains the ownership
    * transfer and final wait for this frame, including on a failed hint. */
   HRESULT hr = ID3D11DeviceContext1_Map(j->ctx, j->texture, 0, D3D11_MAP_READ,
                          j->nonblocking ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0, &m);
   if (j->nonblocking && hr == DXGI_ERROR_WAS_STILL_DRAWING) {
      vgpuAv1TraceEnd(wait, 55, 0, j->seq, j->id, j->width, j->height);
      hr = ID3D11DeviceContext1_Map(j->ctx, j->texture, 0, D3D11_MAP_READ, 0, &m);
   }
   vgpuAv1TraceEnd(wait, 42, 0, j->seq, j->id, j->width, j->height);
   vgpuAv1TraceEnd(j->start, 27, 0, j->seq, j->id, 0, 0);
   /* Consume exactly one signal, even if Map failed. The caller does not
    * take any DXVK locks while supplying the destination. */
   bool ready = !j->locked || WaitForSingleObject(j->locked, j->bounded ? 2000 : INFINITE) == WAIT_OBJECT_0;
   if (FAILED(hr)) return;
   UINT64 start = vgpuAv1TraceBegin();
   j->ok = ready && evq_copy_rows(j->dst, m.pData, m.RowPitch, j->width, j->height, j->rgba);
   ID3D11DeviceContext1_Unmap(j->ctx, j->texture, 0);
   vgpuAv1TraceEnd(start, 28, 0, j->seq, j->id, j->rgba, j->width*j->height*4);
}

#include "window_slot.inc"
#include "window_gate.inc"
#include "window_pool.inc"

static void publish_destroy(PTRITON_DEVICE d,struct evq_publisher *p);
void vgpuWindowDestroy(PTRITON_DEVICE dev)
{
   struct window_state *s = dev->WindowState;
   if (!s) return;
   publish_destroy(dev,s->publisher);
   for (unsigned i=0;i<EVQ_POOL_SLOTS;i++) window_drop_entry(dev,s,i);
   if (s->work) CloseThreadpoolWork(s->work);
   if (s->completion) ID3D11Fence_Release(s->completion);
   if (s->copy_context) ID3D11DeviceContext4_Release(s->copy_context);
   if (s->locked) CloseHandle(s->locked);
   for (unsigned i=0; i<ARRAYSIZE(s->cache); i++)
      if (s->cache[i].texture) ID3D11Texture2D_Release(s->cache[i].texture);
   free(s);
   dev->WindowState = NULL;
}

static struct window_state *window_get(PTRITON_DEVICE dev, enum window_path mode)
{
   struct window_state *s = dev->WindowState;
   if (s) return s;
   s = calloc(1, sizeof(*s));
   if (!s) return NULL;
   /* The Blt-only path intentionally skips the primary flip gate, so
    * dev->pCtx4 may never be initialized. Acquire and own both interfaces
    * independently of that gate. Do not modify the flip fence sequence. */
   if ((mode == WINDOW_BUFFER || mode == WINDOW_FENCE || mode == WINDOW_PAIR_FENCE) && dev->pCtx1)
      ID3D11DeviceContext1_QueryInterface(dev->pCtx1, &IID_ID3D11DeviceContext4,
                                         (void **)&s->copy_context);
   if (s->copy_context && mode != WINDOW_BUFFER) {
      ID3D11Device5 *d5 = NULL;
      if (SUCCEEDED(ID3D11Device1_QueryInterface(dev->pDev1, &IID_ID3D11Device5, (void **)&d5))) {
         ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&s->completion);
         ID3D11Device5_Release(d5);
      }
   }
   if (mode != WINDOW_INLINE && mode != WINDOW_BUFFER && !s->completion) {
      s->locked = CreateEventW(NULL, FALSE, FALSE, NULL);
      if (s->locked) s->work = CreateThreadpoolWork(window_read, &s->job, NULL);
   }
   dev->WindowState = s;
   return s;
}

#include "window_publish.inc"

/* Cache only fully unmapped private staging textures. Never pool allocation
 * handles exposed to the KMD. A miss can replace an entry only under the
 * same lock after the previous job was joined. Large surfaces bypass it. */
static ID3D11Texture2D *window_stage(PTRITON_DEVICE dev, struct window_state *s,
                                     D3D11_TEXTURE2D_DESC d, bool reuse, bool *hit)
{
   if (reuse) {
      const bool reserve = window_mode() == WINDOW_RESERVE || window_adaptive(window_mode());
      for (unsigned i = 0; i < ARRAYSIZE(s->cache); i++) {
         struct window_cache *c = &s->cache[i];
         if (c->texture && (reserve ? evq_fits(c->key, d.Width, d.Height, d.Format)
                                   : evq_matches(c->key, d.Width, d.Height, d.Format))) {
            *hit = true;
            return c->texture;
         }
      }
      if (reserve) {
         evq_blt_key key = evq_reserve(d.Width, d.Height, d.Format);
         d.Width = key.width;
         d.Height = key.height;
      }
   }
   d.MipLevels = d.ArraySize = 1;
   d.Usage = D3D11_USAGE_STAGING;
   d.BindFlags = d.MiscFlags = 0;
   d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   ID3D11Texture2D *tex = NULL;
   if (FAILED(ID3D11Device1_CreateTexture2D(dev->pDev1, &d, NULL, &tex))) return NULL;
   if (reuse) {
      struct window_cache *c = &s->cache[s->next++ % ARRAYSIZE(s->cache)];
      if (c->texture) ID3D11Texture2D_Release(c->texture);
      c->texture = tex;
      c->key = (evq_blt_key){d.Width,d.Height,d.Format};
   }
   return tex;
}

static D3DKMT_HANDLE window_current(PTRITON_DEVICE dev, PTRITON_RESOURCE src,
                                     ID3D11Resource *image, D3D11_TEXTURE2D_DESC d,
                                     bool rgba, enum window_path mode, UINT stamp[8])
{
   struct window_state *s = window_get(dev, mode);
   if (!s) return 0;
   if (mode==WINDOW_GPU_SYNC || mode==WINDOW_GPU_WAIT) mode=WINDOW_ADAPTIVE;
   const bool lazy = mode != WINDOW_WORKER;
   const bool reuse = lazy && (UINT64)d.Width * d.Height <= EVQ_BLT_MAX_PIXELS;
   const UINT seq = ++s->sequence;
   const UINT64 journal = vgpuAv1TraceBegin();
   bool hit = false;
   UINT64 start = vgpuAv1TraceBegin();
   if (src->vgpuCoherentW != d.Width || src->vgpuCoherentH != d.Height) {
      vgpuBltSourceRelease(dev, src);
      src->vgpuCoherentW = d.Width;
      src->vgpuCoherentH = d.Height;
   }
   ID3D11Texture2D *tex = reuse ? NULL : src->pVgpuStaging;
   if (!tex) {
      tex = window_stage(dev, s, d, reuse, &hit);
      if (!tex) return 0;
      if (!reuse) src->pVgpuStaging = tex;
   } else hit = true;
   UINT k = src->vgpuCoherentNext;
   bool alloc = !src->hVgpuCoherent[k];
   unsigned pool=EVQ_POOL_NONE;
   if (mode==WINDOW_POOL && stamp && reuse && d.SampleDesc.Count==1 && !d.SampleDesc.Quality &&
       d.MipLevels==1 && d.ArraySize==1 && evq_frame_shape(d.Width,d.Height)) {
      evq_blt_key key={d.Width,d.Height,d.Format};
      pool=window_direct_lease(dev,s,src,key,rgba,k,seq,stamp,&alloc);
      if (pool==EVQ_POOL_NONE) {
         vgpuAv1TraceEnd(journal,94,0,seq,src->evqPoolOwner,k,31);
         alloc=!src->hVgpuCoherent[k];
      }
   }
   struct window_storage *storage=pool<EVQ_POOL_SLOTS ? &s->storage[pool] : NULL;
#ifdef EVQ_WINDOW_DIAGNOSTICS
   if (storage && storage->gate) gate_drain(dev,storage);
#endif
   if (!lazy && alloc) {
      for (unsigned i = 0; i < VGPU_BLT_SOURCE_RING; i++) {
         src->hVgpuCoherent[i] = vgpu_blt_coherent_alloc(dev, d.Width, d.Height);
         if (!src->hVgpuCoherent[i]) {
            vgpuBltSourceRelease(dev, src);
            return 0;
         }
      }
   }
   if (!hit || (!lazy && alloc))
      vgpuAv1TraceEnd(start, 29, hit, seq, src->Av1Id, d.Width, d.Height);
   struct window_slot *slot = mode == WINDOW_BUFFER ? window_slot_begin(dev, s, src, k) : NULL;
   if (mode == WINDOW_BUFFER && !slot)
      vgpuAv1TraceEnd(vgpuAv1TraceBegin(), 89, 0, seq, src->Av1Id, k, 0);
   const bool dispatch = s->work && evq_blt_worker(window_adaptive(mode), alloc);
   struct window_job *j = slot ? &slot->job : &s->job;
   *j = (struct window_job){.ctx=dev->pCtx1, .texture=(ID3D11Resource *)tex,
           .width=d.Width, .height=d.Height, .id=src->Av1Id, .seq=seq, .rgba=rgba,
           .locked=slot ? slot->locked : dispatch ? s->locked : NULL, .bounded=slot != NULL,
           .start=vgpuAv1TraceBegin()};
   /* Only the written rectangle is read. Padding and the rest of an
    * oversized texture must never be copied out to the KMD. */
   D3D11_BOX box = {0,0,0,d.Width,d.Height,1};
   ID3D11DeviceContext1_CopySubresourceRegion(dev->pCtx1,j->texture,0,0,0,0,image,0,&box);
   /* Signal flushes this device's DXVK command stream. Only the GPU writes
    * this private timeline. Overlap the transfer with the runtime callbacks
    * on this same DDI thread, without a threadpool round trip. */
   if (slot) window_slot_submit(slot, s);
   UINT64 ticket = 0;
   if (mode == WINDOW_FENCE || mode == WINDOW_PAIR_FENCE) {
      UINT64 signal = vgpuAv1TraceBegin();
      if (s->completion && !s->disabled && s->serial < UINT64_MAX - 1) {
         UINT64 value = ++s->serial;
         if (SUCCEEDED(ID3D11DeviceContext4_Signal(s->copy_context, s->completion, value)))
            ticket = value;
         else
            s->disabled = true;
      }
      vgpuAv1TraceEnd(signal, 53, ticket != 0, seq, src->Av1Id, d.Width, d.Height);
   }
   /* Submit the transfer before runtime allocation/lock. No context calls
    * are made by this thread again until the map worker has returned. */
   if (mode == WINDOW_SUBMIT) ID3D11DeviceContext1_Flush(dev->pCtx1);
   vgpuAv1TraceEnd(j->start, 37, mode == WINDOW_SUBMIT, seq, src->Av1Id, d.Width, d.Height);
   if (slot) SubmitThreadpoolWork(slot->work);
   else if (dispatch) SubmitThreadpoolWork(s->work);
   /* The runtime can allocate and lock while the worker waits on the GPU. */
   if (lazy && alloc) {
      start = vgpuAv1TraceBegin();
      if (storage)
         storage->handle=vgpu_blt_alloc_internal(dev,d.Width,d.Height,&storage->cookie);
      else src->hVgpuCoherent[k] = vgpu_blt_coherent_alloc(dev,d.Width,d.Height);
      vgpuAv1TraceEnd(start, 29, 2, seq, src->Av1Id, d.Width, d.Height);
   }
   D3DKMT_HANDLE h = storage ? storage->handle : src->hVgpuCoherent[k];
   D3DDDICB_LOCK l = {0};
   l.hAllocation = h;
   l.Flags.WriteOnly = 1;
   start = vgpuAv1TraceBegin();
   bool held = h && SUCCEEDED(dev->KTCallbacks.pfnLockCb(dev->hRTDevice.handle,&l));
   vgpuAv1TraceEnd(start, 41, held, seq, src->Av1Id, d.Width, d.Height);
   if (storage && held) vgpuWindowObserve(dev,storage->last,109);
   j->dst = held ? l.pData : NULL;
   if (ticket) {
      UINT64 query = vgpuAv1TraceBegin();
      UINT64 value = ID3D11Fence_GetCompletedValue(s->completion);
      j->nonblocking = evq_copy_complete(value, ticket);
      vgpuAv1TraceEnd(query, 54, value == UINT64_MAX ? 2u : (UINT)j->nonblocking,
                      seq, src->Av1Id, d.Width, d.Height);
   }
   bool valid = true;
   if (slot) valid = window_slot_wait(slot);
   else if (dispatch) {
      SetEvent(s->locked);
      WaitForThreadpoolWorkCallbacks(s->work,FALSE);
   } else window_read(NULL,j,NULL);
   bool ok = valid && j->ok && held;
#ifdef EVQ_WINDOW_DIAGNOSTICS
   if (storage && ok) gate_prepare(dev,storage,stamp,d.Width,d.Height,l.pData,image,rgba);
#endif
   if (held) {
      D3DDDICB_UNLOCK u = {0};
      u.NumAllocations = 1;
      u.phAllocations = &h;
      if (FAILED(dev->KTCallbacks.pfnUnlockCb(dev->hRTDevice.handle,&u))) ok=false;
   }
   if (slot) {
      ok = evq_window_finish(&slot->stream, slot->request, slot->receipt, ok);
      window_slot_trace(slot, vgpuAv1TraceBegin(), 88, ok);
   }
   if (storage) {
      stamp[5]=(UINT)storage->cookie;stamp[6]=(UINT)(storage->cookie>>32);
      vgpuAv1TraceEnd(journal,115,stamp[0],seq,stamp[2],k,ok);
      if (!ok) {
         window_end_lease(s,stamp,false);
         stamp[0]=0;
      }
   }
   memset(j,0,sizeof(*j));
   if (!ok) return 0;
   vgpuAv1TraceEnd(journal, 38, src->pPresentCompanion && image == src->pResource,
                   seq, src->Av1Id, d.Width, d.Height);
   src->vgpuCoherentNext = (k+1) % VGPU_BLT_SOURCE_RING;
   return h;
}

/* Called under presentLock, only for a windowed Blt in Present/Present1.
 * Keep the export alive for the runtime. On any failure, the caller must
 * populate the companion before entering the standard path. */
BOOL vgpuWindowPrivateEnabled(void)
{
   const enum window_path mode = window_mode();
   return mode == WINDOW_DIRECT || mode == WINDOW_SUBMIT;
}

D3DKMT_HANDLE vgpuWindowPrivate(PTRITON_DEVICE dev, PTRITON_RESOURCE src)
{
   if (!src->pPresentCompanion || !src->pResource || src->IsPresentable ||
       src->IsOpened || src->IsShared || src->pVgpuStagingPrev ||
       !dev->pCtx1 || !dev->pDev1 || !dev->presentLockInit ||
       !dev->KTCallbacks.pfnAllocateCb || !dev->KTCallbacks.pfnDeallocateCb ||
       !dev->KTCallbacks.pfnLockCb || !dev->KTCallbacks.pfnUnlockCb ||
       vgpu_tearcheck_enabled()) return 0;
   D3D11_TEXTURE2D_DESC d, c;
   ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src->pResource, &d);
   ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src->pPresentCompanion, &c);
   if (!evq_private_source((evq_blt_key){d.Width,d.Height,d.Format},
                          (evq_blt_key){c.Width,c.Height,c.Format},
                          d.SampleDesc.Count,d.SampleDesc.Quality,d.MipLevels,d.ArraySize) ||
       c.SampleDesc.Count != 1 || c.SampleDesc.Quality || c.MipLevels != 1 ||
       c.ArraySize != 1 || (!vgpu_is_bgra8(d.Format) && !vgpu_is_rgba8(d.Format)))
      return 0;
   D3DKMT_HANDLE h = window_current(dev,src,src->pResource,d,vgpu_is_rgba8(d.Format),window_mode(),NULL);
   if (!h) {
      vgpuBltSourceRelease(dev,src);
      vgpuAv1TraceEnd(vgpuAv1TraceBegin(), 43, 0, 0, src->Av1Id, d.Width, d.Height);
   }
   return h;
}
