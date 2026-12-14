#include <windows.h>
#include <dxva.h>
#include "av1.h"
#define VK_NO_PROTOTYPES
#include "av1_gpu.h"
#include <stdio.h>

enum evq_mode { EVQ_IV42, EVQ_VENUS, EVQ_AUTO };
static enum evq_mode process_mode;
static enum evq_av1_output output_mode;
static BOOL trace_enabled, track_images, queue_ready;
static BOOL CALLBACK init_mode(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once;
    (void)parameter;
    (void)context;
    WCHAR value[16];
    DWORD n = GetEnvironmentVariableW(L"EVQ_AV1_BACKEND", value, ARRAYSIZE(value));
    if (n && n < ARRAYSIZE(value)) {
        if (!wcscmp(value, L"venus")) process_mode = EVQ_VENUS;
        if (!wcscmp(value, L"auto")) process_mode = EVQ_AUTO;
    }
    n = GetEnvironmentVariableW(L"EVQ_AV1_OUTPUT", value, ARRAYSIZE(value));
    /* Keep auto on the eager compatibility probe, including IV42 fallback. */
    if (process_mode == EVQ_VENUS && n && n < ARRAYSIZE(value)) {
        if (!wcscmp(value, L"copy")) output_mode = EVQ_OUTPUT_COPY;
        if (!wcscmp(value, L"async")) output_mode = EVQ_OUTPUT_ASYNC;
        if (!wcscmp(value, L"direct")) output_mode = EVQ_OUTPUT_DIRECT;
        queue_ready = !wcscmp(value, L"queued");
        if (queue_ready || !wcscmp(value, L"tracked")) {
            output_mode = EVQ_OUTPUT_DIRECT;
            track_images = TRUE;
        }
    }
    BOOL trace = GetEnvironmentVariableW(L"EVQ_AV1_TRACE", value, ARRAYSIZE(value)) == 1 &&
                 value[0] == L'1';
    __atomic_store_n(&trace_enabled, trace, __ATOMIC_RELEASE);
    return TRUE;
}

/* Read the opt-in once, never during the per-resource fast path. */
static enum evq_mode backend_mode(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    return InitOnceExecuteOnce(&once, init_mode, NULL, NULL) ? process_mode : EVQ_IV42;
}

#ifdef EVQ_DDI_TEST
#define REPORT(...) fprintf(stderr, __VA_ARGS__)
#else
#define REPORT(...) ((void)0)
#endif

#include "iv_transport.h"
#include "triton.h"
#include "av1_trace.h"
#include "vgpu_av1_protocol.h"

#define VGPU_AV1_BITSTREAM_BYTES (4 * 1024 * 1024)
#define VGPU_AV1_TILE_BYTES (VGPU_AV1_TILE_LIMIT * sizeof(DXVA_Tile_AV1))

static const GUID av1_profile0 = {0xb8be4ccb, 0xcf53, 0x46ba,
                                   {0x8d,0x59,0xd6,0xb8,0xa6,0xda,0x5d,0x2a}};
static const GUID no_encryption = {0x1b81bed0, 0xa0c7, 0x11d3,
                                      {0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}};

typedef struct VGPU_AV1_VIEW {
    struct av1_reader *reader;
    ID3D11Resource *resource;
    UINT subresource, id;
    evq_av1_target target;
} VGPU_AV1_VIEW;

typedef struct VGPU_AV1_DECODER {
    struct iv42_ctl *ctl;
    BYTE *input;
    UINT seq;
    UINT epoch;
    const BYTE *pixels;
    evq_av1 *venus;
    BOOL claim_idle_on_submit;
    UINT width;
    UINT height;
    UINT frame_bytes;
    VGPU_AV1_VIEW *view;
    BOOL submitted, failed, tracked;
    ID3D11Fence *timeline, *producer;
    VkSemaphore semaphore, producer_semaphore;
    UINT64 serial;
    UINT trace_session, trace_seq;
    UINT64 stamp;
} VGPU_AV1_DECODER;

static void trace_frame(VGPU_AV1_DECODER *decoder, UINT64 start, UINT kind, UINT info, UINT aux)
{
    if (start)
        vgpuAv1TraceEnd(start, kind, decoder->trace_session, decoder->trace_seq,
                        decoder->view ? decoder->view->id : 0, info, aux);
}

static void observe_core(void *user, enum evq_av1_event event, int begin)
{
    VGPU_AV1_DECODER *decoder = user;
    if (begin)
        decoder->stamp = vgpuAv1TraceBegin();
    else
        trace_frame(decoder, decoder->stamp, event,
                    event == EVQ_INPUT ? (UINT)evq_av1_input_bytes(decoder->venus) : 0, 0);
}

#include "av1_gpu_bridge.h"
#include "av1_planes.h"

BOOL vgpuAv1HostSupported(void);

BOOL vgpuAv1Configure(PTRITON_DEVICE d)
{
    const enum evq_mode mode = backend_mode();
    d->Av1Bridge = NULL;
    if (mode != EVQ_IV42) {
        evq_av1_adapter adapter = {0};
        BOOL borrowed = vgpuAv1Adapter(d, &adapter.instance, &adapter.physical);
        d->Av1Venus = evq_av1_available(borrowed ? &adapter : NULL);
        if (borrowed && d->Av1Venus) {
            d->Av1Instance = adapter.instance;
            d->Av1Physical = adapter.physical;
        }
    }
    if (d->Av1Venus && output_mode != EVQ_OUTPUT_CPU) {
        if (d->Av1Instance) d->Av1Bridge = video_open(d);
        if (!d->Av1Bridge) d->Av1Venus = FALSE;
    }
    d->Av1Enabled = d->Av1Venus || (mode != EVQ_VENUS && vgpuAv1HostSupported());
    return d->Av1Enabled;
}

void vgpuAv1Release(PTRITON_DEVICE d)
{
    evq_av1_close(InterlockedExchangePointer(&d->Av1Idle, NULL));
    plane_release_bindings(d);
    video_close(d->Av1Bridge);
    d->Av1Bridge = NULL;
    d->Av1Instance = d->Av1Physical = NULL;
    d->Av1Venus = d->Av1Enabled = FALSE;
}

static BOOL claim_idle(PTRITON_DEVICE d, VGPU_AV1_DECODER *decoder)
{
    if (decoder->width != 1280 || decoder->height != 720) return FALSE;
    evq_av1 *idle = InterlockedExchangePointer(&d->Av1Idle, NULL);
    if (idle && evq_av1_restart(idle, decoder->width, decoder->height)) {
        evq_av1_close(decoder->venus); /* unmaterialized capability probe, if any */
        decoder->venus = idle;
        trace_frame(decoder, vgpuAv1TraceBegin(), 21, 0, 0);
        REPORT("venus_idle_hit=1\n");
        return TRUE;
    }
    evq_av1_close(idle);
    return FALSE;
}

