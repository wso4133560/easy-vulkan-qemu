/* SPDX-License-Identifier: MIT
 * Private lab. Record UMD QPC boundaries and optional filtered DWM/DXGI
 * headers. No kernel logger. Keep the default session limited to the UMD. */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0a00
#define EVQ_PRESENT_READER
#include "evq_present_clock.h"
#include <evntrace.h>
#include <evntcons.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include "onset_events.h"

static const wchar_t name[] = L"EVQ-private-DWM-present-v1";
static struct {
    EVENT_TRACE_PROPERTIES p;
    wchar_t logger[128], file[MAX_PATH];
} props;
#ifdef EVQ_CAPTURE_WINDOWS
#include "evq_window_chain.h"
static FILE *chain;
static unsigned chain_count;
#endif
static FILE *out;
static unsigned count;
static LARGE_INTEGER freq;

static void WINAPI record(EVENT_RECORD *ev)
{
#ifdef EVQ_CAPTURE_HANDOFF
    if (external) handoff_record(ev);
#else
    if (external) onset_record(&ev->EventHeader);
#endif
#ifdef EVQ_CAPTURE_WINDOWS
    if (chain && IsEqualGUID(&ev->EventHeader.ProviderId, &evq_present_guid) &&
        ev->EventHeader.EventDescriptor.Id == 2 &&
        ev->UserDataLength == sizeof(EvqChainRow)) {
        EvqChainRow item;
        memcpy(&item, ev->UserData, sizeof(item));
        fprintf(chain,"%lld,%lu,%lu,%lu,%llu,%lu,%lu,%lu,%lld,%lld\n",
                freq.QuadPart,ev->EventHeader.ProcessId,ev->EventHeader.ThreadId,
                item.kind,item.key,item.width,item.height,item.seq,item.start,item.end);
        chain_count++;
        return;
    }
#endif
    if (!IsEqualGUID(&ev->EventHeader.ProviderId, &evq_present_guid) ||
        ev->EventHeader.EventDescriptor.Id != 1 ||
        ev->UserDataLength != sizeof(EvqPresentClock)) {
        return;
    }
    EvqPresentClock r;
    memcpy(&r, ev->UserData, sizeof(r));
    fprintf(out, "%lld,%lu,%lu,%lu,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%ld\n",
            freq.QuadPart, ev->EventHeader.ProcessId, ev->EventHeader.ThreadId, r.dwm,
            r.entry, r.gate, r.flushed, r.armed, r.complete, r.submit, r.returned,
            r.fence, r.result);
    count++;
}

static void serial(const char *kind, ULONG value)
{
    FILE *f = fopen("COM1", "wb");
    if (f) {
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        fprintf(f, "EVQ_CLOCK_%s %lld %lld %lu\r\n", kind, qpc.QuadPart, freq.QuadPart, value);
        fclose(f);
    }
}

