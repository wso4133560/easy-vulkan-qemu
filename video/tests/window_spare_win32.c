/* Production slot logic on a real Windows thread pool, without a graphics
 * device. Hold creation on an event so every pending path is deterministic. */
#define _WIN32_WINNT 0x0a00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed line %d\n", __LINE__); exit(1); } } while (0)
typedef struct { ID3D11Device1 *pDev1; void *volatile WindowSpare; } test_device, *PTRITON_DEVICE;
static HANDLE proceed, entered;
static LONG live, fail_next, creates;
static BOOL pair = TRUE, hint, dual;
static D3D11_RECT scissor;
static D3D11_VIEWPORT viewport;
#define ID3D11DeviceContext1_RSGetScissorRects(ctx,n,r) do { *(r) = scissor; } while (0)
#define ID3D11DeviceContext1_RSGetViewports(ctx,n,v) do { *(v) = viewport; } while (0)
static UINT flags;
static HRESULT create_mock(ID3D11Device1 *dev, const D3D11_TEXTURE2D_DESC *d,
                           const void *initial, ID3D11Texture2D **result)
{
    CHECK(dev && !initial);
    InterlockedIncrement(&creates);
    CHECK(ReleaseSemaphore(entered, 1, NULL));
    CHECK(WaitForSingleObject(proceed, 5000) == WAIT_OBJECT_0);
    if (InterlockedExchange(&fail_next, 0)) return E_OUTOFMEMORY;
    D3D11_TEXTURE2D_DESC *copy = malloc(sizeof(*copy));
    CHECK(copy);
    *copy = *d;
    *result = (ID3D11Texture2D *)copy;
    InterlockedIncrement(&live);
    return S_OK;
}
static void release_mock(ID3D11Texture2D *image)
{
    CHECK(image && InterlockedDecrement(&live) >= 0);
    free(image);
}
#define ID3D11Device1_GetCreationFlags(dev) (flags)
#define ID3D11Device1_CreateTexture2D create_mock
#define ID3D11Texture2D_Release release_mock
#define vgpuAv1TraceBegin() 0
#define vgpuAv1TraceEnd(t,k,s,q,v,i,a) do { (void)(t); (void)(s); } while (0)
static UINT vgpuAv1TraceId(void) { return 1; }
#include "../guest/triton/window_spare.inc"
static BOOL prefetch, layout_fail;
BOOL vgpuWindowDeferEnabled(void) { return prefetch; }
BOOL vgpuWindowLayoutEnabled(void) { return prefetch; }
BOOL vgpuWindowPrepareLayout(void *tex, struct evq_window_layout *layout)
{
    layout->owner = tex;
    layout->pitch = 8192;
    layout->offset = 64;
    return !layout_fail;
}
static ID3D11Texture2D *take_plain(struct window_spare *s, const D3D11_TEXTURE2D_DESC *d)
{
    struct evq_window_layout empty;
    ID3D11Texture2D *tex = spare_take(s,d,&empty);
    CHECK(!empty.owner && !empty.pitch);
    return tex;
}

