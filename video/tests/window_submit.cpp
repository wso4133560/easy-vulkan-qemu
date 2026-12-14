// Exercise the actual opt-in DDI hook with a fake context and one process per mode.
#include <cstdlib>
#include <cstdint>
#include <cwchar>
#include <string>

using BOOL = int;
using UINT = unsigned;
using UINT64 = uint64_t;
using WCHAR = wchar_t;
using PVOID = void *;
using INIT_ONCE = bool;
using PINIT_ONCE = bool *;
#define CALLBACK
#define INIT_ONCE_STATIC_INIT false
#define ARRAYSIZE(a) (sizeof(a)/sizeof(*(a)))
constexpr int TRUE = 1, FALSE = 0;
constexpr UINT D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT = 128;
struct av1_reader { UINT id, width, height; };
struct av1_slot { av1_reader *reader; UINT first, count; BOOL array, fresh; };
struct device { av1_slot *Av1Bindings; int *pCtx1; };
using PTRITON_DEVICE = device *;
static std::wstring setting;
static int configReads, flushes, traceCount, traceMode, expectedReader;
static bool trace;
static void require(bool b) { if (!b) std::abort(); }
static UINT GetEnvironmentVariableW(const WCHAR* name, WCHAR* value, UINT n) {
    require(std::wcscmp(name,L"EVQ_VIDEO_SUBMIT") == 0);
    ++configReads;
    if (n > setting.size()) std::wcscpy(value,setting.c_str());
    return static_cast<UINT>(setting.size());
}
static bool InitOnceExecuteOnce(PINIT_ONCE done, BOOL (*fn)(PINIT_ONCE,PVOID,PVOID*),
                                PVOID arg, PVOID* context) {
    if (!*done) *done = fn(done,arg,context);
    return *done;
}
static UINT64 vgpuAv1TraceBegin() { return trace ? 1 : 0; }
static void vgpuAv1TraceEnd(UINT64 start, int kind, BOOL mode, int seq, UINT id, UINT w, UINT h) {
    if (!start) return;
    require(kind == 82 && !seq && id == static_cast<UINT>(expectedReader) && w == 1280 && h == 720);
    traceMode = mode;
    ++traceCount;
}
static void ID3D11DeviceContext1_Flush(int *ctx) { require(ctx == &flushes); ++*ctx; }
#include "../guest/window_submit/video_submit.inc"

int main(int argc, char** argv) {
    const std::string value = argc > 1 ? argv[1] : "";
    setting.assign(value.begin(),value.end());
    const int active = value == "1";
    trace = argc > 2;
    constexpr UINT n = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    av1_slot slots[6*n] = {};
    av1_reader a{9,1280,720}, b{10,1280,720};
    device d{slots,&flushes};
    slots[0] = {&a,0,1,FALSE,TRUE};
    slots[2*n] = slots[0];
    slots[n].fresh = TRUE; // unbound
    vgpuAv1SubmitDraw(&d);
    require(!flushes && !traceCount);
    slots[n+4] = slots[0];
    slots[2*n-1] = {&b,0,1,FALSE,TRUE};
    expectedReader = 10;
    setting = active ? L"0" : L"1"; // policy is immutable after first use
    vgpuAv1SubmitDraw(&d);
    vgpuAv1SubmitDraw(&d);
    require(flushes == active && traceCount == int(trace));
    require(slots[0].fresh && slots[2*n].fresh);
    slots[n+4].fresh = TRUE;
    expectedReader = 9;
    vgpuAv1SubmitDraw(&d);
    require(configReads == 1 && flushes == 2*active && traceCount == 2*int(trace));
    require(!trace || traceMode == active);
    return EXIT_SUCCESS;
}