static BOOL venus_open(PTRITON_DEVICE d, VGPU_AV1_DECODER *decoder, evq_av1_error *err)
{
    const evq_av1_adapter adapter = {d->Av1Instance, d->Av1Physical};
    if (!d->Av1Venus) return FALSE;
    unsigned flags = EVQ_AV1_VENUS_ONLY;
    if (backend_mode() == EVQ_VENUS) {
        /* Edge can keep a probe decoder alive while opening the real one.
         * Don't allocate a second session or take the idle entry for a probe. */
        flags |= EVQ_AV1_DEFER_RESOURCES;
        decoder->claim_idle_on_submit = TRUE;
    } else if (claim_idle(d, decoder)) {
        return TRUE;
    }
    /* Legacy auto probes its private session eagerly. A shared image cannot
     * be selected until the application's first output view is known. */
    if (!evq_av1_open_on(&decoder->venus, decoder->width, decoder->height, flags,
                          adapter.instance ? &adapter : NULL, err)) return FALSE;
    video_bridge *bridge = d->Av1Bridge;
    if (bridge && !evq_av1_attach(decoder->venus, &bridge->gpu, output_mode, err)) {
        evq_av1_close(decoder->venus);
        decoder->venus = NULL;
        return FALSE;
    }
    return TRUE;
}

void APIENTRY vgpuAv1FormatSupport(D3D10DDI_HDEVICE device, DXGI_FORMAT format, UINT *support)
{
    extern void APIENTRY tritonCheckFormatSupport(D3D10DDI_HDEVICE, DXGI_FORMAT, UINT *);
    tritonCheckFormatSupport(device, format, support);
    if (((PTRITON_DEVICE)device.pDrvPrivate)->Av1Enabled) {
        if (format == DXGI_FORMAT_NV12)
            *support |= D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT | D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
        if (format == DXGI_FORMAT_B8G8R8A8_UNORM)
            *support |= D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
    }
}

static BOOL supports(const D3D11_1DDI_VIDEO_DECODER_DESC *desc)
{
    return IsEqualGUID(&desc->Guid, &av1_profile0) &&
           desc->OutputFormat == DXGI_FORMAT_NV12 &&
           vgpu_av1_extent_supported(desc->SampleWidth, desc->SampleHeight);
}

static void APIENTRY profile_count(D3D10DDI_HDEVICE device, UINT *count)
{
    (void)device;
    *count = 1;
}

static void APIENTRY profile(D3D10DDI_HDEVICE device, UINT index, GUID *guid)
{
    if (index)
        tritonSetError(device.pDrvPrivate, E_INVALIDARG);
    else
        *guid = av1_profile0;
}

static void APIENTRY decoder_format(D3D10DDI_HDEVICE device, const GUID *guid, DXGI_FORMAT format, BOOL *ok)
{
    (void)device;
    *ok = IsEqualGUID(guid, &av1_profile0) && format == DXGI_FORMAT_NV12;
}

static void APIENTRY config_count(D3D10DDI_HDEVICE device, const D3D11_1DDI_VIDEO_DECODER_DESC *desc, UINT *count)
{
    (void)device;
    *count = supports(desc);
}

static void APIENTRY config(D3D10DDI_HDEVICE device, const D3D11_1DDI_VIDEO_DECODER_DESC *desc,
                            UINT index, D3D11_1DDI_VIDEO_DECODER_CONFIG *result)
{
    ZeroMemory(result, sizeof(*result));
    if (index || !supports(desc)) {
        tritonSetError(device.pDrvPrivate, E_INVALIDARG);
        return;
    }
    result->guidConfigBitstreamEncryption = no_encryption;
    result->guidConfigMBcontrolEncryption = no_encryption;
    result->guidConfigResidDiffEncryption = no_encryption;
    result->ConfigBitstreamRaw = 1;
    result->ConfigMinRenderTargetBuffCount = 8;
    /* Bit 14 recommends single-texture output to Chromium. Only the opt-in
     * direct path can benefit from a single layered DPB. The application
     * owns the final choice; check format, usage and sharing on submission. */
    PTRITON_DEVICE d = device.pDrvPrivate;
    BOOL array = d->Av1Bridge && backend_mode() == EVQ_VENUS && output_mode == EVQ_OUTPUT_DIRECT;
    result->ConfigDecoderSpecific = array ? 0 : 1u << 14;
}

/* Windows maps compressed buffers for CPU writes before submitting them. */
static const D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO buffers[] = {
    { D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, sizeof(DXVA_PicParams_AV1), D3D10_DDI_USAGE_DYNAMIC },
    { D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL, VGPU_AV1_TILE_BYTES, D3D10_DDI_USAGE_DYNAMIC },
    { D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM, VGPU_AV1_BITSTREAM_BYTES, D3D10_DDI_USAGE_DYNAMIC },
};

static void APIENTRY buffer_count(D3D10DDI_HDEVICE device, const D3D11_1DDI_VIDEO_DECODER_DESC *desc, UINT *count)
{
    (void)device;
    *count = supports(desc) ? ARRAYSIZE(buffers) : 0;
}

static void APIENTRY buffer_info(D3D10DDI_HDEVICE device, const D3D11_1DDI_VIDEO_DECODER_DESC *desc,
                                 UINT index, D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *result)
{
    if (!supports(desc) || index >= ARRAYSIZE(buffers)) {
        tritonSetError(device.pDrvPrivate, E_INVALIDARG);
        ZeroMemory(result, sizeof(*result));
        return;
    }
    *result = buffers[index];
}

static void abandon(VGPU_AV1_DECODER *d)
{
    if (d->ctl && iv_load(&((struct iv42_header *)iv_base)->epoch) == d->epoch)
        iv_try(&d->ctl->owner, GetCurrentProcessId(), IV_ORPHAN);
    d->ctl = NULL;
}

static BOOL transact(VGPU_AV1_DECODER *d, UINT op)
{
    if (!d->ctl || iv_load(&((struct iv42_header *)iv_base)->epoch) != d->epoch)
        return FALSE;
    struct iv42_ctl *c = d->ctl;
    c->op = op;
    iv_store(&c->request, ++d->seq);
    ULONGLONG start = GetTickCount64();
    while (iv_load(&c->completed) != d->seq) {
        if (GetTickCount64() - start >= 15000 ||
            iv_load(&((struct iv42_header *)iv_base)->epoch) != d->epoch) {
            abandon(d);
            return FALSE;
        }
        for (unsigned i = 0; i < 32; ++i) YieldProcessor();
        SwitchToThread();
    }
    return c->status == 0;
}

static SIZE_T APIENTRY decoder_size(D3D10DDI_HDEVICE device, const D3D11_1DDIARG_CREATEVIDEODECODER *args)
{
    (void)device;
    (void)args;
    return sizeof(VGPU_AV1_DECODER);
}