BOOL vgpuWindowHintEnabled(void) { return hint; }
BOOL vgpuWindowDualEnabled(void) { return dual; }
BOOL vgpuWindowPairEnabled(void) { return pair; }
static BOOL prepare_test;
BOOL vgpuWindowSpareEnabled(void) { return !prepare_test; }
static void drain(struct window_spare *s)
{
    for (unsigned i=0; i<s->count; ++i) WaitForThreadpoolWorkCallbacks(s->slot[i].work, FALSE);
}
static void take(struct window_spare *s, const D3D11_TEXTURE2D_DESC *d)
{
    ID3D11Texture2D *image = take_plain(s, d);
    CHECK(image && !memcmp(image, d, sizeof(*d)));
    release_mock(image);
}
int main(void)
{
    proceed = CreateEventW(NULL, TRUE, FALSE, NULL);
    entered = CreateSemaphoreW(NULL, 0, 64, NULL);
    CHECK(proceed && entered);
    test_device dev = {0};
    dev.pDev1 = (ID3D11Device1 *)&dev;
    D3D11_TEXTURE2D_DESC a = {0};
    a.Width = 1024; a.Height = 736; a.ArraySize = a.MipLevels = a.SampleDesc.Count = 1;
    a.MiscFlags = D3D11_RESOURCE_MISC_SHARED; a.BindFlags = D3D11_BIND_RENDER_TARGET;
    a.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D11_TEXTURE2D_DESC b = a, c = a;
    b.Width = 960; b.Height = 540;
    c.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    flags = D3D11_CREATE_DEVICE_SINGLETHREADED;
    CHECK(!spare_for(&dev,&a)); flags = 0;
    struct window_spare *s = spare_for(&dev,&a);
    CHECK(s && s->count == 2 && s == spare_for(&dev,&b));
    CHECK(!take_plain(s,&a));
    CHECK(WaitForSingleObject(entered, 5000)==WAIT_OBJECT_0);
    CHECK(!take_plain(s,&a)); /* exact pending */
    CHECK(!take_plain(s,&b));
    CHECK(!take_plain(s,&c)); /* both busy */
    SetEvent(proceed);
    drain(s);
    CHECK(creates==2 && live==2);
    take(s,&b);
    CHECK(!take_plain(s,&c)); /* same extent, different bind flags */
    drain(s);
    take(s,&a);
    take(s,&c);
    CHECK(creates==3 && !live);
    fail_next = 1;
    CHECK(!take_plain(s,&a)); drain(s);
    CHECK(!live && creates==4);
    CHECK(!take_plain(s,&a)); drain(s);
    take(s,&a);
    CHECK(!take_plain(s,&a)); drain(s);
    CHECK(!take_plain(s,&b)); drain(s);
    CHECK(!take_plain(s,&c)); drain(s);
    CHECK(live==2);
    vgpuWindowSpareDestroy(&dev);
    CHECK(!dev.WindowSpare && !live);
    pair = FALSE;
    s = spare_for(&dev,&a);
    CHECK(s && s->count==1);
    CHECK(!take_plain(s,&a)); drain(s);
    CHECK(!live);
    spare_schedule(s,&a); drain(s);
    CHECK(!take_plain(s,&b)); spare_schedule(s,&b); drain(s);
    take(s,&a);
    vgpuWindowSpareDestroy(&dev);
    CHECK(!dev.WindowSpare && !live);
    pair = hint = TRUE;
    for (int mode=0; mode<2; ++mode) {
        scissor = (D3D11_RECT){0};
        viewport = (D3D11_VIEWPORT){0};
        s = spare_for(&dev,&a);
        CHECK(s && s->hint);
        CHECK(!take_plain(s,&a));
        scissor = (D3D11_RECT){0,0,500,500};
        vgpuWindowVideoHint(&dev,1280,720);
        CHECK(!s->submitted && !live);
        if (!mode) scissor = (D3D11_RECT){20,40,980,580};
        else { viewport.Width = 960; viewport.Height = 540; }
        vgpuWindowVideoHint(&dev,1280,720);
        drain(s);
        CHECK(s->submitted && live==2);
        CHECK(!take_plain(s,&c)); /* wrong flags cannot take either */
        take(s,&b); take(s,&b);
        vgpuWindowVideoHint(&dev,1280,720);
        drain(s);
        CHECK(!live && !take_plain(s,&b));
        vgpuWindowSpareDestroy(&dev);
    }
    pair = hint = FALSE;
    dual = TRUE;
    s = spare_for(&dev,&a);
    CHECK(s && s->dual && s->count == 2);
    LONG baseline = creates;
    ResetEvent(proceed);
    CHECK(!take_plain(s,&a) && creates == baseline);
    spare_prime(s,&a); spare_prime(s,&a);
    spare_prime(s,&b); spare_prime(s,&c);
    CHECK(!take_plain(s,&a) && !take_plain(s,&b));
    SetEvent(proceed); drain(s);
    CHECK(creates == baseline + 2 && live == 2);
    spare_prime(s,&a); drain(s);
    CHECK(creates == baseline + 2 && !take_plain(s,&c));
    take(s,&b); spare_prime(s,&b); drain(s);
    take(s,&a); take(s,&b);
    CHECK(!live && creates == baseline + 3);
    fail_next = 1; spare_prime(s,&c); drain(s);
    CHECK(!live && !take_plain(s,&c));
    spare_prime(s,&c); drain(s);
    spare_prime(s,&a); drain(s);
    spare_prime(s,&b); drain(s);
    CHECK(live == 2 && !take_plain(s,&c));
    take(s,&a); take(s,&b);
    spare_prime(s,&a);
    vgpuWindowSpareDestroy(&dev);
    CHECK(!dev.WindowSpare && !live);
    prefetch = TRUE;
    s = spare_for(&dev,&a);
    CHECK(s && s->defer && s->prefetch);
    struct evq_window_layout result;
    spare_prime(s,&a); drain(s);
    ID3D11Texture2D *fresh = spare_take(s,&a,&result);
    CHECK(fresh && evq_layout_matches(&result,fresh) && !evq_layout_matches(&result,&dev));
    CHECK(result.pitch == 8192 && result.offset == 64);
    CHECK(!spare_take(s,&a,&result) && !result.owner);
    release_mock(fresh);
    layout_fail = TRUE;
    spare_prime(s,&b); drain(s);
    take(s,&b); /* an invalid layout must not poison the texture or a future hit */
    vgpuWindowSpareDestroy(&dev);
    CHECK(!live);
    pair = hint = dual = prefetch = FALSE;
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN","off"));
    prepare_test = TRUE;
    evq_prepare_size disabled = {0};
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_PREPARE","off"));
    CHECK(spare_configure(NULL,&disabled,NULL) && !disabled.width && !disabled.height);
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_PREPARE","960x540"));
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_BLT","gpu-wait"));
    CHECK(spare_configure(NULL,&disabled,NULL) && !disabled.width);
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_BLT","gpu-sync"));
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_RECYCLE","1"));
    CHECK(spare_configure(NULL,&disabled,NULL) && !disabled.width);
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_RECYCLE","0"));
    CHECK(spare_configure(NULL,&disabled,NULL) && disabled.width==960 && disabled.height==540);
    flags = D3D11_CREATE_DEVICE_SINGLETHREADED;
    CHECK(!spare_for(&dev,&a) && !dev.WindowSpare);
    flags = 0;
    c = b; c.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    CHECK(!spare_for(&dev,&c) && !dev.WindowSpare);
    c = b; c.MipLevels = 2;
    CHECK(!spare_for(&dev,&c) && !dev.WindowSpare);
    evq_prepare_size size;
    const char *bad[] = {NULL, "", "off", "0x540", "0960x540", "960X540", "960x",
                         "960x540 ", "960x540x2", "8193x256", "1920x1200", "1x1"};
    for (unsigned i=0; i<sizeof(bad)/sizeof(bad[0]); ++i)
        CHECK(!evq_prepare_extent(bad[i], &size) && !size.width && !size.height);
    CHECK(evq_prepare_extent("960x540", &size) && size.width==960 && size.height==540);
    CHECK(evq_prepared_slot(3, 1, 2)==0 && evq_prepared_slot(3, 2, 1)==1);
    CHECK(evq_prepared_slot(3, 0, 3)<0 && evq_prepared_slot(1, 2, 1)<0);
    CHECK(!evq_prepare_expired(100,1099) && evq_prepare_expired(100,1100));
    baseline = creates;
    ResetEvent(proceed);
    s = spare_for(&dev,&a);
    CHECK(s && s->extent.width==960 && s->count==2 && !s->dual);
    CHECK(!take_plain(s,&a));
    vgpuWindowVideoHint(&dev,640,480);
    CHECK(!s->submitted);
    vgpuWindowVideoHint(&dev,1280,720);
    vgpuWindowVideoHint(&dev,1280,720);
    CHECK(s->submitted && !take_plain(s,&b));
    SetEvent(proceed); drain(s);
    CHECK(live==2 && creates==baseline+2);
    c = b; c.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    CHECK(!take_plain(s,&c) && live==2);
    test_device other = {0};
    other.pDev1 = (ID3D11Device1 *)&other;
    CHECK(!take_plain(spare_for(&other,&b),&b) && live==2);
    vgpuWindowSpareDestroy(&other);
    take(s,&b); take(s,&b);
    vgpuWindowVideoHint(&dev,1280,720); drain(s);
    CHECK(!take_plain(s,&b) && creates==baseline+2 && !live);
    vgpuWindowSpareDestroy(&dev);
    fail_next = 1;
    s = spare_for(&dev,&a); CHECK(!take_plain(s,&a));
    vgpuWindowVideoHint(&dev,1280,720); drain(s);
    CHECK(live==1);
    take(s,&b);
    CHECK(!take_plain(s,&b) && !live);
    vgpuWindowSpareDestroy(&dev);
    for (unsigned pending=0;pending<2;++pending) {
        s = spare_for(&dev,&a); CHECK(!take_plain(s,&a));
        if (pending) ResetEvent(proceed);
        vgpuWindowVideoHint(&dev,1280,720);
        if (!pending) { drain(s); CHECK(live==2); }
        s->first_hint = GetTickCount64()-1001;
        CHECK(!take_plain(s,&b) && s->expired);
        SetEvent(proceed); drain(s);
        CHECK(!live && !take_plain(s,&b));
        vgpuWindowSpareDestroy(&dev);
    }
    s = spare_for(&dev,&a); CHECK(!take_plain(s,&a));
    vgpuWindowVideoHint(&dev,1280,720);
    vgpuWindowSpareDestroy(&dev);
    CHECK(!live && !dev.WindowSpare);
    puts("Window preparation PASS (pair, pending, mismatch, partial failure, expiry, device isolation, teardown)");
    /* Preserve the two independent video slots, and consume the optional
     * main-window image at most once. Do not block on an unfinished slot. */
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN_LAYOUT","0"));
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN","1024x736"));
    c = a; c.Height = 720;
    baseline = creates;
    ResetEvent(proceed);
    s = spare_for(&dev,&c);
    CHECK(s && s->count==3 && !take_plain(s,&c));
    vgpuWindowVideoHint(&dev,1280,720);
    CHECK(!take_plain(s,&a) && !take_plain(s,&b));
    SetEvent(proceed); drain(s);
    CHECK(creates==baseline+3 && live==3 && !take_plain(s,&c));
    D3D11_TEXTURE2D_DESC wrong = a;
    wrong.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    CHECK(!take_plain(s,&wrong) && live==3);
    take(s,&a); take(s,&b); take(s,&b);
    CHECK(!take_plain(s,&a));
    vgpuWindowVideoHint(&dev,1280,720); drain(s);
    CHECK(!live && creates==baseline+3);
    vgpuWindowSpareDestroy(&dev);
    s=spare_for(&dev,&c); CHECK(!take_plain(s,&c));
    vgpuWindowVideoHint(&dev,1280,720); drain(s);
    take(s,&b); take(s,&b); CHECK(live==1);
    s->first_hint=GetTickCount64()-1000;
    CHECK(!take_plain(s,&a) && !live);
    vgpuWindowSpareDestroy(&dev);
    /* Only the optional third entry may carry its private row layout. */
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN_LAYOUT","1"));
    for (unsigned scenario=0; scenario<4; ++scenario) {
        layout_fail = scenario==1;
        s=spare_for(&dev,&c); CHECK(s && !take_plain(s,&c));
        vgpuWindowVideoHint(&dev,1280,720);
        drain(s);
        take(s,&b); take(s,&b);
        CHECK(!take_plain(s,&wrong) && live==1);
        if (scenario==2) s->slot[2].layout.owner=&dev;
        if (scenario==3) s->slot[2].layout.pitch=0;
        struct evq_window_layout acquired={0};
        ID3D11Texture2D *texture=spare_take(s,&a,&acquired);
        CHECK(texture && !s->slot[2].layout.owner && live==1);
        if (!scenario) {
            CHECK(evq_layout_matches(&acquired,texture));
            CHECK(acquired.pitch==8192 && acquired.offset==64);
            CHECK(!evq_layout_matches(&acquired,&dev));
        } else {
            CHECK(!acquired.owner && !acquired.pitch);
        }
        release_mock(texture);
        CHECK(!take_plain(s,&a) && !live);
        vgpuWindowSpareDestroy(&dev);
    }
    layout_fail=FALSE;
    s=spare_for(&dev,&c); CHECK(!take_plain(s,&c));
    vgpuWindowVideoHint(&dev,1280,720); drain(s);
    s->first_hint=GetTickCount64()-1000;
    CHECK(!take_plain(s,&a) && !live && !s->slot[2].layout.owner);
    vgpuWindowSpareDestroy(&dev);
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN_LAYOUT","10"));
    s=spare_for(&dev,&c); CHECK(!take_plain(s,&c));
    vgpuWindowVideoHint(&dev,1280,720); drain(s);
    take(s,&a); take(s,&b); take(s,&b);
    vgpuWindowSpareDestroy(&dev);
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN_LAYOUT","0"));
    puts("Prepared main layout PASS (owner, pitch, failure, expiry, exact opt-in)");
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN","960x540"));
    s=spare_for(&dev,&a); CHECK(s && s->count==2);
    vgpuWindowSpareDestroy(&dev);
    CHECK(SetEnvironmentVariableA("EVQ_WINDOW_MAIN","off"));
    puts("Main window PASS (bounded, pending, exact, expired, no refill)");
    CloseHandle(entered); CloseHandle(proceed);
    puts("Windows pool PASS: pending, exact descriptor, two sizes, failure/retry, eviction, teardown, single slot, scissor and viewport hints");
    return 0;
}
