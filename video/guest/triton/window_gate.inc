#ifdef EVQ_WINDOW_DIAGNOSTICS
/* Diagnostic only. Keep PresentCb on the runtime thread. A monitored fence is
 * signalled by the private KMT device, never via a runtime worker callback.
 * The marker is a negative control, not an image conversion. */
struct evq_gate {
   PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal;
   PFND3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy;
   D3DKMT_HANDLE fence, wait_fence;
   PTP_WORK work;
   BYTE *scratch, *mapped, *marker;
   ID3D11DeviceContext1 *ctx;
   ID3D11Resource *image;
   ID3D11Texture2D *verify;
   UINT width,height,mode;
   D3D11_BOX box;
   SIZE_T bytes;
   UINT stream, seq, gen, delay;
   UINT64 value;
   NTSTATUS result;
   bool pending, prepared;
};

static BOOL CALLBACK gate_choose(PINIT_ONCE once, PVOID param, PVOID *unused)
{
   (void)once; (void)unused;
   WCHAR text[20];
   DWORD n=GetEnvironmentVariableW(L"EVQ_WINDOW_GATE",text,ARRAYSIZE(text));
   if (n && n<ARRAYSIZE(text)) {
      unsigned *mode=param;
      if (!wcscmp(text,L"observe")) *mode=1;
      if (!wcscmp(text,L"marker")) *mode=2;
      if (!wcscmp(text,L"late-test")) *mode=3;
      if (!wcscmp(text,L"image-marker")) *mode=4;
      if (!wcscmp(text,L"image-late")) *mode=5;
      if (!wcscmp(text,L"image-free")) *mode=6;
   }
   return TRUE;
}
static unsigned gate_mode(void)
{
   static INIT_ONCE once=INIT_ONCE_STATIC_INIT;
   static unsigned mode=0;
   InitOnceExecuteOnce(&once,gate_choose,&mode,NULL);
   return mode;
}

static NTSTATUS gate_signal(struct evq_gate *g)
{
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU a={0};
   a.hDevice=vgpu_kmt.device;
   a.ObjectCount=1;
   a.ObjectHandleArray=&g->fence;
   a.FenceValueArray=&g->value;
   return g->signal(&a);
}
static void gate_copy(struct evq_gate *g)
{
   if (g->prepared) {
      UINT64 start=vgpuAv1TraceBegin();
      memcpy(g->mapped,g->scratch,g->bytes);
      MemoryBarrier();
      g->prepared=false;
      vgpuAv1TraceEnd(start,118,g->stream,g->seq,g->gen,g->delay,1);
   }
}
/* Test the actual DXVK source/companion, not the CPU Blt allocation.
 * This destructive colour probe is restricted to an explicitly instrumented
 * test build and a single producer with no outstanding draws on the image.
 * Keep the source alive and validate every row through a fresh GPU readback.
 * The worker only calls the inner DXVK context, never DDI callbacks. */
static bool gate_pixels(struct evq_gate *g,bool restore)
{
   UINT64 start=vgpuAv1TraceBegin();
   const BYTE *data=restore ? g->scratch : g->marker;
   D3D11_BOX *b=&g->box;
   const BYTE *region=data+((SIZE_T)b->top*g->width+b->left)*4;
   ID3D11DeviceContext1_UpdateSubresource(g->ctx,g->image,0,b,region,g->width*4,0);
   ID3D11DeviceContext1_CopyResource(g->ctx,(ID3D11Resource *)g->verify,g->image);
   D3D11_MAPPED_SUBRESOURCE m={0};
   bool ok=SUCCEEDED(ID3D11DeviceContext1_Map(g->ctx,(ID3D11Resource *)g->verify,0,D3D11_MAP_READ,0,&m));
   if (ok) {
      ok=m.pData && m.RowPitch>=g->width*4;
      for (UINT y=b->top;ok && y<b->bottom;y++)
         ok=!memcmp(data+((SIZE_T)y*g->width+b->left)*4,
                    (BYTE *)m.pData+(SIZE_T)y*m.RowPitch+b->left*4,(b->right-b->left)*4);
      ID3D11DeviceContext1_Unmap(g->ctx,(ID3D11Resource *)g->verify,0);
   }
   vgpuAv1TraceEnd(start,restore ? 123 : 122,g->stream,g->seq,g->gen,g->mode,ok);
   return ok;
}

