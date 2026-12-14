#pragma once
/* A Flush1 event is private to one publish slot. Only the owner of the
 * live generation may consume it. Event notification can precede the
 * wait, but never proves device health by itself. */
struct evq_flush {
    HANDLE event;
    UINT armed;
};

static inline BOOL evq_flush_open(struct evq_flush *f)
{
    if (!f->event) f->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    return f->event && !f->armed;
}

static inline BOOL evq_flush_arm(struct evq_flush *f, UINT generation)
{
    if (!f->event || f->armed || !generation) return FALSE;
    f->armed = generation;
    return TRUE;
}

/* A timeout is a failed presentation, not permission to return a frame.
 * Do not recycle or close a handle still held by the DXVK completion. */
static inline BOOL evq_flush_wait(struct evq_flush *f, UINT generation, DWORD timeout)
{
    if (!generation || f->armed != generation ||
        WaitForSingleObject(f->event, timeout) != WAIT_OBJECT_0) return FALSE;
    f->armed = 0;
    return TRUE;
}

static inline void evq_flush_close(struct evq_flush *f)
{
    if (!f->event) return;
    if (f->armed && !evq_flush_wait(f, f->armed, 0)) {
        /* A hung device can still issue a late SetEvent. Quarantine this
         * handle until process exit instead of letting it alias another
         * object's handle. The first failed wait disables this publisher. */
        return;
    }
    CloseHandle(f->event);
    f->event = NULL;
}
