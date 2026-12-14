/* Read only the v1 numeric tick records emitted by timing57.patch. No ETW
 * sessions are started here. Pass a completed .etl and a new output CSV. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <stdio.h>
#include <string.h>

static const GUID clock_provider = {0x412fcf7b,0x9668,0x4820,{0xb9,0xa3,0xf1,0xc3,0x8c,0xf9,0x47,0x73}};
static FILE *stream;
static unsigned count, invalid;

static void WINAPI tick(PEVENT_RECORD record)
{
    EVENT_HEADER *header = &record->EventHeader;
    if (!IsEqualGUID(&clock_provider, &header->ProviderId) || header->EventDescriptor.Id != 1)
        return;
    LONGLONG fields[15];
    if (header->EventDescriptor.Version != 1 || record->UserDataLength != sizeof(fields) || !record->UserData) {
        ++invalid;
        return;
    }
    memcpy(fields, record->UserData, sizeof(fields));
    fprintf(stream, "%lu,%lld", header->ThreadId, header->TimeStamp.QuadPart);
    for (size_t i = 0; i < 15; i++)
        fprintf(stream, ",%lld", fields[i]);
    fputc('\n', stream);
    ++count;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    EVENT_TRACE_LOGFILEA log = {0};
    log.LogFileName = argv[1];
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback = tick;
    TRACEHANDLE handle = OpenTraceA(&log);
    if (handle == INVALID_PROCESSTRACE_HANDLE) return 3;
    stream = fopen(argv[2], "wb");
    if (!stream) {
        CloseTrace(handle);
        return 4;
    }
    fprintf(stream, "tid,event_qpc,seq,mode,p,grid,target,callback,wake,now,clock,next,promote_start,promote_end,promoted,notify,returned\n");
    ULONG status = ProcessTrace(&handle, 1, NULL, NULL);
    CloseTrace(handle);
    LONGLONG freq = log.LogfileHeader.PerfFreq.QuadPart;
    fprintf(stderr, "freq=%lld samples=%u invalid=%u events_lost=%lu buffers_lost=%lu status=%lu\n",
            freq, count, invalid, log.LogfileHeader.EventsLost, log.LogfileHeader.BuffersLost, status);
    int error = ferror(stream);
    return fclose(stream) || error || status || !count || invalid ||
           log.LogfileHeader.EventsLost || log.LogfileHeader.BuffersLost || freq <= 0;
}