static bool gate_image(PTRITON_DEVICE dev,struct evq_gate *g,ID3D11Resource *image,UINT w,UINT h)
{
   /* A DirectComposition surface can share an atlas with visible content.
    * Only touch the subrectangle returned to the test producer by BeginDraw.
    * No region, no injection. Never infer the region from a window size. */
   WCHAR text[80];
   DWORD n=GetEnvironmentVariableW(L"EVQ_WINDOW_TEST_BOX",text,ARRAYSIZE(text));
   unsigned left,top,right,bottom;
   if (!n || n>=ARRAYSIZE(text) || swscanf(text,L"%u,%u,%u,%u",&left,&top,&right,&bottom)!=4 ||
       left>=right || top>=bottom || right>w || bottom>h || w>65535 || h>65535) return false;
   g->box=(D3D11_BOX){left,top,0,right,bottom,1};
   D3D11_TEXTURE2D_DESC d;
   ID3D11Texture2D_GetDesc((ID3D11Texture2D *)image,&d);
   if (d.Usage!=D3D11_USAGE_DEFAULT || d.MipLevels!=1 || d.ArraySize!=1 ||
       d.Width!=w || d.Height!=h || d.SampleDesc.Count!=1 ||
       (!vgpu_is_bgra8(d.Format) && !vgpu_is_rgba8(d.Format))) return false;
   if (!g->ctx) {
      ID3D11Multithread *mt=NULL;
      if (FAILED(ID3D11DeviceContext1_QueryInterface(dev->pCtx1,&IID_ID3D11Multithread,(void **)&mt)) || !mt)
         return false;
      ID3D11Multithread_SetMultithreadProtected(mt,TRUE);
      BOOL active=ID3D11Multithread_GetMultithreadProtected(mt);
      ID3D11Multithread_Release(mt);
      if (!active) return false;
      g->ctx=dev->pCtx1;
      ID3D11DeviceContext1_AddRef(g->ctx);
      g->width=w;g->height=h;
      g->marker=malloc(g->bytes);
      if (!g->marker) return false;
      for (SIZE_T i=0;i<g->bytes/4;i++) ((UINT *)g->marker)[i]=0xffff00ffu;
      d.Usage=D3D11_USAGE_STAGING;
      d.MiscFlags=d.BindFlags=0;
      d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
      if (FAILED(ID3D11Device1_CreateTexture2D(dev->pDev1,&d,NULL,&g->verify))) return false;
   }
   if (g->image || g->width!=w || g->height!=h) return false;
   vgpuAv1TraceEnd(vgpuAv1TraceBegin(),121,g->stream,g->seq,g->gen,
                   left|(top<<16),right|(bottom<<16));
   g->image=image;
   ID3D11Resource_AddRef(image);
   return true;
}

static VOID CALLBACK gate_worker(PTP_CALLBACK_INSTANCE instance,PVOID opaque,PTP_WORK work)
{
   (void)instance; (void)work;
   struct evq_gate *g=opaque;
   if (g->delay) Sleep(g->delay);
   if (g->image) {
      if (!gate_pixels(g,true))
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),119,g->stream,g->seq,g->gen,9,0);
      if (g->mode==6) return;
   } else gate_copy(g);
   UINT64 start=vgpuAv1TraceBegin();
   g->result=gate_signal(g);
   vgpuAv1TraceEnd(start,117,g->stream,g->seq,g->gen,g->delay,(UINT)g->result);
}

