/* Pool resources belong to the DDI device. Every lease ends after the
 * runtime returns. LockCb still orders the next write with Windows readers. */
static void frame_free(PTRITON_DEVICE dev, struct evq_async_slot *slot);

static void window_drop_entry(PTRITON_DEVICE dev,struct window_state *state,unsigned i)
{
   struct window_storage *b=&state->storage[i];
#ifdef EVQ_WINDOW_DIAGNOSTICS
   if (b->gate) gate_drop(dev,b);
#endif
   if (b->frame) frame_free(dev,b->frame);
   if (b->handle) {
      D3DDDICB_DEALLOCATE da={0};
      da.NumAllocations=1;
      da.HandleList=&b->handle;
      if (FAILED(dev->KTCallbacks.pfnDeallocateCb(dev->hRTDevice.handle,&da)))
         vgpuAv1TraceEnd(vgpuAv1TraceBegin(),94,0,0,0,i,30);
   }
   memset(b,0,sizeof(*b));
}

static unsigned window_place(PTRITON_DEVICE dev,struct window_state *s,evq_blt_key key)
{
   uint64_t bytes=evq_pool_bytes(key);
   for (;;) {
      unsigned i=evq_pool_place(&s->pool,bytes);
      if (i==EVQ_POOL_NONE || !s->pool.entries[i].stream) return i;
      if (!evq_pool_evict(&s->pool,i)) return EVQ_POOL_NONE;
      window_drop_entry(dev,s,i);
   }
}

static void window_stamp(UINT stamp[8],UINT stream,UINT seq,UINT n,UINT k,UINT id,
                         ULONGLONG cookie,UINT owner)
{
   stamp[0]=stream; stamp[1]=seq; stamp[2]=n; stamp[3]=k; stamp[4]=id+1;
   stamp[5]=(UINT)cookie; stamp[6]=(UINT)(cookie>>32); stamp[7]=owner;
}

// Counters only; no handle or cookie is recorded. Diagnostic-only escapes
// run on the DDI caller before/after PresentCb and at the next writable lock.
void vgpuWindowObserve(PTRITON_DEVICE dev, const UINT stamp[8], UINT phase)
{
   if (!stamp[0]) return;
   UINT64 t=vgpuAv1TraceBegin();
   if (!t) return;
   evq_frame_probe q={0};
   q.cookie=stamp[5] | ((ULONGLONG)stamp[6]<<32);
   if (!q.cookie) return;
   q.version=EVQ_FRAME_V1;
   VIOGPU_ESCAPE esc={0};
   esc.Type=EVQ_FRAME_PROBE;
   esc.DataLength=sizeof(q);
   memcpy(&esc.Id,&q,sizeof(q));
   HRESULT hr=tritonKmEscape(&dev->Km,&esc);
   memcpy(&q,&esc.Id,sizeof(q));
   if (FAILED(hr) || q.accepted!=EVQ_FRAME_V1) {
      vgpuAv1TraceEnd(t,114,stamp[0],stamp[1],stamp[2],phase,(UINT)hr);
      return;
   }
   vgpuAv1TraceEnd(t,phase,stamp[0],stamp[1],stamp[2],q.blt,q.flip);
   vgpuAv1TraceEnd(t,phase+1,stamp[0],stamp[1],stamp[2],q.render,q.other);
   vgpuAv1TraceEnd(t,phase+2,stamp[0],stamp[1],stamp[2],q.matched,q.generated);
   vgpuAv1TraceEnd(t,phase+3,stamp[0],stamp[1],stamp[2],q.copied,q.flags);
}

static void window_end_lease(struct window_state *s,UINT stamp[8],bool ok)
{
   UINT id=stamp[4]-1;
   bool closed=s && evq_pool_finish(&s->pool,id,stamp[0],stamp[2],stamp[7],ok);
   if (closed && ok) memcpy(s->storage[id].last,stamp,8*sizeof(UINT));
   vgpuAv1TraceEnd(vgpuAv1TraceBegin(),113,stamp[0],stamp[1],stamp[2],stamp[3],closed && ok);
   stamp[4]=0;
}

void vgpuWindowReturned(PTRITON_DEVICE dev, UINT stamp[8],HRESULT hr)
{
   if (!stamp[4]) return;
   EnterCriticalSection(&dev->presentLock);
   window_end_lease(dev->WindowState,stamp,hr==S_OK);
   LeaveCriticalSection(&dev->presentLock);
}

static UINT window_owner(PTRITON_RESOURCE r)
{
   if (!r->evqPoolOwner) r->evqPoolOwner=vgpuAv1TraceId();
   return r->evqPoolOwner;
}

static unsigned window_direct_lease(PTRITON_DEVICE dev,struct window_state *s,
                                     PTRITON_RESOURCE src,evq_blt_key key,bool rgba,UINT k,
                                     UINT seq,UINT stamp[8],bool *created)
{
   unsigned id=evq_pool_find(&s->pool,key,rgba,k);
   *created=id==EVQ_POOL_NONE;
   if (*created) id=window_place(dev,s,key);
   if (id==EVQ_POOL_NONE) return id;
   evq_pool_entry *e=&s->pool.entries[id];
   UINT stream=*created ? vgpuAv1TraceId() : e->stream;
   UINT owner=window_owner(src);
   UINT how=*created ? 0 : e->owner==owner ? 1 : 2;
   if (!evq_pool_start(&s->pool,id,key,rgba,k,stream,e->ticket,owner)) return EVQ_POOL_NONE;
   window_stamp(stamp,stream,seq,e->ticket,k,id,0,owner);
   UINT64 t=vgpuAv1TraceBegin();
   vgpuAv1TraceEnd(t,100,stream,seq,e->ticket,owner,how);
   vgpuAv1TraceEnd(t,97,stream,seq,e->ticket,key.width,key.height);
   return id;
}
