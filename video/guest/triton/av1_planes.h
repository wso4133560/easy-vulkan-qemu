#include "plane_storage.h"

/* ANGLE creates R8 and R8G8 views even when the video processor will
 * consume the image. Profile-specific decoder arrays are not mutable.
 * Record the descriptors now. Materialize an ordinary sampled image only
 * if an application actually binds a plane, never for a VP-only read.
 *
 * View creation may run in parallel. The D3D11 immediate context serializes
 * shader binds and decoder publication. The source wrapper and all decoder
 * views hold references so pending asynchronous GPU work keeps its owner. */
typedef struct {
    UINT bound;
    BOOL valid;
} av1_copy_state;

typedef struct {
    ID3D11Texture2D *single;
    av1_copy_state state[2];
} av1_layer;

typedef struct av1_reader {
    LONG refs;
    ID3D11Resource *source;
    ID3D11Texture2D *array;
    UINT layers, width, height, id;
    BOOL packed;
    /* Optional one-shot work, owned by this reader. Only view creation
     * races the first bind. GPU content, views and the immediate context
     * remain exclusive to the submitting thread. */
    SRWLOCK prepare_lock;
    PTP_WORK prepare_work;
    ID3D11Device *prepare_device;
    BOOL prepare_enabled, prepare_submitted;
    av1_layer layers_info[];
} av1_reader;

static HRESULT plane_allocate(ID3D11Device *device, av1_reader *reader, BOOL multi,
                              ID3D11Texture2D **image, UINT first, UINT early)
{
    const D3D11_TEXTURE2D_DESC td = {
        .Width = reader->width, .Height = reader->height, .MipLevels = 1,
        .ArraySize = multi ? reader->layers : 1, .Format = DXGI_FORMAT_NV12,
        .SampleDesc.Count = 1, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE,
    };
    UINT64 start = vgpuAv1TraceBegin();
    HRESULT hr = ID3D11Device_CreateTexture2D(device, &td, NULL, image);
    if (SUCCEEDED(hr)) vgpuAv1TraceEnd(start, 36, early, 0, reader->id, td.ArraySize, first);
    return hr;
}

static void CALLBACK prepare_plane_array(PTP_CALLBACK_INSTANCE instance, PVOID data, PTP_WORK work)
{
    (void)instance;
    (void)work;
    av1_reader *reader = data;
    ID3D11Texture2D *image = NULL;
    if (SUCCEEDED(plane_allocate(reader->prepare_device, reader, TRUE, &image, 0, 2)))
        reader->array = image;
}

/* Descriptor creation may be concurrent. Submit once after a valid plane
 * view exists. A VP-only reader with no such views never allocates an image. */
static void plane_schedule(av1_reader *reader)
{
    AcquireSRWLockExclusive(&reader->prepare_lock);
    if (reader->prepare_work && !reader->prepare_submitted) {
        reader->prepare_submitted = TRUE;
        SubmitThreadpoolWork(reader->prepare_work);
    }
    ReleaseSRWLockExclusive(&reader->prepare_lock);
}

/* The immediate context serializes first use. Close scheduling before
 * joining, then consume the result or use the existing synchronous path.
 * Cancel work that has not started. Never allocate two arrays in parallel. */
static void plane_finish(av1_reader *reader)
{
    AcquireSRWLockExclusive(&reader->prepare_lock);
    PTP_WORK work = reader->prepare_work;
    reader->prepare_work = NULL;
    ReleaseSRWLockExclusive(&reader->prepare_lock);
    if (work) {
        WaitForThreadpoolWorkCallbacks(work, TRUE);
        CloseThreadpoolWork(work);
        ID3D11Device_Release(reader->prepare_device);
        reader->prepare_device = NULL;
    }
}