static HRESULT APIENTRY decoder_create(D3D10DDI_HDEVICE device, const D3D11_1DDIARG_CREATEVIDEODECODER *args,
                                       D3D11_1DDI_HDECODE handle, D3D11_1DDI_HRTDECODE runtime)
{
    (void)runtime;
    if (!supports(&args->Desc) || args->Config.ConfigBitstreamRaw != 1)
        return E_INVALIDARG;

    VGPU_AV1_DECODER *decoder = handle.pDrvPrivate;
    ZeroMemory(decoder, sizeof(*decoder));
    decoder->width = args->Desc.SampleWidth;
    decoder->height = args->Desc.SampleHeight;
    decoder->frame_bytes = vgpu_av1_nv12_size(decoder->width, decoder->height);
    const enum evq_mode mode = backend_mode();
    if (__atomic_load_n(&trace_enabled, __ATOMIC_ACQUIRE)) {
        iv42_acquire(3);
        decoder->trace_session = vgpuAv1TraceId();
    }
    UINT64 stamp = vgpuAv1TraceBegin();
    if (mode != EVQ_IV42) {
        evq_av1_error error = {"no Venus AV1 queue", -1};
        if (venus_open(device.pDrvPrivate, decoder, &error)) {
            video_prepare_decoder(((PTRITON_DEVICE)device.pDrvPrivate)->Av1Bridge, decoder);
            trace_frame(decoder, stamp, 20, decoder->width, decoder->height);
            REPORT("backend=venus adapter=%s\n", evq_av1_device(decoder->venus));
            return S_OK;
        }
        REPORT("venus_open_error=%s result=%d\n", error.where, (int)error.result);
        if (mode == EVQ_VENUS || !vgpuAv1HostSupported()) return E_FAIL;
    }
    /* Backend choice is fixed for this decoder. IV42 has no copy of
     * Venus reference images so a mid-stream switch cannot be correct. */
    iv42_acquire(3);
    if (!__atomic_load_n(&iv_base,__ATOMIC_ACQUIRE)) return E_FAIL;
    REPORT("backend=iv42\n");
    struct iv42_header *h = (struct iv42_header *)iv_base;
    decoder->epoch = iv_load(&h->epoch);
    for (unsigned i=0; i<IV_SLOTS; ++i) {
        BYTE *base = iv_base + i * IV_STRIDE;
        struct iv42_ctl *c = (struct iv42_ctl *)(base + IV_CTL);
        if (!iv_try(&c->owner,0,GetCurrentProcessId())) {
            iv_check_owner(c,iv_load(&c->owner));
            continue;
        }
        decoder->ctl = c;
        decoder->input = base + IV_INPUT;
        decoder->pixels = base + IV_OUTPUT;
        c->session = __atomic_add_fetch(&h->next_session,1,__ATOMIC_RELAXED);
        c->width = decoder->width;
        c->height = decoder->height;
        decoder->seq = iv_load(&c->request);
        break;
    }
    if (!transact(decoder, IV_OPEN) || decoder->ctl->result_bytes != decoder->frame_bytes) {
        abandon(decoder);
        return E_FAIL;
    }
    return S_OK;
}

static void APIENTRY decoder_destroy(D3D10DDI_HDEVICE device, D3D11_1DDI_HDECODE handle)
{
    PTRITON_DEVICE d = device.pDrvPrivate;
    VGPU_AV1_DECODER *decoder = handle.pDrvPrivate;
    /* Never retain active, failed, oversized or partially submitted work.
     * Interlocked exchange grants exclusive ownership to a single consumer. */
    if (decoder->venus && !decoder->failed && !decoder->view && decoder->width == 1280 && decoder->height == 720 &&
        evq_av1_restart(decoder->venus, decoder->width, decoder->height) &&
        !InterlockedCompareExchangePointer(&d->Av1Idle, decoder->venus, NULL))
        decoder->venus = NULL;
    evq_av1_close(decoder->venus);
    decoder->venus = NULL;
    if (decoder->timeline) ID3D11Fence_Release(decoder->timeline);
    if (decoder->producer) ID3D11Fence_Release(decoder->producer);
    if (decoder->ctl) transact(decoder,IV_CLOSE);
    abandon(decoder);
}

static SIZE_T APIENTRY view_size(D3D10DDI_HDEVICE device, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *args)
{
    (void)device;
    (void)args;
    return sizeof(VGPU_AV1_VIEW);
}

static HRESULT APIENTRY view_create(D3D10DDI_HDEVICE device, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *args,
                                    D3D11_1DDI_HVIDEODECODEROUTPUTVIEW handle,
                                    D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW runtime)
{
    (void)device;
    (void)runtime;
    PTRITON_RESOURCE resource = args->hDrvResource.pDrvPrivate;
    if (!resource || !resource->pResource || resource->Format != DXGI_FORMAT_NV12 ||
        !IsEqualGUID(&args->DecodeProfile, &av1_profile0) ||
        args->MipSlice >= resource->MipLevels || args->FirstArraySlice >= resource->ArraySize)
        return E_INVALIDARG;

    VGPU_AV1_VIEW *view = handle.pDrvPrivate;
    ZeroMemory(view, sizeof(*view));
    view->id = resource->Av1Id;
    view->reader = resource->Av1Reader;
    if (view->reader) InterlockedIncrement(&view->reader->refs);
    view->target.shared = resource->IsShared || resource->IsOpened;
    view->resource = resource->pResource;
    view->subresource = args->MipSlice + args->FirstArraySlice * resource->MipLevels;
    ID3D11Resource_AddRef(view->resource);
    return S_OK;
}

static void APIENTRY view_destroy(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW handle)
{
    (void)device;
    VGPU_AV1_VIEW *view = handle.pDrvPrivate;
    if (view->resource)
        ID3D11Resource_Release(view->resource);
    vgpuAv1ReaderRelease(view->reader);
}

static HRESULT APIENTRY begin_frame(D3D10DDI_HDEVICE device, D3D11_1DDI_HDECODE handle,
                                    const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *args)
{
    (void)device;
    VGPU_AV1_DECODER *decoder = handle.pDrvPrivate;
    if (decoder->failed) return E_FAIL;
    if (!args->hOutputView.pDrvPrivate || args->ContentKeySize || decoder->view)
        return E_INVALIDARG;
    decoder->view = args->hOutputView.pDrvPrivate;
    decoder->submitted = FALSE;
    return S_OK;
}