int wmain(int argc, WCHAR **argv)
{
    QueryPerformanceFrequency(&freq);
    if (argc == 3 && !wcscmp(argv[1], L"tick")) {
        for (int i = 0; i < 5; ++i) {
            serial(argv[2][0] == L'a' ? "A" : "B", i);
            Sleep(16);
        }
        return 0;
    }
    if (argc == 2 && !wcscmp(argv[1], L"watch")) return onset_watch();
    if (argc != 3) return 2;
    BOOL both = !wcscmp(argv[1], L"start-onset") || !wcscmp(argv[1], L"stop-onset");
    WCHAR file[MAX_PATH], header[MAX_PATH + 16];
    DWORD length = GetFullPathNameW(argv[2], MAX_PATH, file, NULL);
    if (!length || length >= MAX_PATH - 6) return 3;
    wcscpy(header, file);
    wcscat(header, L".events.csv");
    if (GetFileAttributesW(argv[2]) != INVALID_FILE_ATTRIBUTES ||
        (both && GetFileAttributesW(header) != INVALID_FILE_ATTRIBUTES)) return 4;
#ifdef EVQ_CAPTURE_WINDOWS
    WCHAR target[MAX_PATH + 16];
    wcscpy(target,file);
    wcscat(target,L".chain.csv");
    if (both && GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) return 4;
#endif
    wcscat(file, L".etl");
    ULARGE_INTEGER space;
    if (GetDiskFreeSpaceExW(L"C:\\", &space, NULL, NULL))
        serial("SYSTEM_MIB", (ULONG)(space.QuadPart >> 20));
    WCHAR root[4] = {file[0], L':', L'\\', 0};
    if (GetDiskFreeSpaceExW(root, &space, NULL, NULL))
        serial("RESULT_MIB", (ULONG)(space.QuadPart >> 20));
    props.p.Wnode.BufferSize = sizeof(props);
    props.p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    props.p.Wnode.ClientContext = 1;
    props.p.BufferSize = 64;
    props.p.MinimumBuffers = 4;
    props.p.MaximumBuffers = 16;
    props.p.MaximumFileSize = both ? 128 : 16;
    props.p.LogFileMode = EVENT_TRACE_FILE_MODE_SEQUENTIAL;
    props.p.LoggerNameOffset = offsetof(__typeof__(props), logger);
    props.p.LogFileNameOffset = offsetof(__typeof__(props), file);
    if (!wcscmp(argv[1], L"start") || !wcscmp(argv[1], L"start-onset")) {
        TRACEHANDLE session = 0;
        if (GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES) return 4;
        wcscpy(props.file, file);
        ULONG rc = StartTraceW(&session, name, &props.p);
        if (!rc) {
            rc = EnableTraceEx2(session, &evq_present_guid, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                4, 1, 0, 0, NULL);
            if (!rc && both) rc = enable_onset(session);
            if (rc) ControlTraceW(session, NULL, &props.p, EVENT_TRACE_CONTROL_STOP);
        }
        serial("START",rc);
        return rc ? 5 : 0;
    }
    if (wcscmp(argv[1], L"stop") && wcscmp(argv[1], L"stop-onset")) return 6;
    ULONG rc = ControlTraceW(0, name, &props.p, EVENT_TRACE_CONTROL_STOP);
    serial("STOP",rc);
    if (rc || props.p.EventsLost || props.p.LogBuffersLost) return 7;
    EVENT_TRACE_LOGFILEW log = {0};
    log.LogFileName = file;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback = record;
    TRACEHANDLE input = OpenTraceW(&log);
    if (input == INVALID_PROCESSTRACE_HANDLE) return 8;
    out = _wfopen(argv[2], L"wb");
    if (!out) { CloseTrace(input); return 9; }
    fputs("hz,pid,tid,dwm,entry,gate,flushed,armed,complete,submit,returned,fence,result\n", out);
    if (both) {
        external = _wfopen(header, L"wb");
        if (!external) { fclose(out); CloseTrace(input); return 13; }
#ifdef EVQ_CAPTURE_HANDOFF
        fputs("qpc,provider,id,version,opcode,pid,tid,bytes,key,surface,count,state,width,height,producer\n", external);
#else
        fputs("qpc,provider,id,version,opcode,pid,tid\n", external);
#endif
    }
#ifdef EVQ_CAPTURE_WINDOWS
    if (both) {
        chain = _wfopen(target, L"wb");
        if (!chain) { fclose(out); fclose(external); CloseTrace(input); return 11; }
        fputs("hz,pid,tid,kind,key,width,height,seq,start,end\n",chain);
    }
#endif
    rc = ProcessTrace(&input,1,NULL,NULL);
    CloseTrace(input);
    int ok = !ferror(out) && !rc && count;
    if (fclose(out)) ok = 0;
    if (external) {
        if (ferror(external) || !event_count) ok = 0;
        if (fclose(external)) ok = 0;
        serial("EXTERNAL", event_count);
    }
#ifdef EVQ_CAPTURE_WINDOWS
    if (chain) {
        if (ferror(chain) || !chain_count) ok = 0;
        if (fclose(chain)) ok = 0;
        serial("CHAIN", chain_count);
    }
#endif
    serial("ROWS",count);
    if (ok) DeleteFileW(file);
    return ok ? 0 : 10;
}