void *vgpuAv1ReaderCreate(PTRITON_RESOURCE r)
{
    if (backend_mode() != EVQ_VENUS || output_mode != EVQ_OUTPUT_DIRECT ||
        r->ArraySize < 9 || r->ArraySize > D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION ||
        r->Format != DXGI_FORMAT_NV12 || r->MipLevels != 1 || r->MiscFlags ||
        !r->pResource || r->IsShared || r->IsOpened)
        return NULL;
    video_surface *surface = NULL;
    if (FAILED(ID3D11Resource_QueryInterface(r->pResource, &iid_dxvk_surface, (void **)&surface)))
        return NULL;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    HRESULT hr = surface->ops->image(surface, NULL, NULL, &ci);
    surface->ops->release(surface);
    if (FAILED(hr) || ci.flags || !(ci.usage & VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR) ||
        ci.arrayLayers != r->ArraySize)
        return NULL;

    av1_reader *reader = calloc(1, sizeof(*reader) + r->ArraySize * sizeof(av1_layer));
    if (reader) {
        reader->refs = 1;
        InitializeSRWLock(&reader->prepare_lock);
        reader->source = r->pResource;
        ID3D11Resource_AddRef(reader->source);
        reader->width = ci.extent.width;
        reader->height = ci.extent.height;
        reader->layers = ci.arrayLayers;
        reader->id = r->Av1Id;
        WCHAR policy[16];
        DWORD n = GetEnvironmentVariableW(L"EVQ_AV1_PLANES", policy, ARRAYSIZE(policy));
        reader->packed = n && n < ARRAYSIZE(policy) && !wcscmp(policy, L"packed") &&
                         evq_pack_planes(reader->width, reader->height, reader->layers);
        /* Same bounded allocation as the first bind. Do not touch decoder
         * contents or any immediate context while constructing the reader. */
        n = GetEnvironmentVariableW(L"EVQ_AV1_EARLY_PLANES", policy, ARRAYSIZE(policy));
        if (reader->packed && queue_ready && n && n < ARRAYSIZE(policy) &&
            !wcscmp(policy, L"view")) {
            ID3D11Device *device = NULL;
            ID3D11Resource_GetDevice(reader->source, &device);
            if (device) {
                if (!(ID3D11Device_GetCreationFlags(device) & D3D11_CREATE_DEVICE_SINGLETHREADED))
                    reader->prepare_work = CreateThreadpoolWork(prepare_plane_array, reader, NULL);
                if (reader->prepare_work) {
                    reader->prepare_enabled = TRUE;
                    reader->prepare_device = device;
                }
                else ID3D11Device_Release(device);
            }
        } else if (reader->packed && queue_ready && n == 1 && policy[0] == L'1') {
            ID3D11Device *device = NULL;
            ID3D11Resource_GetDevice(reader->source, &device);
            if (device) {
                ID3D11Texture2D *candidate = NULL;
                if (SUCCEEDED(plane_allocate(device, reader, TRUE, &candidate, 0, TRUE)))
                    reader->array = candidate;
                ID3D11Device_Release(device);
            }
        }
    }
    return reader;
}

void vgpuAv1ReaderRelease(void *ptr)
{
    av1_reader *reader = ptr;
    if (!reader || InterlockedDecrement(&reader->refs)) return;
    if (reader->prepare_device) plane_finish(reader);
    if (reader->array) ID3D11Texture2D_Release(reader->array);
    for (UINT i = 0; i < reader->layers; ++i) {
        ID3D11Texture2D *image = reader->layers_info[i].single;
        if (image) ID3D11Texture2D_Release(image);
    }
    ID3D11Resource_Release(reader->source);
    free(reader);
}