static HRESULT APIENTRY submit(D3D10DDI_HDEVICE device, D3D11_1DDI_HDECODE handle, UINT count,
                               const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *desc)
{
    VGPU_AV1_DECODER *decoder = handle.pDrvPrivate;
    if (decoder->failed) return E_FAIL;
    if (!desc || !decoder->view || decoder->submitted || count != ARRAYSIZE(buffers))
        return E_INVALIDARG;
    const BYTE *data[ARRAYSIZE(buffers)] = {0};
    UINT length[ARRAYSIZE(buffers)] = {0};
    for (UINT i = 0; i < count; ++i) {
        PTRITON_RESOURCE buffer = desc[i].hResource.pDrvPrivate;
        UINT index = 0;
        while (index < ARRAYSIZE(buffers) && buffers[index].Type != desc[i].BufferType)
            ++index;
        if (index == ARRAYSIZE(buffers) || data[index] || !buffer || !buffer->Av1Bytes ||
            desc[i].PartialEncryption || desc[i].IVSize || !desc[i].DataSize ||
            desc[i].DataOffset > buffer->Av1Size ||
            desc[i].DataSize > buffer->Av1Size - desc[i].DataOffset)
            return E_INVALIDARG;
        data[index] = buffer->Av1Bytes + desc[i].DataOffset;
        length[index] = desc[i].DataSize;
    }
    if (length[0] != sizeof(DXVA_PicParams_AV1) ||
        length[1] % sizeof(DXVA_Tile_AV1) || length[1] > VGPU_AV1_TILE_BYTES ||
        length[2] > VGPU_AV1_BITSTREAM_BYTES)
        return E_INVALIDARG;

    UINT64 stamp = vgpuAv1TraceBegin();
    ++decoder->trace_seq;
    const DXVA_PicParams_AV1 *picture = (const DXVA_PicParams_AV1 *)data[0];
    UINT flags = picture->CurrPicTextureIndex | (picture->order_hint << 8) |
                 (picture->format.show_frame << 16) | (picture->format.frame_type << 17);
    if (decoder->venus) {
        if (decoder->claim_idle_on_submit) {
            decoder->claim_idle_on_submit = FALSE;
            claim_idle(device.pDrvPrivate, decoder);
        }
        evq_av1_error error = {0};
        if (stamp) evq_av1_observe(decoder->venus, observe_core, decoder);
        video_bridge *bridge = ((PTRITON_DEVICE)device.pDrvPrivate)->Av1Bridge;
        HRESULT hr = S_OK;
        if (bridge) {
            hr = video_submit(bridge, decoder, data, length, &error);
        } else if (!evq_av1_submit(decoder->venus, data[0], length[0], data[1], length[1],
                                   data[2], length[2], &decoder->pixels, &error)) {
            hr = E_FAIL;
        }
        if (FAILED(hr)) {
            decoder->failed = TRUE;
            trace_frame(decoder, stamp, 13, error.where ? (UINT)error.result : (UINT)hr, flags);
            REPORT("venus_submit_error=%s result=%d hr=%08lx\n", error.where ? error.where : "bridge",
                    (int)error.result, (unsigned long)hr);
            return hr;
        }
        trace_frame(decoder, stamp, 1, flags, length[2]);
        decoder->submitted = TRUE;
        return S_OK;
    }

    if (!decoder->ctl || iv_load(&((struct iv42_header *)iv_base)->epoch) != decoder->epoch)
        return E_FAIL;
    BYTE *dst = decoder->input;
    for (UINT i=0; i<ARRAYSIZE(buffers); ++i) {
        memcpy(dst,data[i],length[i]);
        dst += length[i];
    }
    decoder->ctl->picture_bytes = length[0];
    decoder->ctl->tile_count = length[1] / sizeof(DXVA_Tile_AV1);
    decoder->ctl->bit_bytes = length[2];
    if (!transact(decoder,IV_PICTURE) || decoder->ctl->result_bytes != decoder->frame_bytes)
        return E_FAIL;
    trace_frame(decoder, stamp, 1, flags, length[2]);
    decoder->submitted = TRUE;
    return S_OK;
}

static HRESULT APIENTRY submit1(D3D10DDI_HDEVICE device, D3D11_1DDI_HDECODE handle, UINT count,
                                const D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 *desc)
{
    if (!desc || count != ARRAYSIZE(buffers))
        return E_INVALIDARG;
    D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC args[ARRAYSIZE(buffers)] = {0};
    for (UINT i = 0; i < count; ++i) {
        if (desc[i].SubSampleMappingCount || desc[i].IVSize)
            return E_NOTIMPL;
        args[i].hResource = desc[i].hResource;
        args[i].BufferType = desc[i].BufferType;
        args[i].DataOffset = desc[i].DataOffset;
        args[i].DataSize = desc[i].DataSize;
    }
    return submit(device, handle, count, args);
}

static void APIENTRY end_frame(D3D10DDI_HDEVICE device, D3D11_1DDI_HDECODE handle)
{
    PTRITON_DEVICE d = device.pDrvPrivate;
    VGPU_AV1_DECODER *decoder = handle.pDrvPrivate;
    if (decoder->view && decoder->submitted && !decoder->pixels) {
        trace_frame(decoder, vgpuAv1TraceBegin(), 15, decoder->view->subresource, 0);
    } else if (decoder->view && decoder->submitted) {
        UINT64 stamp = vgpuAv1TraceBegin();
        D3D11_BOX box = {0, 0, 0, decoder->width, decoder->height, 1};
        ID3D11DeviceContext1_UpdateSubresource(d->pCtx1, decoder->view->resource,
                                               decoder->view->subresource, &box, decoder->pixels,
                                               decoder->width, decoder->frame_bytes);
        trace_frame(decoder, stamp, 5, decoder->view->subresource, decoder->frame_bytes);
    }
    decoder->view = NULL;
    decoder->submitted = FALSE;
    if (decoder->venus) decoder->pixels = NULL;
}

static HRESULT APIENTRY extension(D3D10DDI_HDEVICE device, D3D11_1DDI_HDECODE decode,
                                   const D3D11_1DDIARG_VIDEODECODEREXTENSION *args)
{
    (void)device;
    (void)decode;
    (void)args;
    return E_NOTIMPL;
}

/* The AV1 experiment only advertises progressive NV12 to BGRA processing. */
typedef struct VGPU_PROCESSOR {
    ID3D11VideoProcessor *value;
    ID3D11VideoContext *context;
} VGPU_PROCESSOR;

static HRESULT vp_device(D3D10DDI_HDEVICE device, ID3D11VideoDevice **video)
{
    PTRITON_DEVICE d = device.pDrvPrivate;
    return ID3D11Device1_QueryInterface(d->pDev1, &IID_ID3D11VideoDevice, (void **)video);
}

static SIZE_T APIENTRY processor_enum_size(D3D10DDI_HDEVICE device,
                                           const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *args)
{
    (void)device;
    (void)args;
    return sizeof(ID3D11VideoProcessorEnumerator *);
}

static HRESULT APIENTRY processor_enum_create(D3D10DDI_HDEVICE device,
                                               const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *args,
                                               D3D11_1DDI_HVIDEOPROCESSORENUM handle,
                                               D3D11_1DDI_HRTVIDEOPROCESSORENUM runtime)
{
    (void)runtime;
    ID3D11VideoDevice *video = NULL;
    HRESULT hr = vp_device(device, &video);
    if (FAILED(hr))
        return hr;
    const D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC *src = &args->Desc;
    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {
        (D3D11_VIDEO_FRAME_FORMAT)src->InputFrameFormat, src->InputFrameRate,
        src->InputWidth, src->InputHeight, src->OutputFrameRate,
        src->OutputWidth, src->OutputHeight, (D3D11_VIDEO_USAGE)src->Usage,
    };
    hr = ID3D11VideoDevice_CreateVideoProcessorEnumerator(video, &desc, handle.pDrvPrivate);
    ID3D11VideoDevice_Release(video);
    return hr;
}

