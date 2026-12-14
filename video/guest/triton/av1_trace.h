/* Optional, bounded QPC trace in the gap between the first IV42 control
 * block and IV_INPUT. Enabled only by both an operator and a host header.
 * There are no guest addresses, file names or media bytes in the capture. */
#define TRACE_OFFSET 8192u
typedef struct {
    uint64_t start, end;
    uint32_t kind, pid, tid, session, seq, view, info, aux;
} av1_event;
typedef struct {
    char magic[8];
    uint32_t count, lost;
    av1_event records[];
} av1_log;
_Static_assert(sizeof(av1_event) == 48 && sizeof(av1_log) == 16, "AV1 trace ABI");
_Static_assert(IV_CTL + sizeof(struct iv42_ctl) < TRACE_OFFSET, "trace overlaps IV42");
#define TRACE_LIMIT ((IV_INPUT - TRACE_OFFSET - sizeof(av1_log)) / sizeof(av1_event))

static uint32_t next_trace_id;
UINT vgpuAv1TraceId(void)
{
    return __atomic_add_fetch(&next_trace_id, 1, __ATOMIC_RELAXED);
}

static uint64_t trace_now(void)
{
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return (now.QuadPart / freq.QuadPart) * 1000000 +
           (now.QuadPart % freq.QuadPart) * 1000000 / freq.QuadPart;
}

UINT64 vgpuAv1TraceBegin(void)
{
    return __atomic_load_n(&trace_enabled, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&iv_base, __ATOMIC_ACQUIRE) ? trace_now() : 0;
}

void vgpuAv1TraceEnd(UINT64 begin, UINT kind, UINT session, UINT seq, UINT view, UINT info, UINT aux)
{
    if (!begin) return;
    BYTE *base = __atomic_load_n(&iv_base, __ATOMIC_ACQUIRE);
    if (!base) return;
    av1_log *log = (av1_log *)(base + TRACE_OFFSET);
    if (memcmp(log->magic, "EVQAVT01", 8)) return;
    uint32_t i = __atomic_fetch_add(&log->count, 1, __ATOMIC_RELAXED);
    if (i >= TRACE_LIMIT) {
        __atomic_store_n(&log->lost, 1, __ATOMIC_RELEASE);
        return;
    }
    av1_event *e = &log->records[i];
    *e = (av1_event){begin, trace_now(), 0, GetCurrentProcessId(), GetCurrentThreadId(),
                    session, seq, view, info, aux};
    __atomic_store_n(&e->kind, kind, __ATOMIC_RELEASE);
}
