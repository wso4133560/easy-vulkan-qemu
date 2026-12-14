/* Temporary graphics-only ETW session. Build with MinGW-w64:
 * gcc -O2 -Wall window_route_win32.c -ladvapi32 -ltdh -o route.exe
 * Run elevated in the test VM with one argument (a new output CSV). Optional --handoff includes Win32k and DWM. No ETL,
 * addresses, windows, filenames or arbitrary provider payloads are saved.
 * Numeric events and bRedirectedPresent follow the Windows graphics manifest.
 */
#define _WIN32_WINNT 0x0a00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const GUID krnl={0x802ec45a,0x1e99,0x4b83,{0x99,0x20,0x87,0xc9,0x82,0x77,0xba,0x9d}};
static const GUID dxgi={0xca11c036,0x0102,0x4a2d,{0xa6,0xad,0xf0,0x3c,0xfe,0xd5,0xd3,0xc9}};
static const GUID win32k={0x8c416c79,0xd49b,0x4f01,{0xa4,0x67,0xe5,0x6d,0x3a,0xa8,0x23,0x4c}};
static const GUID dwm={0x9e9bba3c,0x2e38,0x40cb,{0x99,0xf4,0x9e,0x82,0x81,0x42,0x51,0x64}};
static int handoff;
static WCHAR name[]=L"EvqWindowRoute";
static FILE *output;
static LARGE_INTEGER freq;
static unsigned rows, errors;

static LONGLONG field(PEVENT_RECORD event, PCWSTR key)
{
    PROPERTY_DATA_DESCRIPTOR d={0};
    d.PropertyName=(ULONGLONG)(ULONG_PTR)key;
    d.ArrayIndex=ULONG_MAX;
    ULONG size=0;
    ULONGLONG value=0;
    if (TdhGetPropertySize(event,0,NULL,1,&d,&size)!=ERROR_SUCCESS ||
        size==0 || size>sizeof(value) ||
        TdhGetProperty(event,0,NULL,1,&d,size,(PBYTE)&value)!=ERROR_SUCCESS)
        return -1;
    return (LONGLONG)value;
}

/* IDs are local to this recording. Never emit OS tokens or addresses. */
static unsigned alias_id(LONGLONG n)
{
    static LONGLONG table[32768];
    if (n==0 || n==-1) return 0;
    unsigned pos=(unsigned)(((ULONGLONG)n>>4)^((ULONGLONG)n>>24)) & 32767;
    for (unsigned j=0;j<32768;j++,pos=(pos+1)&32767) {
        if (table[pos]==0) table[pos]=n;
        if (table[pos]==n) return pos+1;
    }
    errors++;
    return 0;
}

static VOID WINAPI record(PEVENT_RECORD event)
{
    const EVENT_HEADER *h=&event->EventHeader;
    unsigned id=h->EventDescriptor.Id;
    int val=-1;
    unsigned token=0,surface=0,bind=0;
    LONGLONG count=0;
    const char *kind=NULL;
    if (IsEqualGUID(&h->ProviderId,&krnl)) {
        switch (id) {
        case 166: kind="blit"; val=field(event,L"bRedirectedPresent"); break;
        case 168: kind="flip"; break;
        case 171: kind="history"; val=field(event,L"Model"); break;
        case 172: kind="history-info"; break;
        case 184: kind="present"; break;
        case 215: kind="history-detail"; val=field(event,L"Model"); break;
        case 501: kind="cancel"; break;
        default: return;
        }
        if (handoff && (id==171 || id==172 || id==215))
            token=alias_id(field(event,L"Token"));
    } else if (handoff && IsEqualGUID(&h->ProviderId,&win32k)) {
        if (id==201) kind="surface";
        else if (id==301) { kind="state";val=(int)field(event,L"NewState"); }
        else return;
        surface=alias_id(field(event,L"CompositionSurfaceLuid"));
        count=field(event,L"PresentCount");
        bind=alias_id(field(event,L"BindId"));
    } else if (handoff && IsEqualGUID(&h->ProviderId,&dwm)) {
        switch (id) {
        case 15: kind="schedule";break;
        case 64: kind="get-history";break;
        case 196:
            kind="update";
            surface=alias_id(field(event,L"luidSurface"));
            count=field(event,L"PresentCount");
            if (count==-1) count=field(event,L"OutOfFrameDirectFlipPresentCount");
            bind=alias_id(field(event,L"bindId"));
            break;
        default: return;
        }
    } else if (IsEqualGUID(&h->ProviderId,&dxgi)) {
        if (id==42) kind="dxgi-start";
        else if (id==43) kind="dxgi-stop";
        else return;
    } else return;
    if (rows>=200000) { errors++; return; }
    LONGLONG t=h->TimeStamp.QuadPart;
    LONGLONG us=t/freq.QuadPart*1000000 + (t%freq.QuadPart)*1000000/freq.QuadPart;
    if (handoff) {
        if (fprintf(output,"%lld,%lu,%lu,%s,%u,%d,%u,%u,%lld,%u\n",(long long)us,
                h->ProcessId,h->ThreadId,kind,id,val,token,surface,(long long)count,bind)<0) errors++;
    } else if (fprintf(output,"%lld,%lu,%lu,%s,%u,%d\n",(long long)us,
                h->ProcessId,h->ThreadId,kind,id,val)<0) errors++;
    rows++;
}

