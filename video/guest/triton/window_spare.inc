/* Included by tritonResource.c. These are fresh, unpublished textures.
 * No worker touches a decoder layer, immediate context or KMD callback.
 * After a hit the texture belongs exclusively to the new DDI resource. */
#include "window_blt.h"
#include "window_prepare.h"
#include "window_layout.h"
BOOL vgpuWindowDeferEnabled(void);
BOOL vgpuWindowLayoutEnabled(void);
BOOL vgpuWindowSpareEnabled(void);
BOOL vgpuWindowPairEnabled(void);
BOOL vgpuWindowHintEnabled(void);
BOOL vgpuWindowDualEnabled(void);

struct window_spare;
struct spare_slot {
    struct window_spare *owner;
    PTP_WORK work;
    D3D11_TEXTURE2D_DESC desc;
    BOOL pending;
    ID3D11Texture2D *ready;
    struct evq_window_layout layout;
};
struct window_spare {
    SRWLOCK lock;
    ID3D11Device1 *device;
    unsigned count, next;
    BOOL hint, dual, defer, prefetch;
    LONG probes, submitted;
    evq_prepare_size extent, main_size;
    ULONGLONG first_hint;
    BOOL expired, main_layout;
    D3D11_TEXTURE2D_DESC outer;
    struct spare_slot slot[3];
};

/* An opt-in on the existing GPU path. Do not stack speculative policies. */
static BOOL CALLBACK spare_configure(PINIT_ONCE once, PVOID param, PVOID *context)
{
    (void)once;
    (void)context;
    char size[16], mode[16], recycle[4];
    DWORD n = GetEnvironmentVariableA("EVQ_WINDOW_PREPARE", size, sizeof(size));
    if (!n || n >= sizeof(size)) return TRUE;
    n = GetEnvironmentVariableA("EVQ_WINDOW_BLT", mode, sizeof(mode));
    if (!n || n >= sizeof(mode) || strcmp(mode, "gpu-sync")) return TRUE;
    n = GetEnvironmentVariableA("EVQ_WINDOW_RECYCLE", recycle, sizeof(recycle));
    if (n && (n >= sizeof(recycle) || strcmp(recycle, "0"))) return TRUE;
    evq_prepare_extent(size, (evq_prepare_size *)param);
    return TRUE;
}

static const evq_prepare_size *spare_extent(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static evq_prepare_size size;
    return InitOnceExecuteOnce(&once, spare_configure, &size, NULL) && size.width ? &size : NULL;
}

/* The callback never mutates the DDI resource or touches its immediate
 * context. Invalidate abandoned predictions on access, even if a texture
 * is still in flight. Release COM objects outside the pool lock. */
static void spare_expire(struct window_spare *s)
{
    ID3D11Texture2D *retired[3] = {0};
    AcquireSRWLockExclusive(&s->lock);
    if (s->submitted && !s->expired && evq_prepare_expired(s->first_hint, GetTickCount64())) {
        s->expired = TRUE;
        for (unsigned i = 0; i < s->count; ++i) {
            retired[i] = s->slot[i].ready;
            s->slot[i].layout = (struct evq_window_layout){0};
            s->slot[i].ready = NULL;
        }
        InterlockedExchange(&s->probes, 12);
    }
    ReleaseSRWLockExclusive(&s->lock);
    for (unsigned i = 0; i < s->count; ++i)
        if (retired[i]) ID3D11Texture2D_Release(retired[i]);
}

static void CALLBACK spare_prepare(PTP_CALLBACK_INSTANCE instance, PVOID arg, PTP_WORK work)
{
    (void)instance;
    (void)work;
    struct spare_slot *c = arg;
    struct window_spare *s = c->owner;
    ID3D11Texture2D *image = NULL;
    /* A pending slot is immutable until this worker publishes or fails. */
    UINT64 start = vgpuAv1TraceBegin();
    HRESULT hr = ID3D11Device1_CreateTexture2D(s->device, &c->desc, NULL, &image);
    vgpuAv1TraceEnd(start, 44, SUCCEEDED(hr) && image, (UINT)(c - s->slot), c->desc.Format,
                    c->desc.Width, c->desc.Height);
    struct evq_window_layout layout = {0};
    /* Only the unpublished image is queried. No pool lock is held
     * across a driver call. Keep the two video slots unchanged. */
    BOOL main_query = s->main_layout && c == &s->slot[2];
    if (SUCCEEDED(hr) && image && (s->prefetch || main_query)) {
        const UINT64 t = vgpuAv1TraceBegin();
        const BOOL valid = vgpuWindowPrepareLayout(image, &layout);
        if (!valid) layout = (struct evq_window_layout){0};
        if (t) {
            layout.work_id = vgpuAv1TraceId();
            vgpuAv1TraceEnd(t, 143, valid, layout.work_id, 0, c->desc.Width, c->desc.Height);
        }
    }
    AcquireSRWLockExclusive(&s->lock);
    if (SUCCEEDED(hr) && !s->expired) {
        c->ready = image;
        image = NULL;
    }
    c->layout = c->ready ? layout : (struct evq_window_layout){0};
    c->pending = FALSE;
    ReleaseSRWLockExclusive(&s->lock);
    if (image) ID3D11Texture2D_Release(image);
}

