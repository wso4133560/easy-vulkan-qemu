/* SPDX-License-Identifier: MIT
 * Private test guest only. Add two event-ID allowlists to the optional
 * present clock. Export headers only, never DXGI or DWM event payloads. */
#ifndef EVQ_ONSET_EVENTS_H
#define EVQ_ONSET_EVENTS_H
#include <tlhelp32.h>

static const GUID dwm_core = {
    0x9e9bba3c, 0x2e38, 0x40cb, {0x99,0xf4,0x9e,0x82,0x81,0x42,0x51,0x64}
};
static const GUID dxgi_runtime = {
    0xca11c036, 0x0102, 0x4a2d, {0xa6,0xad,0xf0,0x3c,0xfe,0xd5,0xd3,0xc9}
};
static FILE *external;
static unsigned event_count;

/* Some MinGW SDKs define ENABLE_TRACE_PARAMETERS but lack EVENT_FILTER_EVENT_ID. */
typedef struct OnsetIds {
    BOOLEAN include;
    BYTE reserved;
    USHORT count;
    USHORT ids[32];
} OnsetIds;

static ULONG enable_ids(TRACEHANDLE session, const GUID *id, ULONGLONG mask,
                        OnsetIds ids)
{
    EVENT_FILTER_DESCRIPTOR desc = {
        (ULONGLONG)(ULONG_PTR)&ids, (ULONG)(offsetof(OnsetIds,ids)+ids.count*sizeof(USHORT)), 0x80000200UL
    };
    ENABLE_TRACE_PARAMETERS parameters = {0};
    parameters.Version = 2;
    parameters.EnableFilterDesc = &desc;
    parameters.FilterDescCount = 1;
    return EnableTraceEx2(session, id, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                          TRACE_LEVEL_VERBOSE, mask, 0, 1000, &parameters);
}

#ifdef EVQ_CAPTURE_HANDOFF
#include "handoff_events.h"
#endif

static ULONG enable_onset(TRACEHANDLE session)
{
    /* DWM schedule present, process present history, schedule surface update.
     * DXGI Present and PresentMultiplaneOverlay start/stop. */
#ifdef EVQ_CAPTURE_HANDOFF
    ULONG rc = enable_handoff(session);
#else
    ULONG rc = enable_ids(session, &dwm_core, 0x81,
                          (OnsetIds){TRUE, 0, 4, {15, 16, 64, 196}});
#endif
    if (rc) return rc;
    return enable_ids(session, &dxgi_runtime, 2,
                      (OnsetIds){TRUE, 0, 4, {42, 43, 55, 56}});
}

#ifndef EVQ_CAPTURE_HANDOFF
static void onset_record(const EVENT_HEADER *h)
{
    const char *provider = NULL;
    USHORT id = h->EventDescriptor.Id;
    if (IsEqualGUID(&h->ProviderId, &dwm_core) &&
        (id == 15 || id == 16 || id == 64 || id == 196)) provider = "dwm";
    if (IsEqualGUID(&h->ProviderId, &dxgi_runtime) &&
        (id == 42 || id == 43 || id == 55 || id == 56)) provider = "dxgi";
    if (!provider) return;
    fprintf(external, "%lld,%s,%u,%u,%u,%lu,%lu\n", h->TimeStamp.QuadPart,
            provider, id, h->EventDescriptor.Version, h->EventDescriptor.Opcode,
            h->ProcessId, h->ThreadId);
    event_count++;
}

#endif

/* Map the temporary browser's children during the inter-play pause.
 * Only record msedge.exe PIDs, parents and the snapshot clock. */
static int onset_watch(void)
{
    Sleep(13000);
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 11;
    PROCESSENTRY32W pe = {0};
    pe.dwSize = sizeof(pe);
    LARGE_INTEGER time;
    QueryPerformanceCounter(&time);
    FILE *port = fopen("COM1", "wb");
    if (port && Process32FirstW(snapshot, &pe)) {
        do {
            if (!_wcsicmp(pe.szExeFile, L"msedge.exe")) {
                fprintf(port, "EVQ_EDGE_CHILD %lld %lu %lu\r\n",
                        time.QuadPart, pe.th32ProcessID, pe.th32ParentProcessID);
            }
        } while (Process32NextW(snapshot, &pe));
    }
    CloseHandle(snapshot);
    if (!port) return 12;
    return fclose(port) != 0;
}
#endif