static DWORD WINAPI run(LPVOID ptr)
{
    return ProcessTrace((PTRACEHANDLE)ptr,1,NULL,NULL);
}

int main(int argc, char **argv)
{
    struct { EVENT_TRACE_PROPERTIES p; WCHAR logger[128]; } session={0};
    EVENT_TRACE_PROPERTIES *p=&session.p;
    EVENT_TRACE_LOGFILEW log={0};
    TRACEHANDLE h=0, reader=INVALID_PROCESSTRACE_HANDLE;
    HANDLE thread=NULL;
    DWORD end=ERROR_INVALID_STATE;
    handoff=argc==3 && !strcmp(argv[2],"--handoff");
    if ((!handoff && argc!=2) || !QueryPerformanceFrequency(&freq)) return 2;
    HANDLE file=CreateFileA(argv[1],GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return 3;
    CloseHandle(file);
    output=fopen(argv[1],"wb");
    if (!output) return 4;
    fputs(handoff?"us,pid,tid,kind,id,value,token,surface,count,bind\n":"us,pid,tid,kind,id,value\n",output);
    p->Wnode.BufferSize=sizeof(session);
    p->Wnode.Flags=WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext=1;
    p->BufferSize=128;
    p->MinimumBuffers=16;
    p->MaximumBuffers=96;
    p->FlushTimer=1;
    p->LogFileMode=EVENT_TRACE_REAL_TIME_MODE;
    p->LoggerNameOffset=sizeof(*p);
    ULONG rc=StartTraceW(&h,name,p);
    if (rc) { printf("start=%lu\n",rc); fclose(output);return 5; }
    log.LoggerName=name;
    log.ProcessTraceMode=PROCESS_TRACE_MODE_REAL_TIME|PROCESS_TRACE_MODE_EVENT_RECORD|PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback=record;
    reader=OpenTraceW(&log);
    if (reader==INVALID_PROCESSTRACE_HANDLE) { rc=GetLastError();goto done; }
    thread=CreateThread(NULL,0,run,&reader,0,NULL);
    if (!thread) { rc=GetLastError(); goto done; }
    rc=EnableTraceEx2(h,&krnl,EVENT_CONTROL_CODE_ENABLE_PROVIDER,TRACE_LEVEL_VERBOSE,0x08000001,0,0,NULL);
    if (!rc) rc=EnableTraceEx2(h,&dxgi,EVENT_CONTROL_CODE_ENABLE_PROVIDER,TRACE_LEVEL_VERBOSE,2,0,0,NULL);
    if (!rc && handoff) rc=EnableTraceEx2(h,&win32k,EVENT_CONTROL_CODE_ENABLE_PROVIDER,TRACE_LEVEL_VERBOSE,0x400001000ULL,0,0,NULL);
    if (!rc && handoff) rc=EnableTraceEx2(h,&dwm,EVENT_CONTROL_CODE_ENABLE_PROVIDER,TRACE_LEVEL_VERBOSE,0x81,0,0,NULL);
    if (!rc) {
        puts("EVQ_ROUTE_READY");fflush(stdout);
        Sleep(62000);
    }
done:
    {
        ULONG stop=ControlTraceW(h,NULL,p,EVENT_TRACE_CONTROL_STOP);
        if (!rc) rc=stop;
    }
    if (thread) {
        if (WaitForSingleObject(thread,10000)!=WAIT_OBJECT_0) return 6;
        GetExitCodeThread(thread,&end);
        CloseHandle(thread);
    }
    if (reader!=INVALID_PROCESSTRACE_HANDLE) CloseTrace(reader);
    if (fclose(output)) errors++;
    printf("route rc=%lu consumer=%lu lost=%lu buffers=%lu errors=%u rows=%u\n",
           rc,end,p->EventsLost,p->RealTimeBuffersLost,errors,rows);
    return rc || end || p->EventsLost || p->RealTimeBuffersLost || errors || !rows;
}