static void APIENTRY processor_enum_destroy(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSORENUM handle)
{
    (void)device;
    ID3D11VideoProcessorEnumerator *enumerator = *(ID3D11VideoProcessorEnumerator **)handle.pDrvPrivate;
    ID3D11VideoProcessorEnumerator_Release(enumerator);
}

static void APIENTRY processor_format(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSORENUM handle,
                                      DXGI_FORMAT format, UINT *support)
{
    (void)device;
    (void)handle;
    *support = format == DXGI_FORMAT_NV12 ? D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT :
        format == DXGI_FORMAT_B8G8R8A8_UNORM ? D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT : 0;
}

static void APIENTRY processor_caps(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSORENUM handle,
                                    D3D11_1DDI_VIDEO_PROCESSOR_CAPS *caps)
{
    (void)device;
    (void)handle;
    ZeroMemory(caps, sizeof(*caps));
    caps->RateConversionCapsCount = 1;
    caps->MaxInputStreams = 1;
    caps->MaxStreamStates = 1;
}

static void APIENTRY processor_rate(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSORENUM handle, UINT index,
                                    D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *caps)
{
    (void)handle;
    ZeroMemory(caps, sizeof(*caps));
    if (index)
        tritonSetError(device.pDrvPrivate, E_INVALIDARG);
}

static SIZE_T APIENTRY processor_size(D3D10DDI_HDEVICE device, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *args)
{
    (void)device;
    (void)args;
    return sizeof(VGPU_PROCESSOR);
}

static HRESULT APIENTRY processor_create(D3D10DDI_HDEVICE device, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *args,
                                          D3D11_1DDI_HVIDEOPROCESSOR handle,
                                          D3D11_1DDI_HRTVIDEOPROCESSOR runtime)
{
    (void)runtime;
    PTRITON_DEVICE d = device.pDrvPrivate;
    UINT64 stamp = vgpuAv1TraceBegin();
    VGPU_PROCESSOR *processor = handle.pDrvPrivate;
    ZeroMemory(processor, sizeof(*processor));
    ID3D11VideoDevice *video = NULL;
    HRESULT hr = vp_device(device, &video);
    if (FAILED(hr))
        return hr;
    ID3D11VideoProcessorEnumerator *enumerator = *(ID3D11VideoProcessorEnumerator **)args->hVideoProcessorEnum.pDrvPrivate;
    hr = ID3D11VideoDevice_CreateVideoProcessor(video, enumerator, args->RateConversionCapsIndex, &processor->value);
    ID3D11VideoDevice_Release(video);
    if (FAILED(hr))
        return hr;
    hr = ID3D11DeviceContext1_QueryInterface(d->pCtx1, &IID_ID3D11VideoContext, (void **)&processor->context);
    if (FAILED(hr)) {
        ID3D11VideoProcessor_Release(processor->value);
        processor->value = NULL;
    }
    vgpuAv1TraceEnd(stamp, 14, 0, 0, 0, (UINT)hr, 0);
    return hr;
}

static void APIENTRY processor_destroy(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    ID3D11VideoContext_Release(proc->context);
    ID3D11VideoProcessor_Release(proc->value);
}

typedef struct {
    ID3D11VideoProcessorInputView *view;
    UINT id, layer;
} VGPU_VP_INPUT;

/* A browser can create a fresh VP input view for every decoded frame.
 * The cache belongs to the exact DDI resource; no view outlives it, even
 * if an underlying physical allocation is later reused by the NV12 pool. */
typedef struct {
    ID3D11VideoProcessorEnumerator *enumerator;
    ID3D11Resource *texture;
    ID3D11VideoProcessorInputView *volatile layers[16];
} VGPU_VP_VIEWS;

void vgpuAv1ReleaseViews(void *private_data)
{
    VGPU_VP_VIEWS *cache = private_data;
    if (!cache) return;
    for (UINT i = 0; i < ARRAYSIZE(cache->layers); ++i)
        if (cache->layers[i]) ID3D11VideoProcessorInputView_Release(cache->layers[i]);
    ID3D11VideoProcessorEnumerator_Release(cache->enumerator);
    ID3D11Resource_Release(cache->texture);
    free(cache);
}

static VGPU_VP_VIEWS *processor_views(PTRITON_RESOURCE r, ID3D11VideoProcessorEnumerator *enumerator)
{
    if (r->IsShared || r->IsOpened || r->MipLevels != 1 || r->ArraySize < 9 || r->ArraySize > 16)
        return NULL;
    VGPU_VP_VIEWS *cache = InterlockedCompareExchangePointer(&r->Av1Views, NULL, NULL);
    if (!cache) {
        VGPU_VP_VIEWS *next = calloc(1, sizeof(*next));
        if (!next) return NULL;
        next->enumerator = enumerator;
        next->texture = r->pResource;
        ID3D11VideoProcessorEnumerator_AddRef(enumerator);
        ID3D11Resource_AddRef(next->texture);
        cache = InterlockedCompareExchangePointer(&r->Av1Views, next, NULL);
        if (cache) vgpuAv1ReleaseViews(next);
        else cache = next;
    }
    return cache->enumerator == enumerator && cache->texture == r->pResource ? cache : NULL;
}

static SIZE_T APIENTRY processor_input_size(D3D10DDI_HDEVICE device,
                                            const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *args)
{
    (void)device;
    (void)args;
    return sizeof(VGPU_VP_INPUT);
}

