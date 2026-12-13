/* Laboratory-only 720p AV1 texture pool. Included by tritonResource.c. */
LONG vgpuPoolOldAlias(ULONGLONG cookie);

#define NV12_POOL_SIZE 14
#define NV12_TRACE_SIZE 4096
#define NV12_PENDING_STATUS ((LONG)0xc0000022)
#define NV12_RETIRED_STATUS ((LONG)0xc000000d)

struct nv12_entry {
    PTRITON_RESOURCE owner; /* only while the outer resource is live */
    ID3D11Resource *image; /* owned only while owner is NULL */
    ID3D11Query *retired;
    ULONGLONG cookie;
};

struct nv12_pool {
    PTRITON_DEVICE device;
    struct nv12_pool *next;
    ID3D11Texture2D *zero;
    struct nv12_entry entries[NV12_POOL_SIZE];
};

struct nv12_event {
    ULONGLONG qpc, device, inner, resource, cookie;
    LONG op, status;
};

struct nv12_log {
    ULONG magic;
    volatile LONG count;
    struct nv12_event events[NV12_TRACE_SIZE];
};

__declspec(dllexport) struct nv12_log vgpu_nv12_pool_trace = {0x49324c50};
static SRWLOCK nv12_lock = SRWLOCK_INIT;
static struct nv12_pool *nv12_pools;
static const BYTE nv12_black[1280u * 720u * 3u / 2u];

/* The trace is consumed after both decoder sessions and before Edge exits. */
static void nv12_record(PTRITON_DEVICE d, PTRITON_RESOURCE r, ULONGLONG cookie, LONG op, LONG status)
{
    LONG i = vgpu_nv12_pool_trace.count;
    if (i >= NV12_TRACE_SIZE) return;
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    vgpu_nv12_pool_trace.events[i] = (struct nv12_event) {
        qpc.QuadPart, (UINT_PTR)d, (UINT_PTR)d->pDev1, (UINT_PTR)r, cookie, op, status
    };
    InterlockedExchange(&vgpu_nv12_pool_trace.count, i + 1);
}

static BOOL nv12_match(const D3D11DDIARG_CREATERESOURCE *a, const D3D11_TEXTURE2D_DESC *d)
{
    return d->Width == 1280 && d->Height == 720 && d->Format == DXGI_FORMAT_NV12 &&
        d->MipLevels == 1 && d->ArraySize == 1 && d->SampleDesc.Count == 1 &&
        d->SampleDesc.Quality == 0 && d->Usage == D3D11_USAGE_DEFAULT &&
        !d->CPUAccessFlags && d->BindFlags == (D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE) &&
        d->MiscFlags == D3D11_RESOURCE_MISC_SHARED && !a->pInitialDataUP &&
        (a->MiscFlags & ~D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT) == D3D10_DDI_RESOURCE_MISC_SHARED;
}

static struct nv12_pool *nv12_find(PTRITON_DEVICE d)
{
    struct nv12_pool *p = nv12_pools;
    while (p && p->device != d) p = p->next;
    return p;
}

static struct nv12_pool *nv12_get(PTRITON_DEVICE d)
{
    struct nv12_pool *p = nv12_find(d);
    if (p) return p;
    p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*p));
    if (p) {
        p->device = d;
        p->next = nv12_pools;
        nv12_pools = p;
    }
    return p;
}

static BOOL nv12_enabled(void)
{
    WCHAR v[2];
    if (GetEnvironmentVariableW(L"VGPU_NV12_POOL", v, ARRAYSIZE(v)) == 1 && v[0] == L'1')
        return TRUE;
    const WCHAR *command = GetCommandLineW();
    return wcsstr(command, L"--type=gpu-process") &&
           (wcsstr(command, L"pool49-rB49B") || wcsstr(command, L"pool49-rB49P"));
}

static BOOL nv12_try(PTRITON_DEVICE pD, PTRITON_RESOURCE r,
                     const D3D11DDIARG_CREATERESOURCE *a, const D3D11_TEXTURE2D_DESC *d)
{
    if (d->Format != DXGI_FORMAT_NV12 || d->Width != 1280 || d->Height != 720)
        return FALSE;
    BOOL enabled = nv12_enabled();
    BOOL matched = nv12_match(a, d);
    AcquireSRWLockExclusive(&nv12_lock);
    LONG status = (enabled ? 1 : 0) | (matched ? 2 : 0) |
        (a->pInitialDataUP ? 4 : 0) | ((LONG)d->Usage << 4) | ((LONG)d->SampleDesc.Count << 8) |
        ((LONG)d->ArraySize << 16) | ((LONG)d->MipLevels << 24);
    nv12_record(pD, r, ((ULONGLONG)a->MiscFlags << 32) | d->BindFlags, 6, status);
    ReleaseSRWLockExclusive(&nv12_lock);
    return enabled && matched;
}

/* Only for the fixed descriptor accepted by nv12_match. Keep the source
 * private to the inner device. Ordered writes and copies use the same immediate
 * context; the template is immutable after initialization. */