static void spare_destroy(struct window_spare *s)
{
    if (!s) return;
    for (unsigned i=0; i<s->count; ++i) {
        struct spare_slot *c = &s->slot[i];
        if (c->work) {
            WaitForThreadpoolWorkCallbacks(c->work, TRUE);
            CloseThreadpoolWork(c->work);
        }
        if (c->ready) ID3D11Texture2D_Release(c->ready);
    }
    HeapFree(GetProcessHeap(), 0, s);
}

static struct window_spare *spare_for(PTRITON_DEVICE dev, const D3D11_TEXTURE2D_DESC *d)
{
    BOOL existing_policy = vgpuWindowSpareEnabled();
    const evq_prepare_size *extent = existing_policy ? NULL : spare_extent();
    if ((!existing_policy && !extent) || !evq_spare_size(d->Width, d->Height) ||
        d->MipLevels != 1 || d->ArraySize != 1 || d->SampleDesc.Count != 1 ||
        d->SampleDesc.Quality || d->Usage != D3D11_USAGE_DEFAULT || d->CPUAccessFlags ||
        d->MiscFlags != D3D11_RESOURCE_MISC_SHARED ||
        (d->Format != DXGI_FORMAT_B8G8R8A8_UNORM && d->Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
        (ID3D11Device1_GetCreationFlags(dev->pDev1) & D3D11_CREATE_DEVICE_SINGLETHREADED))
        return NULL;
    struct window_spare *s = InterlockedCompareExchangePointer(&dev->WindowSpare, NULL, NULL);
    if (s) return s;
    s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s) return NULL;
    InitializeSRWLock(&s->lock);
    s->device = dev->pDev1;
    if (extent) s->extent = *extent;
    s->hint = extent || vgpuWindowHintEnabled();
    s->dual = vgpuWindowDualEnabled();
    s->defer = s->dual && vgpuWindowDeferEnabled();
    s->prefetch = s->defer && vgpuWindowLayoutEnabled();
    s->count = (extent || s->dual || vgpuWindowPairEnabled()) ? 2 : 1;
    /* A controlled player may know its upcoming outer surface too.
     * Only the first one is prepared. Never fill the later chain. */
    if (extent) {
        char value[16];
        DWORD n = GetEnvironmentVariableA("EVQ_WINDOW_MAIN", value, sizeof(value));
        if (n && n < sizeof(value) && evq_prepare_extent(value, &s->main_size) &&
            s->main_size.width >= extent->width && s->main_size.height >= extent->height &&
            (s->main_size.width != extent->width || s->main_size.height != extent->height)) {
            s->count = 3;
            n = GetEnvironmentVariableA("EVQ_WINDOW_MAIN_LAYOUT", value, sizeof(value));
            s->main_layout = n == 1 && value[0] == '1';
        }
    }
    for (unsigned i=0; i<s->count; ++i) {
        s->slot[i].owner = s;
        s->slot[i].work = CreateThreadpoolWork(spare_prepare, &s->slot[i], NULL);
        if (!s->slot[i].work) {
            if (i == 2) {
                s->count = 2;
                s->main_layout = FALSE;
                break;
            }
            spare_destroy(s);
            return NULL;
        }
    }
    struct window_spare *existing = InterlockedCompareExchangePointer(&dev->WindowSpare, s, NULL);
    if (!existing) return s;
    spare_destroy(s);
    return existing;
}