static HRESULT APIENTRY processor_input_create(D3D10DDI_HDEVICE device,
                                                 const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *args,
                                                 D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW handle,
                                                 D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW runtime)
{
    (void)runtime;
    PTRITON_RESOURCE resource = args->hDrvResource.pDrvPrivate;
    if (!resource || !resource->pResource || resource->Format != DXGI_FORMAT_NV12 ||
        args->FourCC || args->FirstArraySlice >= resource->ArraySize || args->MipSlice >= resource->MipLevels)
        return E_INVALIDARG;

    const D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc = {
        .ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D,
        .Texture2D = { .MipSlice = args->MipSlice, .ArraySlice = args->FirstArraySlice },
    };
    ID3D11VideoProcessorEnumerator *enumerator = *(ID3D11VideoProcessorEnumerator **)args->hDrvVideoProcessorEnum.pDrvPrivate;
    VGPU_VP_INPUT *input = handle.pDrvPrivate;
    input->id = resource->Av1Id;
    input->layer = args->FirstArraySlice;
    UINT64 stamp = vgpuAv1TraceBegin();
    VGPU_VP_VIEWS *cache = ((PTRITON_DEVICE)device.pDrvPrivate)->Av1Bridge && enumerator
                           ? processor_views(resource, enumerator) : NULL;
    if (cache) {
        input->view = __atomic_load_n(&cache->layers[args->FirstArraySlice], __ATOMIC_ACQUIRE);
        if (input->view) {
            ID3D11VideoProcessorInputView_AddRef(input->view);
            vgpuAv1TraceEnd(stamp, 26, 0, 0, input->id, 0, args->FirstArraySlice);
            return S_OK;
        }
    }
    ID3D11VideoDevice *video = NULL;
    HRESULT hr = vp_device(device, &video);
    if (FAILED(hr)) return hr;
    hr = ID3D11VideoDevice_CreateVideoProcessorInputView(video, resource->pResource, enumerator, &desc, &input->view);
    if (cache && SUCCEEDED(hr)) {
        ID3D11VideoProcessorInputView *empty = NULL;
        ID3D11VideoProcessorInputView_AddRef(input->view);
        if (!__atomic_compare_exchange_n(&cache->layers[args->FirstArraySlice], &empty, input->view,
                                         FALSE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            ID3D11VideoProcessorInputView_Release(input->view);
    }
    vgpuAv1TraceEnd(stamp, 17, 0, 0, input->id, (UINT)hr, args->FirstArraySlice);
    ID3D11VideoDevice_Release(video);
    return hr;
}

static void APIENTRY processor_input_destroy(D3D10DDI_HDEVICE device,
                                              D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW handle)
{
    (void)device;
    ID3D11VideoProcessorInputView_Release(((VGPU_VP_INPUT *)handle.pDrvPrivate)->view);
}

typedef struct {
    ID3D11Resource *texture;
    ID3D11VideoProcessorOutputView *view;
} VGPU_VP_OUTPUT_SLOT;

typedef struct {
    const TRITON_RESOURCE *resource;
    ID3D11VideoProcessorEnumerator *enumerator;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc;
    VGPU_VP_OUTPUT_SLOT slots[2];
    UINT next_slot;
} VGPU_VP_OUTPUT;

static void processor_output_release_slot(VGPU_VP_OUTPUT_SLOT *slot)
{
    if (slot->view)
        ID3D11VideoProcessorOutputView_Release(slot->view);
    if (slot->texture)
        ID3D11Resource_Release(slot->texture);
}

static HRESULT processor_output_for_texture(D3D10DDI_HDEVICE device, VGPU_VP_OUTPUT *output,
                                            ID3D11VideoProcessorOutputView **result)
{
    // DXGI rotates the backing textures while keeping the logical resource handles.
    ID3D11Resource *texture = output->resource->pResource;
    if (!texture)
        return E_INVALIDARG;
    for (UINT i = 0; i < ARRAYSIZE(output->slots); ++i) {
        if (output->slots[i].texture == texture) {
            *result = output->slots[i].view;
            return S_OK;
        }
    }

    ID3D11VideoDevice *video = NULL;
    HRESULT hr = vp_device(device, &video);
    if (FAILED(hr))
        return hr;
    ID3D11VideoProcessorOutputView *view = NULL;
    hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(video, texture, output->enumerator,
                                                          &output->desc, &view);
    ID3D11VideoDevice_Release(video);
    if (FAILED(hr))
        return hr;

    ID3D11Resource_AddRef(texture);
    VGPU_VP_OUTPUT_SLOT *slot = &output->slots[output->next_slot];
    processor_output_release_slot(slot);
    *slot = (VGPU_VP_OUTPUT_SLOT){ texture, view };
    output->next_slot = (output->next_slot + 1) % ARRAYSIZE(output->slots);
    *result = view;
    return S_OK;
}

static SIZE_T APIENTRY processor_output_size(D3D10DDI_HDEVICE device,
                                             const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *args)
{
    (void)device;
    (void)args;
    return sizeof(VGPU_VP_OUTPUT);
}

static HRESULT APIENTRY processor_output_create(D3D10DDI_HDEVICE device,
                                                  const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *args,
                                                  D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW handle,
                                                  D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW runtime)
{
    (void)runtime;
    const TRITON_RESOURCE *resource = args->hDrvResource.pDrvPrivate;
    if (!resource || !resource->pResource || resource->Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
        args->FirstArraySlice || args->ArraySize > 1 || args->MipSlice >= resource->MipLevels)
        return E_INVALIDARG;

    VGPU_VP_OUTPUT *output = handle.pDrvPrivate;
    *output = (VGPU_VP_OUTPUT){
        .resource = resource,
        .enumerator = *(ID3D11VideoProcessorEnumerator **)args->hDrvVideoProcessorEnum.pDrvPrivate,
        .desc = {
            .ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D,
            .Texture2D = { .MipSlice = args->MipSlice },
        },
    };
    ID3D11VideoProcessorOutputView *view = NULL;
    HRESULT hr = processor_output_for_texture(device, output, &view);
    if (SUCCEEDED(hr))
        ID3D11VideoProcessorEnumerator_AddRef(output->enumerator);
    return hr;
}

static void APIENTRY processor_output_destroy(D3D10DDI_HDEVICE device,
                                               D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW handle)
{
    (void)device;
    VGPU_VP_OUTPUT *output = handle.pDrvPrivate;
    for (UINT i = 0; i < ARRAYSIZE(output->slots); ++i)
        processor_output_release_slot(&output->slots[i]);
    ID3D11VideoProcessorEnumerator_Release(output->enumerator);
}

static void APIENTRY processor_auto(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream, BOOL enable)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(proc->context, proc->value, stream, enable);
}

static void APIENTRY processor_color(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                     const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *space)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    const D3D11_VIDEO_PROCESSOR_COLOR_SPACE color = {
        .YCbCr_Matrix = space->YCbCr_Matrix, .Nominal_Range = space->Nominal_Range,
    };
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(proc->context, proc->value, stream, &color);
}

static void APIENTRY processor_color1(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                      D3DDDI_COLOR_SPACE_TYPE value)
{
    /* InitState sets full-range RGB before the application configures NV12. */
    D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE color = { .YCbCr_Matrix = 1 };
    if (value == D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709)
        color.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    else if (value != D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {
        tritonSetError(device.pDrvPrivate, E_INVALIDARG);
        return;
    }
    processor_color(device, handle, stream, &color);
}

static void APIENTRY processor_output_color1(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                             D3DDDI_COLOR_SPACE_TYPE value)
{
    (void)handle;
    if (value != D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)
        tritonSetError(device.pDrvPrivate, E_INVALIDARG);
}

static void APIENTRY processor_source(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                      BOOL enabled, const RECT *rect)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(proc->context, proc->value, stream, enabled, rect);
}

static void APIENTRY processor_destination(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                           BOOL enabled, const RECT *rect)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(proc->context, proc->value, stream, enabled, rect);
}