static void gate_drain(PTRITON_DEVICE dev,struct window_storage *b)
{
   struct evq_gate *g=b->gate;
   if (!g) return;
   if (g->pending) {
      WaitForThreadpoolWorkCallbacks(g->work,FALSE);
      g->pending=false;
   }
   if (g->image) {
      ID3D11Resource_Release(g->image);
      g->image=NULL;
   }
   if (g->mapped) {
      gate_copy(g);
      D3DDDICB_UNLOCK2 u={.hAllocation=b->handle};
      if (FAILED(dev->KTCallbacks.pfnUnlock2Cb(dev->hRTDevice.handle,&u)))
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),119,g->stream,g->seq,g->gen,7,0);
      g->mapped=NULL;
   }
}
static void gate_drop(PTRITON_DEVICE dev,struct window_storage *b)
{
   struct evq_gate *g=b->gate;
   if (!g) return;
   gate_drain(dev,b);
   if (g->work) CloseThreadpoolWork(g->work);
   if (g->fence) {
      D3DKMT_DESTROYSYNCHRONIZATIONOBJECT d={.hSyncObject=g->fence};
      if (!NT_SUCCESS(g->destroy(&d)))
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),119,g->stream,g->seq,g->gen,10,0);
   }
   if (g->wait_fence) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT d={.hSyncObject=g->wait_fence};
      if (FAILED(dev->KTCallbacks.pfnDestroySynchronizationObjectCb(dev->hRTDevice.handle,&d)))
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),119,g->stream,g->seq,g->gen,11,0);
   }
   if (g->verify) ID3D11Texture2D_Release(g->verify);
   if (g->ctx) ID3D11DeviceContext1_Release(g->ctx);
   free(g->marker);
   free(g->scratch);
   free(g);
   b->gate=NULL;
}

static void gate_prepare(PTRITON_DEVICE dev,struct window_storage *b,UINT stamp[8],
                         UINT w,UINT h,void *data,ID3D11Resource *image,bool rgba)
{
   UINT64 start=vgpuAv1TraceBegin();
   unsigned mode=gate_mode();
   if (!start || !mode || !data) return;
   SIZE_T bytes=(SIZE_T)w*h*4;
   if (mode==2) {
      /* A visibly different BGRA surface on every generation. */
      for (SIZE_T i=0;i<bytes/4;i++) ((UINT *)data)[i]=0xffff00ffu;
      vgpuAv1TraceEnd(start,120,stamp[0],stamp[1],stamp[2],w,h);
      return;
   }
   if (!dev->KTCallbacks.pfnCreateSynchronizationObject2Cb ||
       !dev->KTCallbacks.pfnDestroySynchronizationObjectCb ||
       !dev->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb ||
       !dev->KTCallbacks.pfnLock2Cb || !dev->KTCallbacks.pfnUnlock2Cb) goto bad;
   if (!b->gate) {
      InitOnceExecuteOnce(&vgpu_kmt.once,vgpu_kmt_init,NULL,NULL);
      HMODULE gdi=GetModuleHandleW(L"gdi32.dll");
      if (!gdi || !vgpu_kmt.device) goto bad;
      struct evq_gate *n=calloc(1,sizeof(*n));
      if (!n) goto bad;
      b->gate=n;
      PFND3DKMT_SHAREOBJECTS share=(void *)GetProcAddress(gdi,"D3DKMTShareObjects");
      PFND3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 open=(void *)GetProcAddress(gdi,"D3DKMTOpenSyncObjectFromNtHandle2");
      n->signal=(void *)GetProcAddress(gdi,"D3DKMTSignalSynchronizationObjectFromCpu");
      n->destroy=(void *)GetProcAddress(gdi,"D3DKMTDestroySynchronizationObject");
      n->work=CreateThreadpoolWork(gate_worker,n,NULL);
      if (!share || !open || !n->signal || !n->destroy || !n->work) goto bad;
      /* The waiting handle must belong to the runtime device. Open a
       * second handle on the private KMT device only for CPU signalling. */
      D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 a={0};
      a.Info.Type=D3DDDI_MONITORED_FENCE;
      a.Info.Flags.Shared=1;
      a.Info.Flags.NtSecuritySharing=1;
      HRESULT made=dev->KTCallbacks.pfnCreateSynchronizationObject2Cb(dev->hRTDevice.handle,&a);
      if (FAILED(made) || !a.hSyncObject) {
         vgpuAv1TraceEnd(start,119,stamp[0],stamp[1],stamp[2],2,(UINT)made);
         gate_drop(dev,b);return;
      }
      n->wait_fence=a.hSyncObject;
      OBJECT_ATTRIBUTES attr={.Length=sizeof(attr)};
      HANDLE nt=NULL;
      NTSTATUS st=share(1,&a.hSyncObject,&attr,GENERIC_ALL,&nt);
      if (!NT_SUCCESS(st) || !nt) {
         vgpuAv1TraceEnd(start,119,stamp[0],stamp[1],stamp[2],4,(UINT)st);
         gate_drop(dev,b);return;
      }
      D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 o={.hNtHandle=nt,.hDevice=vgpu_kmt.device};
      st=open(&o);
      CloseHandle(nt);
      if (!NT_SUCCESS(st) || !o.hSyncObject) {
         vgpuAv1TraceEnd(start,119,stamp[0],stamp[1],stamp[2],5,(UINT)st);
         gate_drop(dev,b);return;
      }
      n->fence=o.hSyncObject;
      n->value=1;
      if (!NT_SUCCESS(gate_signal(n))) goto bad;
      n->bytes=bytes;
      if (mode>=3 && !(n->scratch=malloc(bytes))) goto bad;
   }
   struct evq_gate *g=b->gate;
   if (g->bytes!=bytes || !NT_SUCCESS(g->result)) goto bad;
   g->stream=stamp[0];g->seq=stamp[1];g->gen=stamp[2];
   g->mode=mode;
   g->delay=mode>=4 ? 48 : mode==3 ? 18 : (g->gen%3==1 ? 18 : 0);
   if (mode>=4) {
      if (!gate_image(dev,g,image,w,h) || !evq_copy_rows(g->scratch,data,w*4,w,h,rgba)) goto bad;
   } else if (g->scratch) memcpy(g->scratch,data,bytes);
   return;
bad:
   vgpuAv1TraceEnd(start,119,stamp[0],stamp[1],stamp[2],1,0);
   gate_drop(dev,b);
}