static ID3D11Texture2D *spare_take(struct window_spare *s, const D3D11_TEXTURE2D_DESC *d,
                                   struct evq_window_layout *out)
{
    *out = (struct evq_window_layout){0};
    UINT64 start = vgpuAv1TraceBegin();
    ID3D11Texture2D *image = NULL, *old = NULL;
    struct spare_slot *launch = NULL;
    unsigned matches=0, pending=0, ready=0, index=0;
    if (s->extent.width) spare_expire(s);
    AcquireSRWLockExclusive(&s->lock);
    for (unsigned i=0; i<s->count; ++i) {
        struct spare_slot *c = &s->slot[i];
        if (c->pending) pending |= 1u << i;
        if (c->ready) ready |= 1u << i;
        if (!memcmp(&c->desc, d, sizeof(*d))) matches |= 1u << i;
    }
    if (s->hint && d->Width * d->Height > s->outer.Width * s->outer.Height)
        s->outer = *d;
    if (s->extent.width) {
        int hit = evq_prepared_slot(matches, ready, pending);
        if (hit >= 0 && !s->expired) {
            index = (unsigned)hit;
            image = s->slot[index].ready;
            s->slot[index].ready = NULL;
            /* Never infer pitch from another resource with the same extent.
             * A layout miss preserves the texture hit and synchronous query. */
            if (index == 2 && s->main_layout &&
                evq_layout_matches(&s->slot[index].layout, image))
                *out = s->slot[index].layout;
            s->slot[index].layout = (struct evq_window_layout){0};
            if (!(pending | (ready & ~(1u << index))))
                InterlockedExchange(&s->probes, 12);
        }
    } else if (s->dual) {
        /* A hit transfers the only reference. Do not race the foreground
         * miss with a speculative allocation. Prime only after success. */
        if (matches & ready) {
            index = (matches & ready & 1u) ? 0u : 1u;
            image = s->slot[index].ready;
            s->slot[index].ready = NULL;
            *out = s->slot[index].layout;
            s->slot[index].layout = (struct evq_window_layout){0};
            s->next = index ^ 1u;
        }
    } else if (s->count == 2) {
        /* Start the twin BEFORE the foreground texture is created or
         * registered. A hit consumes it, without automatically requesting
         * a third member of a two-buffer swap chain. */
        evq_pair_plan plan = evq_pair_choose(matches, pending, ready, s->next);
        index = plan.slot;
        struct spare_slot *c = &s->slot[index];
        if (plan.op == EVQ_PAIR_PREPARE && !s->hint) {
            old = c->ready;
            c->ready = NULL;
            c->pending = TRUE;
            c->desc = *d;
            s->next = index ^ 1u;
            launch = c;
        } else if (plan.op == EVQ_PAIR_TAKE) {
            image = c->ready;
            c->ready = NULL;
        }
    } else if (matches & ready) {
        image = s->slot[0].ready;
        s->slot[0].ready = NULL;
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (old) ID3D11Texture2D_Release(old);
    if (launch) SubmitThreadpoolWork(launch->work);
    if (start && s->extent.width)
        vgpuAv1TraceEnd(start, 56, 4, d->BindFlags, d->Format, d->Width, d->Height);
    BOOL busy = s->count >= 2 ? !!(pending & matches) : !!pending;
    vgpuAv1TraceEnd(start, image ? 45 : 46, busy, index, d->Format, d->Width, d->Height);
    return image;
}

/* Keep one unregistered successor for each of two distinct descriptors.
 * The caller chooses between priming on allocation and after registration.
 * Do not wait on a preparation during a miss. Pending/ready exact matches always suppress new
 * work. Never hand out an allocation which has been registered with WDDM. */
static void spare_prime(struct window_spare *s, const D3D11_TEXTURE2D_DESC *d)
{
    if (!s || !s->dual) return;
    ID3D11Texture2D *old = NULL;
    AcquireSRWLockExclusive(&s->lock);
    unsigned pending = 0, ready = 0, matches = 0;
    for (unsigned i = 0; i < s->count; ++i) {
        struct spare_slot *c = &s->slot[i];
        if (c->pending) pending |= 1u << i;
        if (c->ready) ready |= 1u << i;
        if (!memcmp(&c->desc, d, sizeof(*d))) matches |= 1u << i;
    }
    if (!(matches & (pending | ready))) {
        evq_pair_plan p = evq_pair_choose(matches, pending, ready, s->next);
        if (p.op == EVQ_PAIR_PREPARE) {
            struct spare_slot *c = &s->slot[p.slot];
            old = c->ready;
            c->ready = NULL;
            c->layout = (struct evq_window_layout){0};
            c->desc = *d;
            c->pending = TRUE;
            s->next = p.slot ^ 1u;
            SubmitThreadpoolWork(c->work);
        }
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (old) ID3D11Texture2D_Release(old);
}

/* Preserve the original one-slot experiment for comparison. */
static void spare_schedule(struct window_spare *s, const D3D11_TEXTURE2D_DESC *d)
{
    if (s->count != 1) return;
    ID3D11Texture2D *old = NULL;
    struct spare_slot *c = &s->slot[0];
    AcquireSRWLockExclusive(&s->lock);
    if (evq_spare_replace(c->pending, !!c->ready,
                          c->desc.Width*c->desc.Height, d->Width*d->Height)) {
        old = c->ready;
        c->ready = NULL;
        c->pending = TRUE;
        c->desc = *d;
        SubmitThreadpoolWork(c->work);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (old) ID3D11Texture2D_Release(old);
}

void vgpuWindowSpareDestroy(PTRITON_DEVICE dev)
{
    spare_destroy(InterlockedExchangePointer(&dev->WindowSpare, NULL));
}

/* At the first compatible NV12 sample the outer window already gives us
 * a complete descriptor. Only the physical video extent is supplied by
 * the application. A later miss uses the normal synchronous creation. */
static void spare_video_pair(struct window_spare *s, UINT fw, UINT fh)
{
    UINT64 start = vgpuAv1TraceBegin();
    AcquireSRWLockExclusive(&s->lock);
    if (s->submitted) {
        ReleaseSRWLockExclusive(&s->lock);
        spare_expire(s);
        return;
    }
    D3D11_TEXTURE2D_DESC d = s->outer;
    if (!evq_video_extent(s->extent.width, s->extent.height, fw, fh, d.Width, d.Height)) {
        InterlockedIncrement(&s->probes);
        ReleaseSRWLockExclusive(&s->lock);
        return;
    }
    d.Width = s->extent.width;
    d.Height = s->extent.height;
    s->submitted = 1;
    s->first_hint = GetTickCount64();
    for (unsigned i = 0; i < s->count; ++i) {
        if (i == 2) {
            d.Width = s->main_size.width;
            d.Height = s->main_size.height;
        }
        s->slot[i].desc = d;
        s->slot[i].pending = TRUE;
        SubmitThreadpoolWork(s->slot[i].work);
    }
    ReleaseSRWLockExclusive(&s->lock);
    vgpuAv1TraceEnd(start, 56, 3, d.BindFlags, d.Format, s->extent.width, s->extent.height);
    if (s->count == 3)
        vgpuAv1TraceEnd(start, 56, 5, d.BindFlags, d.Format, d.Width, d.Height);
}

/* Observe the existing rendering geometry while the application still
 * samples NV12. Never guess a fixed page scale or query the desktop.
 * Only the caller reads the state; workers build fresh textures. */
void vgpuWindowVideoHint(PTRITON_DEVICE dev, UINT frameW, UINT frameH)
{
    struct window_spare *s = InterlockedCompareExchangePointer(&dev->WindowSpare, NULL, NULL);
    if (!s || !s->hint || InterlockedCompareExchange(&s->probes, 0, 0) >= 12) return;
    if (s->extent.width) {
        spare_video_pair(s, frameW, frameH);
        return;
    }
    D3D11_TEXTURE2D_DESC d;
    AcquireSRWLockShared(&s->lock);
    d = s->outer;
    ReleaseSRWLockShared(&s->lock);
    if (!d.Width || InterlockedIncrement(&s->probes) > 12) return;

    UINT64 start = vgpuAv1TraceBegin();
    UINT n = 1, w = 0, h = 0, origin = 0;
    D3D11_RECT r = {0};
    ID3D11DeviceContext1_RSGetScissorRects(dev->pCtx1, &n, &r);
    if (n == 1 && r.left >= 0 && r.top >= 0 && r.right > r.left && r.bottom > r.top) {
        w = (UINT)(r.right - r.left);
        h = (UINT)(r.bottom - r.top);
        if (evq_video_extent(w, h, frameW, frameH, d.Width, d.Height)) origin = 1;
    }
    if (!origin) {
        D3D11_VIEWPORT vp = {0};
        n = 1;
        ID3D11DeviceContext1_RSGetViewports(dev->pCtx1, &n, &vp);
        if (n == 1 && vp.Width > 0 && vp.Width <= d.Width && vp.Height > 0 && vp.Height <= d.Height) {
            w = (UINT)(vp.Width + 0.5f);
            h = (UINT)(vp.Height + 0.5f);
            if (evq_video_extent(w, h, frameW, frameH, d.Width, d.Height)) origin = 2;
        }
    }
    vgpuAv1TraceEnd(start, 56, origin, 0, d.Format, w, h);
    if (!origin || InterlockedCompareExchange(&s->submitted, 1, 0)) return;
    InterlockedExchange(&s->probes, 12);
    d.Width = w;
    d.Height = h;
    AcquireSRWLockExclusive(&s->lock);
    for (unsigned i = 0; i < s->count; ++i) {
        struct spare_slot *c = &s->slot[i];
        c->desc = d;
        c->pending = TRUE;
        SubmitThreadpoolWork(c->work);
    }
    ReleaseSRWLockExclusive(&s->lock);
}