static HRESULT APIENTRY processor_blt(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                      D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW out, UINT frame, UINT count,
                                      const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *streams)
{
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    if (count != 1 || !streams || !streams->Enable || streams->PastFrames ||
        streams->FutureFrames || !streams->hInputSurface.pDrvPrivate)
        return E_INVALIDARG;
    VGPU_VP_INPUT *input = streams->hInputSurface.pDrvPrivate;
    UINT64 stamp = vgpuAv1TraceBegin();
    const D3D11_VIDEO_PROCESSOR_STREAM stream = {
        .Enable = TRUE,
        .OutputIndex = streams->OutputIndex,
        .InputFrameOrField = streams->InputFrameOrField,
        .pInputSurface = input->view,
    };
    ID3D11VideoProcessorOutputView *view = NULL;
    HRESULT hr = processor_output_for_texture(device, out.pDrvPrivate, &view);
    if (FAILED(hr))
        return hr;
    hr = ID3D11VideoContext_VideoProcessorBlt(proc->context, proc->value, view, frame, 1, &stream);
    /* Zero means that a previous driver did not record the consumer layer. */
    vgpuAv1TraceEnd(stamp, 6, 0, frame, input->id, (UINT)hr, input->layer + 1);
    return hr;
}

static void APIENTRY processor_background(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                          BOOL ycbcr, const D3D11_1DDI_VIDEO_COLOR *value)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    D3D11_VIDEO_COLOR color;
    memcpy(&color, value, sizeof(color));
    ID3D11VideoContext_VideoProcessorSetOutputBackgroundColor(proc->context, proc->value, ycbcr, &color);
}

static void APIENTRY processor_output_color(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                            const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *value)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    const D3D11_VIDEO_PROCESSOR_COLOR_SPACE color = {
        .RGB_Range = value->RGB_Range, .YCbCr_Matrix = value->YCbCr_Matrix,
        .Nominal_Range = value->Nominal_Range,
    };
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(proc->context, proc->value, &color);
}