/* Enqueue on the exact Present context. The caller holds kmCtxLock until
 * PresentCb has returned. No driver lock is needed by the signalling worker. */
void vgpuWindowGate(PTRITON_DEVICE dev,const UINT stamp[8])
{
   if (!stamp[4] || !dev->WindowState) return;
   struct window_state *s=dev->WindowState;
   struct window_storage *b=&s->storage[stamp[4]-1];
   struct evq_gate *g=b->gate;
   if (!g || g->seq!=stamp[1] || g->gen!=stamp[2] || g->stream!=stamp[0]) return;
   UINT64 start=vgpuAv1TraceBegin();
   if (!start) return;
   if (g->mode==4 || g->mode==6) {
      if (!gate_pixels(g,false)) {
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),119,g->stream,g->seq,g->gen,8,0);
         gate_pixels(g,true);
         return;
      }
      if (g->mode==6) {
         g->pending=true;
         SubmitThreadpoolWork(g->work);
      }
      return;
   }
   if (g->mode==3) {
      D3DDDICB_LOCK2 l={.hAllocation=b->handle};
      if (FAILED(dev->KTCallbacks.pfnLock2Cb(dev->hRTDevice.handle,&l)) || !l.pData) {
         vgpuAv1TraceEnd(start,119,g->stream,g->seq,g->gen,3,0);
         return;
      }
      g->mapped=l.pData;
   }
   g->value++;
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait={0};
   wait.hContext=dev->hKMContext;
   wait.ObjectCount=1;
   wait.ObjectHandleArray=&g->wait_fence;
   wait.MonitoredFenceValueArray=&g->value;
   HRESULT hr=dev->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb(dev->hRTDevice.handle,&wait);
   vgpuAv1TraceEnd(start,116,g->stream,g->seq,g->gen,g->delay,(UINT)hr);
   if (hr!=S_OK) {
      gate_drain(dev,b);
      return;
   }
   if (g->image) {
      if (!gate_pixels(g,false))
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),119,g->stream,g->seq,g->gen,8,0);
   } else if (g->scratch) {
      /* Dedicated diagnostic allocation. If the wait does not protect
       * reading it, the negative-control colour is unambiguous. */
      for (SIZE_T i=0;i<g->bytes/4;i++) ((UINT *)g->mapped)[i]=0xffff00ffu;
      MemoryBarrier();
      g->prepared=true;
   }
   g->pending=true;
   SubmitThreadpoolWork(g->work);
}
#endif