static BOOL nv12_clear(struct nv12_pool *p, ID3D11Texture2D *image)
{
    PTRITON_DEVICE d = p->device;
    const D3D11_BOX box = {0, 0, 0, 1280, 720, 1};
    WCHAR mode[2];
    BOOL upload = GetEnvironmentVariableW(L"VGPU_NV12_UPLOAD_ONLY", mode, ARRAYSIZE(mode)) == 1 &&
                  mode[0] == L'1';
    if (!upload && !p->zero) {
        D3D11_TEXTURE2D_DESC desc;
        ID3D11Texture2D_GetDesc(image, &desc);
        desc.MiscFlags = 0;
        ID3D11Texture2D *zero = NULL;
        if (SUCCEEDED(ID3D11Device1_CreateTexture2D(d->pDev1, &desc, NULL, &zero)) && zero) {
            ID3D11DeviceContext1_UpdateSubresource(d->pCtx1, (ID3D11Resource *)zero,
                                                  0, &box, nv12_black, 1280, sizeof(nv12_black));
            p->zero = zero;
        }
    }
    if (!upload && p->zero) {
        ID3D11DeviceContext1_CopyResource(d->pCtx1, (ID3D11Resource *)image, (ID3D11Resource *)p->zero);
        return TRUE;
    }
    ID3D11DeviceContext1_UpdateSubresource(d->pCtx1, (ID3D11Resource *)image, 0, &box,
                                           nv12_black, 1280, sizeof(nv12_black));
    return FALSE;
}

static ID3D11Texture2D *nv12_take(PTRITON_DEVICE d, PTRITON_RESOURCE r)
{
    ID3D11Texture2D *image = NULL;
    AcquireSRWLockExclusive(&nv12_lock);
    struct nv12_pool *p = nv12_get(d);
    LONG reason = 0;
    for (UINT i = 0; p && i < NV12_POOL_SIZE; ++i) {
        struct nv12_entry *e = p->entries + i;
        if (!e->image) continue;
        HRESULT hr = ID3D11DeviceContext1_GetData(d->pCtx1, (ID3D11Asynchronous *)e->retired,
                                                 NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr != S_OK) { reason = hr; continue; }
        LONG status = vgpuPoolOldAlias(e->cookie);
        if (status != NV12_RETIRED_STATUS) { reason = status; continue; }

        image = (ID3D11Texture2D *)e->image;
        e->image = NULL;
        e->owner = r;
        BOOL copied = nv12_clear(p, image);
        nv12_record(d, r, e->cookie, 2, copied);
        break;
    }
    if (!image) nv12_record(d, r, 0, 1, reason);
    ReleaseSRWLockExclusive(&nv12_lock);
    return image;
}

static void nv12_register(PTRITON_DEVICE d, PTRITON_RESOURCE r, ULONGLONG cookie)
{
    AcquireSRWLockExclusive(&nv12_lock);
    struct nv12_pool *p = nv12_find(d);
    struct nv12_entry *free_entry = NULL;
    for (UINT i = 0; p && i < NV12_POOL_SIZE; ++i) {
        struct nv12_entry *e = p->entries + i;
        if (e->owner == r) { free_entry = e; break; }
        if (!free_entry && !e->owner && !e->image) free_entry = e;
    }
    if (free_entry) {
        free_entry->owner = cookie ? r : NULL;
        free_entry->cookie = cookie;
    }
    nv12_record(d, r, cookie, 3, free_entry != NULL);
    ReleaseSRWLockExclusive(&nv12_lock);
}

static void nv12_retire(PTRITON_DEVICE d, PTRITON_RESOURCE r)
{
    AcquireSRWLockExclusive(&nv12_lock);
    struct nv12_pool *p = nv12_find(d);
    for (UINT i = 0; p && i < NV12_POOL_SIZE; ++i) {
        struct nv12_entry *e = p->entries + i;
        if (e->owner != r) continue;
        e->owner = NULL;
        /* Confirm that the cookie identifies the currently live outer alias
         * before deallocation. Without that control, absence later proves
         * nothing. A separate query device is not authorized to map it. */
        LONG status = vgpuPoolOldAlias(e->cookie);
        nv12_record(d, r, e->cookie, 4, status);
        if (status != NV12_PENDING_STATUS || !r->hKMAllocation) break;
        if (!e->retired) {
            const D3D11_QUERY_DESC desc = {D3D11_QUERY_EVENT, 0};
            if (FAILED(ID3D11Device1_CreateQuery(d->pDev1, &desc, &e->retired))) break;
        }
        ID3D11DeviceContext1_End(d->pCtx1, (ID3D11Asynchronous *)e->retired);
        ID3D11DeviceContext1_Flush(d->pCtx1);
        e->image = r->pResource;
        ID3D11Resource_AddRef(e->image);
        nv12_record(d, r, e->cookie, 5, 0);
        break;
    }
    ReleaseSRWLockExclusive(&nv12_lock);
}

void vgpuNv12PoolDestroy(PTRITON_DEVICE d)
{
    AcquireSRWLockExclusive(&nv12_lock);
    struct nv12_pool **link = &nv12_pools;
    while (*link && (*link)->device != d) link = &(*link)->next;
    struct nv12_pool *p = *link;
    if (p) *link = p->next;
    ReleaseSRWLockExclusive(&nv12_lock);
    if (!p) return;
    for (UINT i = 0; i < NV12_POOL_SIZE; ++i) {
        struct nv12_entry *e = p->entries + i;
        if (e->image) ID3D11Resource_Release(e->image);
        if (e->retired) ID3D11Query_Release(e->retired);
    }
    if (p->zero) ID3D11Texture2D_Release(p->zero);
    HeapFree(GetProcessHeap(), 0, p);
}