static void APIENTRY processor_alpha_fill(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                          D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE mode, UINT stream)
{
    (void)handle;
    (void)stream;
    if (mode != D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_frame_format(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                             UINT stream, D3D11_1DDI_VIDEO_FRAME_FORMAT format)
{
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    if (format != (D3D11_1DDI_VIDEO_FRAME_FORMAT)D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE) {
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
        return;
    }
    ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(proc->context, proc->value, stream,
                                                         D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
}

static void APIENTRY processor_output_rate(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                            UINT stream, D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE rate,
                                            BOOL repeat, const DXGI_RATIONAL *custom)
{
    (void)handle;
    (void)stream;
    (void)custom;
    if (rate != (D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE)D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL || repeat)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_constriction(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                             BOOL enabled, SIZE size)
{
    (void)handle;
    (void)size;
    if (enabled)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_output_stereo(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                              BOOL enabled)
{
    (void)handle;
    if (enabled)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_alpha(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                      UINT stream, BOOL enabled, FLOAT alpha)
{
    (void)handle;
    (void)stream;
    if (enabled && alpha != 1.0f)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_palette(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                        UINT stream, UINT entries, const UINT *colors)
{
    (void)handle;
    (void)stream;
    (void)colors;
    if (entries)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_aspect(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                       BOOL enabled, const DXGI_RATIONAL *input, const DXGI_RATIONAL *output)
{
    (void)handle;
    (void)stream;
    if (enabled && (!input || !output || !input->Denominator || !output->Denominator ||
        (UINT64)input->Numerator * output->Denominator != (UINT64)output->Numerator * input->Denominator))
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_luma(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                     BOOL enabled, FLOAT low, FLOAT high)
{
    (void)handle;
    (void)stream;
    (void)low;
    (void)high;
    if (enabled)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_stereo(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                       BOOL enabled, D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT format,
                                       BOOL left, BOOL base, D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE flip, int offset)
{
    (void)handle;
    (void)stream;
    (void)format;
    (void)left;
    (void)base;
    (void)flip;
    (void)offset;
    if (enabled)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_filter(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                       D3D11_1DDI_VIDEO_PROCESSOR_FILTER filter, BOOL enabled, int level)
{
    (void)handle;
    (void)stream;
    (void)filter;
    (void)level;
    if (enabled)
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_mirror(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                       BOOL enabled, BOOL horizontal, BOOL vertical)
{
    (void)handle;
    (void)stream;
    if (enabled && (horizontal || vertical))
        tritonSetError(device.pDrvPrivate, E_NOTIMPL);
}

static void APIENTRY processor_shader_usage(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, BOOL enabled)
{
    (void)device;
    (void)handle;
    (void)enabled;
}

static void APIENTRY processor_rotation(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream,
                                         BOOL enabled, D3D11_1DDI_VIDEO_PROCESSOR_ROTATION rotation)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    ID3D11VideoContext_VideoProcessorSetStreamRotation(proc->context, proc->value, stream, enabled,
                                                       (D3D11_VIDEO_PROCESSOR_ROTATION)rotation);
}

static void APIENTRY processor_target(D3D10DDI_HDEVICE device, D3D11_1DDI_HVIDEOPROCESSOR handle,
                                      BOOL enabled, const RECT *rect)
{
    (void)device;
    const VGPU_PROCESSOR *proc = handle.pDrvPrivate;
    ID3D11VideoContext_VideoProcessorSetOutputTargetRect(proc->context, proc->value, enabled, rect);
}

static HRESULT APIENTRY protection_caps(D3D10DDI_HDEVICE device, const GUID *crypto, const GUID *profile_id,
                                         D3D11_1DDI_VIDEO_CONTENT_PROTECTION_CAPS *caps)
{
    static const GUID no_crypto;
    (void)device;
    (void)profile_id;
    ZeroMemory(caps, sizeof(*caps));
    return crypto && !IsEqualGUID(crypto, &no_crypto) ? DXGI_ERROR_UNSUPPORTED : S_OK;
}

static void APIENTRY processor_format_conversion(D3D10DDI_HDEVICE device,
                                                 D3D11_1DDI_HVIDEOPROCESSORENUM handle,
                                                 D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION *args)
{
    (void)device;
    (void)handle;
    args->Supported = args->InputFormat == DXGI_FORMAT_NV12 &&
        args->InputColorSpace == D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 &&
        args->OutputFormat == DXGI_FORMAT_B8G8R8A8_UNORM &&
        args->OutputColorSpace == D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

static void APIENTRY query_video_caps(D3D10DDI_HDEVICE device, D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY query,
                                     UINT size, void *data)
{
    static const GUID no_crypto;
    (void)device;
    if (query == D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS &&
        size == sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS)) {
        D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *caps = data;
        D3D11_1DDI_VIDEO_DECODER_DESC desc = {
            caps->DecodeProfile, caps->SampleWidth, caps->SampleHeight, DXGI_FORMAT_NV12,
        };
        BOOL clear = !caps->pCryptoType || IsEqualGUID(caps->pCryptoType, &no_crypto);
        caps->Caps = clear && supports(&desc) ? 0 : D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED;
    } else if (query == D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING &&
               size == sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING)) {
        D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *caps = data;
        caps->Supported = FALSE;
        caps->RealTime = FALSE;
    } else if (query == D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT &&
               size == sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT)) {
        D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT *caps = data;
        caps->Supported = FALSE;
    }
}

#define FILL_DECODE(t) do { \
    ZeroMemory((t), sizeof(*(t))); \
    (t)->pfnGetVideoDecoderProfileCount = profile_count; \
    (t)->pfnGetVideoDecoderProfile = profile; \
    (t)->pfnCheckVideoDecoderFormat = decoder_format; \
    (t)->pfnGetVideoDecoderConfigCount = config_count; \
    (t)->pfnGetVideoDecoderConfig = config; \
    (t)->pfnGetVideoDecoderBufferTypeCount = buffer_count; \
    (t)->pfnGetVideoDecoderBufferInfo = buffer_info; \
    (t)->pfnCalcPrivateVideoDecoderSize = decoder_size; \
    (t)->pfnCreateVideoDecoder = decoder_create; \
    (t)->pfnDestroyVideoDecoder = decoder_destroy; \
    (t)->pfnVideoDecoderBeginFrame = begin_frame; \
    (t)->pfnVideoDecoderSubmitBuffers = submit; \
    (t)->pfnVideoDecoderEndFrame = end_frame; \
    (t)->pfnVideoDecoderExtension = extension; \
    (t)->pfnCalcPrivateVideoDecoderOutputViewSize = view_size; \
    (t)->pfnCreateVideoDecoderOutputView = view_create; \
    (t)->pfnDestroyVideoDecoderOutputView = view_destroy; \
    (t)->pfnCalcPrivateVideoProcessorEnumSize = processor_enum_size; \
    (t)->pfnCreateVideoProcessorEnum = processor_enum_create; \
    (t)->pfnDestroyVideoProcessorEnum = processor_enum_destroy; \
    (t)->pfnCheckVideoProcessorFormat = processor_format; \
    (t)->pfnGetVideoProcessorCaps = processor_caps; \
    (t)->pfnCalcPrivateVideoProcessorSize = processor_size; \
    (t)->pfnCreateVideoProcessor = processor_create; \
    (t)->pfnGetVideoProcessorRateConversionCaps = processor_rate; \
    (t)->pfnDestroyVideoProcessor = processor_destroy; \
    (t)->pfnCalcPrivateVideoProcessorInputViewSize = processor_input_size; \
    (t)->pfnCreateVideoProcessorInputView = processor_input_create; \
    (t)->pfnDestroyVideoProcessorInputView = processor_input_destroy; \
    (t)->pfnCalcPrivateVideoProcessorOutputViewSize = processor_output_size; \
    (t)->pfnCreateVideoProcessorOutputView = processor_output_create; \
    (t)->pfnDestroyVideoProcessorOutputView = processor_output_destroy; \
    (t)->pfnVideoProcessorSetStreamAutoProcessingMode = processor_auto; \
    (t)->pfnVideoProcessorSetStreamColorSpace = processor_color; \
    (t)->pfnVideoProcessorSetStreamSourceRect = processor_source; \
    (t)->pfnVideoProcessorSetStreamDestRect = processor_destination; \
    (t)->pfnVideoProcessorSetOutputTargetRect = processor_target; \
    (t)->pfnVideoProcessorBlt = processor_blt; \
    (t)->pfnVideoProcessorSetOutputBackgroundColor = processor_background; \
    (t)->pfnVideoProcessorSetOutputColorSpace = processor_output_color; \
    (t)->pfnVideoProcessorSetOutputAlphaFillMode = processor_alpha_fill; \
    (t)->pfnVideoProcessorSetOutputConstriction = processor_constriction; \
    (t)->pfnVideoProcessorSetOutputStereoMode = processor_output_stereo; \
    (t)->pfnVideoProcessorSetStreamFrameFormat = processor_frame_format; \
    (t)->pfnVideoProcessorSetStreamOutputRate = processor_output_rate; \
    (t)->pfnVideoProcessorSetStreamAlpha = processor_alpha; \
    (t)->pfnVideoProcessorSetStreamPalette = processor_palette; \
    (t)->pfnVideoProcessorSetStreamPixelAspectRatio = processor_aspect; \
    (t)->pfnVideoProcessorSetStreamLumaKey = processor_luma; \
    (t)->pfnVideoProcessorSetStreamStereoFormat = processor_stereo; \
    (t)->pfnVideoProcessorSetStreamFilter = processor_filter; \
    (t)->pfnVideoProcessorSetStreamRotation = processor_rotation; \
    (t)->pfnGetContentProtectionCaps = protection_caps; \
} while (0)

HRESULT APIENTRY vgpuAv1RetrieveSubObject(D3D10DDI_HDEVICE device, UINT32 id, SIZE_T input_size,
                                          void *input, SIZE_T output_size, void *output)
{
    (void)device;
    if (!input || !output || !output_size)
        return E_INVALIDARG;
    if (id == D3D11_1DDI_VIDEO_FUNCTIONS && input_size == sizeof(D3D11_1DDI_VIDEO_INPUT)) {
        D3D11_1DDI_VIDEODEVICEFUNCS *table = ((D3D11_1DDI_VIDEO_INPUT *)input)->p11VideoDeviceFuncs;
        FILL_DECODE(table);
    } else if (id == D3DWDDM2_0DDI_VIDEO_FUNCTIONS && input_size == sizeof(D3DWDDM2_0DDI_VIDEO_INPUT)) {
        D3DWDDM2_0DDI_VIDEODEVICEFUNCS *table = ((D3DWDDM2_0DDI_VIDEO_INPUT *)input)->pWDDM2_0VideoDeviceFuncs;
        FILL_DECODE(table);
        table->pfnVideoDecoderSubmitBuffers1 = submit1;
        table->pfnCheckVideoProcessorFormatConversion = processor_format_conversion;
        table->pfnVideoProcessorSetStreamColorSpace1 = processor_color1;
        table->pfnVideoProcessorSetOutputColorSpace1 = processor_output_color1;
        table->pfnVideoProcessorSetStreamMirror = processor_mirror;
        table->pfnVideoProcessorSetOutputShaderUsage = processor_shader_usage;
        table->pfnQueryVideoCapabilities = query_video_caps;
    } else if (id == D3DWDDM2_1DDI_VIDEO_FUNCTIONS && input_size == sizeof(D3DWDDM2_1DDI_VIDEO_INPUT)) {
        D3DWDDM2_1DDI_VIDEODEVICEFUNCS *table = ((D3DWDDM2_1DDI_VIDEO_INPUT *)input)->pWDDM2_1VideoDeviceFuncs;
        FILL_DECODE(table);
        table->pfnVideoDecoderSubmitBuffers1 = submit1;
        table->pfnCheckVideoProcessorFormatConversion = processor_format_conversion;
        table->pfnVideoProcessorSetStreamColorSpace1 = processor_color1;
        table->pfnVideoProcessorSetOutputColorSpace1 = processor_output_color1;
        table->pfnVideoProcessorSetStreamMirror = processor_mirror;
        table->pfnVideoProcessorSetOutputShaderUsage = processor_shader_usage;
        table->pfnQueryVideoCapabilities = query_video_caps;
    } else {
        return E_NOINTERFACE;
    }
    ZeroMemory(output, output_size);
    return S_OK;
}
