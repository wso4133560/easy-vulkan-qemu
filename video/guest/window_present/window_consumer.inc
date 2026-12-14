// CPU windows only. The mapped page view belongs to the allocation, and
// CpuMapLocked pointers never survive a lock release or a residency change.
C_ASSERT(sizeof(evq_frame_wire) == 64);
static LONG64 FrameRead(volatile LONG64 *p) { return InterlockedCompareExchange64(p, 0, 0); }
static volatile LONG64 g_FrameOrder = 0;

evq_frame_wire *VioGpuAllocation::FrameMap()
{
    UCHAR *base = (UCHAR *)CpuMapLocked();
    return base ? (evq_frame_wire *)(base + EVQ_FRAME_BYTES(m_3dOptions.width,m_3dOptions.height)) : NULL;
}

BOOLEAN VioGpuAllocation::FrameBind(const evq_frame_binding &b)
{
    PAGED_CODE();
    if (b.version != EVQ_FRAME_V1 || !b.stream || b.index >= 3 || !evq_frame_shape(b.width,b.height) ||
        m_IsBlob || !IsCoherent() || m_IsShared || m_IsPrimary ||
        !IsLinear32BppVirtioFormat(m_3dOptions.format) ||
        b.width != m_3dOptions.width || b.height != m_3dOptions.height ||
        m_Size != EVQ_FRAME_BYTES(b.width,b.height)+sizeof(evq_frame_wire)) return FALSE;
    auto guard = LockGuard();
    if (m_FrameStream) return FALSE;
    evq_frame_wire *p = FrameMap();
    if (!p || !evq_frame_valid(b.stream,b.index,FrameRead(&p->stream),FrameRead(&p->index)) ||
        FrameRead(&p->issued) || FrameRead(&p->written) || FrameRead(&p->consumed) ||
        FrameRead(&p->rejected)) return FALSE;
    InterlockedExchange64(&p->route,10);
    KeInitializeEvent(&m_FrameReady, SynchronizationEvent, FALSE);
    m_FrameIndex = b.index;
    InterlockedExchange(&m_FrameStream, (LONG)b.stream);
    return TRUE;
}

// A private staging pair. Never attach an arbitrary rectangle, resource
// type, or layout to the worker: both full-frame extents are checked here.
BOOLEAN VioGpuAllocation::FramePair(VioGpuAllocation *dst, const evq_frame_request &r)
{
    if (!dst || dst==this || !evq_frame_shape(r.width,r.height) || !IsFrameSource() ||
        !evq_frame_valid((UINT)m_FrameStream,m_FrameIndex,r.stream,r.index) ||
        !CanCpuBltTo(dst) || dst->IsFrameSource() || !dst->IsCoherent() ||
        dst->m_IsPrimary || dst->m_IsShared || dst->m_Size!=m_Size ||
        dst->m_3dOptions.format!=m_3dOptions.format ||
        m_3dOptions.width!=r.width || m_3dOptions.height!=r.height ||
        dst->m_3dOptions.width!=r.width || dst->m_3dOptions.height!=r.height) return FALSE;
    auto guard=LockGuard();
    evq_frame_wire *p=FrameMap();
    return p && r.ticket && FrameRead(&p->issued)==r.ticket;
}

void VioGpuAllocation::FrameMark(UINT stage)
{
    if (!IsFrameSource()) return;
    auto guard=LockGuard();
    evq_frame_wire *p=FrameMap();
    if (p) InterlockedExchange64(&p->route,stage);
}

// Notification is only a wake-up. The generation and producer's release
// store, not the event state, authorize a copy. A late notification cannot
// advance a recycled slot. A worker can finish before this escape arrives.
BOOLEAN VioGpuAllocation::FrameNotify(const evq_frame_request &r)
{
    auto guard=LockGuard();
    if (!r.ticket || !evq_frame_valid((UINT)m_FrameStream,m_FrameIndex,r.stream,r.index) ||
        r.width!=m_3dOptions.width || r.height!=m_3dOptions.height) return FALSE;
    if (!m_FrameActive) return m_FrameLast==r.ticket;
    if (m_FrameActive!=r.ticket) return FALSE;
    evq_frame_wire *p=FrameMap();
    if (!p || FrameRead(&p->issued)!=r.ticket ||
        (FrameRead(&p->written)!=r.ticket && FrameRead(&p->rejected)!=r.ticket)) return FALSE;
    KeSetEvent(&m_FrameReady,IO_NO_INCREMENT,FALSE);
    return TRUE;
}