BOOL vgpuAv1PlaneDesc(PTRITON_SRVIEW view, const D3D11_SHADER_RESOURCE_VIEW_DESC1 *desc)
{
    av1_reader *reader = view->pResource->Av1Reader;
    if (!reader || reader->source != view->pResource->pResource ||
        desc->ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY ||
        (desc->Format != DXGI_FORMAT_R8_UNORM && desc->Format != DXGI_FORMAT_R8G8_UNORM))
        return FALSE;
    const D3D11_TEX2D_ARRAY_SRV1 *range = &desc->Texture2DArray;
    if (range->MostDetailedMip || (range->MipLevels != 1 && range->MipLevels != UINT_MAX) ||
        range->FirstArraySlice >= reader->layers || !range->ArraySize ||
        (range->ArraySize != UINT_MAX && range->ArraySize > reader->layers - range->FirstArraySlice))
        return FALSE;

    UINT64 start = vgpuAv1TraceBegin();
    view->fDesc1 = TRUE;
    view->Desc1 = *desc;
    view->Desc1.Texture2DArray.PlaneSlice = desc->Format == DXGI_FORMAT_R8G8_UNORM;
    view->Desc1.Texture2DArray.MipLevels = 1;
    if (range->ArraySize == UINT_MAX)
        view->Desc1.Texture2DArray.ArraySize = reader->layers - range->FirstArraySlice;
    if (reader->prepare_enabled) plane_schedule(reader);
    vgpuAv1TraceEnd(start, 33, 0, 0, reader->id, desc->Format, range->FirstArraySlice);
    return TRUE;
}

typedef struct {
    av1_reader *reader;
    UINT first, count;
    BOOL array;
} av1_slot;

enum { AV1_BIND_SLOTS = 6 * D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT };

static void plane_unbind(av1_slot *slot)
{
    av1_reader *reader = slot->reader;
    if (!reader) return;
    for (UINT i = slot->first; i < slot->first + slot->count; ++i)
        --reader->layers_info[i].state[slot->array].bound;
    slot->reader = NULL;
    vgpuAv1ReaderRelease(reader);
}

static void plane_release_bindings(PTRITON_DEVICE d)
{
    av1_slot *slots = d->Av1Bindings;
    if (!slots) return;
    for (UINT i = 0; i < AV1_BIND_SLOTS; ++i)
        plane_unbind(&slots[i]);
    free(slots);
    d->Av1Bindings = NULL;
}

/* A one-slice SRV (the common ANGLE case) only needs a one-layer backing
 * texture. Multi-slice views share one full array to bound residency even
 * when views overlap. In packed mode single-layer views also use that
 * array, preserving FirstArraySlice. Both planes share one NV12 copy. */
static void plane_copy(av1_reader *reader, ID3D11DeviceContext *ctx, UINT layer, BOOL multi)
{
    UINT64 start = vgpuAv1TraceBegin();
    av1_layer *item = &reader->layers_info[layer];
    ID3D11Texture2D *dst = multi ? reader->array : item->single;
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)dst,
                                              multi ? layer : 0, 0, 0, 0, reader->source, layer, NULL);
    item->state[multi].valid = TRUE;
    vgpuAv1TraceEnd(start, 35, 0, 0, reader->id, multi, layer);
}

/* Mark inactive views stale. An SRV already bound to a shader remains
 * observable without a new SetShaderResources call, so refresh it now. */
void vgpuAv1ReaderWrite(void *ptr, ID3D11DeviceContext *ctx, UINT subresource)
{
    av1_reader *reader = ptr;
    if (!reader) return;
    UINT first = subresource == UINT_MAX ? 0 : subresource;
    if (first >= reader->layers) return;
    UINT end = subresource == UINT_MAX ? reader->layers : first + 1;
    for (UINT i = first; i < end; ++i) {
        for (UINT k = 0; k < 2; ++k) {
            av1_copy_state *s = &reader->layers_info[i].state[k];
            s->valid = FALSE;
            if (s->bound) plane_copy(reader, ctx, i, k);
        }
    }
}

static void plane_written(VGPU_AV1_VIEW *v, ID3D11DeviceContext4 *ctx)
{
    vgpuAv1ReaderWrite(v->reader, (ID3D11DeviceContext *)ctx, v->subresource);
}