UINT VioGpuAllocation::FrameClaim()
{
    auto guard = LockGuard();
    evq_frame_wire *p = FrameMap();
    if (!p || m_FrameActive || !evq_frame_valid((UINT)m_FrameStream,m_FrameIndex,
        FrameRead(&p->stream),FrameRead(&p->index))) return 0;
    LONG64 n = FrameRead(&p->issued);
    if (!evq_frame_next(m_FrameLast,n) || FrameRead(&p->consumed) != m_FrameLast ||
        FrameRead(&p->rejected)) return 0;
    KeClearEvent(&m_FrameReady);
    m_FrameOrder = InterlockedIncrement64(&g_FrameOrder);
    InterlockedExchange64(&p->route,14);
    m_FrameActive = (UINT)n;
    return (UINT)n;
}

void VioGpuAllocation::FrameEnd(UINT ticket, BOOLEAN ok, UINT route, BOOLEAN waited)
{
    if (!ticket) return;
    auto guard = LockGuard();
    if (ticket != m_FrameActive) return;
    evq_frame_wire *p = FrameMap();
    m_FrameActive = 0;
    m_FrameLast = ticket;
    if (!p) return;
    InterlockedExchange64(&p->route,route);
    InterlockedExchange64(&p->waited,waited);
    if (ok && FrameRead(&p->issued) == ticket && FrameRead(&p->written) == ticket &&
        evq_frame_valid((UINT)m_FrameStream,m_FrameIndex,FrameRead(&p->stream),FrameRead(&p->index)))
        InterlockedExchange64(&p->consumed,ticket);
    else
        InterlockedExchange64(&p->rejected,ticket);
}

// Only on the pageable CPU path. Never sleep with an allocation, adapter
// or queue lock held. On timeout, retire without touching the destination.
BOOLEAN VioGpuAllocation::FrameCopy(VioGpuAllocation *dst, const RECT *rects, UINT count,
                                     INT dx, INT dy, UINT ticket, UINT route)
{
    PAGED_CODE();
    if (!IsFrameSource()) return !ticket && CpuBltTo(dst,rects,count,dx,dy);
    if (!ticket) return FALSE;
    const ULONGLONG deadline = KeQueryInterruptTime() + 1200000; // 120 ms
    BOOLEAN waited = FALSE;
    for (;;) {
        int ready = -1;
        {
            auto guard = LockGuard();
            if (ticket != m_FrameActive) return FALSE;
            evq_frame_wire *p = FrameMap();
            if (p && evq_frame_valid((UINT)m_FrameStream,m_FrameIndex,
                                     FrameRead(&p->stream),FrameRead(&p->index)))
                ready = evq_frame_state(ticket,FrameRead(&p->issued),FrameRead(&p->written),
                                        FrameRead(&p->rejected));
        }
        if (ready == 1) {
            BOOLEAN ok = CpuBltTo(dst,rects,count,dx,dy,ticket);
            FrameEnd(ticket,ok,route,waited);
            return ok;
        }
        ULONGLONG now = KeQueryInterruptTime();
        if (ready < 0 || now >= deadline) break;
        waited = TRUE;
        LARGE_INTEGER sleep;
        if (route==4) {
            // Dedicated escape on the submitting DDI thread. No callbacks
            // on the producer, and no polling the system timer tick.
            sleep.QuadPart = -(LONG64)(deadline-now);
            if (KeWaitForSingleObject(&m_FrameReady,Executive,KernelMode,FALSE,&sleep)!=STATUS_SUCCESS)
                break;
        } else {
            sleep.QuadPart = -2000;
            KeDelayExecutionThread(KernelMode,FALSE,&sleep);
        }
    }
    FrameEnd(ticket,FALSE,route,waited);
    return FALSE;
}