static HRESULT plane_materialize(PTRITON_DEVICE dev, av1_reader *reader, PTRITON_SRVIEW view)
{
    if (reader->prepare_device) plane_finish(reader);
    D3D11_SHADER_RESOURCE_VIEW_DESC1 desc = view->Desc1;
    D3D11_TEX2D_ARRAY_SRV1 *range = &desc.Texture2DArray;
    BOOL multi = reader->packed || range->ArraySize > 1;
    ID3D11Texture2D **image = multi ? &reader->array : &reader->layers_info[range->FirstArraySlice].single;
    if (!*image) {
        HRESULT hr = plane_allocate((ID3D11Device *)dev->pDev1, reader, multi, image,
                                    range->FirstArraySlice, FALSE);
        /* No view can reference a missing array. A failed opt-in allocation
         * on the first single-slice bind can therefore fall back once. */
        if (FAILED(hr) && reader->packed && range->ArraySize == 1) {
            reader->packed = FALSE;
            return plane_materialize(dev, reader, view);
        }
        if (FAILED(hr)) return hr;
    }
    ID3D11Resource *source = (ID3D11Resource *)*image;
    if (!multi) range->FirstArraySlice = 0;
    if (dev->pDev3) {
        ID3D11ShaderResourceView1 *v = NULL;
        HRESULT hr = ID3D11Device3_CreateShaderResourceView1(dev->pDev3, source, &desc, &v);
        view->pSRV = (ID3D11ShaderResourceView *)v;
        return hr;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC base;
    memcpy(&base, &desc, sizeof(base));
    return ID3D11Device1_CreateShaderResourceView(dev->pDev1, source, &base, &view->pSRV);
}

#ifndef EVQ_DDI_TEST
void vgpuWindowVideoHint(PTRITON_DEVICE dev, UINT frameW, UINT frameH);
#endif

HRESULT vgpuAv1BindPlane(PTRITON_DEVICE dev, PTRITON_SRVIEW view, UINT index)
{
    if (index >= AV1_BIND_SLOTS) return E_INVALIDARG;
    av1_slot *slots = dev->Av1Bindings;
    if (!view || !view->Av1Plane) {
        if (slots && slots[index].reader) plane_unbind(&slots[index]);
        return S_OK;
    }
    av1_reader *reader = view->pResource->Av1Reader;
    if (!reader || reader->source != view->pResource->pResource) return E_INVALIDARG;
    UINT64 start = vgpuAv1TraceBegin();
#ifndef EVQ_DDI_TEST
    if (view->Desc1.Format == DXGI_FORMAT_R8_UNORM)
        vgpuWindowVideoHint(dev, reader->width, reader->height);
#endif
    if (!slots) {
        slots = calloc(AV1_BIND_SLOTS, sizeof(*slots));
        if (!slots) return E_OUTOFMEMORY;
        dev->Av1Bindings = slots;
    }
    if (!view->pSRV) {
        HRESULT hr = plane_materialize(dev, reader, view);
        if (FAILED(hr)) return hr;
    }
    const D3D11_TEX2D_ARRAY_SRV1 *range = &view->Desc1.Texture2DArray;
    BOOL multi = reader->packed || range->ArraySize > 1;
    av1_slot *slot = &slots[index];
    InterlockedIncrement(&reader->refs);
    plane_unbind(slot);
    *slot = (av1_slot){reader, range->FirstArraySlice, range->ArraySize, multi};
    for (UINT i = slot->first; i < slot->first + slot->count; ++i) {
        av1_copy_state *s = &reader->layers_info[i].state[multi];
        ++s->bound;
        if (!s->valid) plane_copy(reader, (ID3D11DeviceContext *)dev->pCtx1, i, multi);
    }
    vgpuAv1TraceEnd(start, 34, 0, 0, reader->id, view->Desc1.Format, range->FirstArraySlice);
    return S_OK;
}
