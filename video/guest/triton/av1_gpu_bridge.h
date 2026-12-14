/* DXVK interop is entirely opt-in. Check a private interface GUID before
 * using the borrowed video queue. Do not extend an existing COM vtable. */
static const GUID iid_evq_video1 = {0x69ee92bf,0x9d47,0x4d1c,{0x93,0x7d,0x33,0x86,0x31,0x0a,0x6d,0x07}};
static const GUID iid_evq_video2 = {0x7697b81a,0x9d53,0x4c27,{0x92,0x0e,0x6a,0x9d,0xfb,0x40,0x38,0x63}};
static const GUID iid_evq_video3 = {0xe9622535,0xffc5,0x4bed,{0x85,0x77,0xe3,0x9f,0x2b,0x9a,0x1c,0x32}};
static const GUID iid_dxvk_surface = {0x5546cf8c,0x77e7,0x4341,{0xb0,0x5d,0x8d,0x4d,0x50,0x00,0xe7,0x7d}};
typedef struct video_ext video_ext;
struct video_ext_ops {
    HRESULT (STDMETHODCALLTYPE *query)(video_ext *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *add_ref)(video_ext *);
    ULONG (STDMETHODCALLTYPE *release)(video_ext *);
    HRESULT (STDMETHODCALLTYPE *queue)(video_ext *, VkDevice *, VkQueue *, UINT *);
    HRESULT (STDMETHODCALLTYPE *timeline)(video_ext *, ID3D11Fence **, VkSemaphore *);
    void (STDMETHODCALLTYPE *lock)(video_ext *);
    void (STDMETHODCALLTYPE *unlock)(video_ext *);
    /* Video2 only. Always query the matching GUID before using the tail. */
    HRESULT (STDMETHODCALLTYPE *acquire)(video_ext *, ID3D11Resource *, VkImage, VkSemaphore *, UINT64 *);
    HRESULT (STDMETHODCALLTYPE *publish)(video_ext *, ID3D11Resource *, ID3D11Fence *, UINT64);
};
struct video_ext { const struct video_ext_ops *ops; };

/* Separate v3 interface; never read past the v1/v2 vtable. */
typedef struct video_ext3 video_ext3;
struct video_ext3_ops {
    struct video_ext_ops base;
    HRESULT (STDMETHODCALLTYPE *prepare)(video_ext3 *);
};
struct video_ext3 { const struct video_ext3_ops *ops; };

typedef struct video_surface video_surface;
struct video_surface_ops {
    HRESULT (STDMETHODCALLTYPE *query)(video_surface *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *add_ref)(video_surface *);
    ULONG (STDMETHODCALLTYPE *release)(video_surface *);
    HRESULT (STDMETHODCALLTYPE *device)(video_surface *, void **);
    HRESULT (STDMETHODCALLTYPE *image)(video_surface *, VkImage *, VkImageLayout *, VkImageCreateInfo *);
};
struct video_surface { const struct video_surface_ops *ops; };

typedef struct {
    video_ext *ext;
    ID3D11DeviceContext4 *context;
    evq_av1_gpu gpu;
    BOOL checked_warm;
    UINT prepare_at;
    LONG prepared;
    HRESULT prepare_result;
    UINT prepare_us;
} video_bridge;

static void video_lock(void *user)
{
    video_ext *ext = user;
    ext->ops->lock(ext);
}

static void video_unlock(void *user)
{
    video_ext *ext = user;
    ext->ops->unlock(ext);
}

static void video_close(video_bridge *b)
{
    if (!b) return;
    if (b->context) ID3D11DeviceContext4_Release(b->context);
    if (b->ext) b->ext->ops->release(b->ext);
    free(b);
}

/* The device hook runs before the first decoder has armed its trace.
 * Preserve the measured duration and report it when the decoder opens.
 * Never issue a warm draw in either preparation mode. */
enum { EVQ_PREPARE_DEVICE = 1, EVQ_PREPARE_DECODER = 2 };
static void video_prepare_pipeline(video_bridge *b, UINT phase)
{
    if (!b || b->prepare_at != phase || InterlockedCompareExchange(&b->prepared, 1, 0))
        return;
    video_ext3 *v3 = NULL;
    UINT64 start = trace_now();
    HRESULT hr = b->ext->ops->query(b->ext, &iid_evq_video3, (void **)&v3);
    if (SUCCEEDED(hr)) {
        hr = v3->ops->prepare(v3);
        v3->ops->base.release((video_ext *)v3);
    }
    b->prepare_us = (UINT)(trace_now() - start);
    b->prepare_result = hr;
    InterlockedExchange(&b->prepared, 2);
}

static void video_prepare_decoder(video_bridge *b, VGPU_AV1_DECODER *decoder)
{
    if (!b || !b->prepare_at) return;
    UINT64 stamp = vgpuAv1TraceBegin();
    video_prepare_pipeline(b, EVQ_PREPARE_DECODER);
    if (InterlockedCompareExchange(&b->prepared, 3, 2) == 2)
        vgpuAv1TraceEnd(stamp, 48, decoder->trace_session, b->prepare_at,
                        0, (UINT)b->prepare_result, b->prepare_us);
}

static video_bridge *video_open(PTRITON_DEVICE device)
{
    video_bridge *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    const GUID *iid = track_images ? &iid_evq_video2 : &iid_evq_video1;
    if (!device->pDev1 || !device->pCtx1 ||
        FAILED(ID3D11Device1_QueryInterface(device->pDev1, iid, (void **)&b->ext)) ||
        FAILED(b->ext->ops->queue(b->ext, &b->gpu.device, &b->gpu.queue, &b->gpu.family)) ||
        FAILED(ID3D11DeviceContext1_QueryInterface(device->pCtx1, &IID_ID3D11DeviceContext4,
                                                   (void **)&b->context))) {
        video_close(b);
        return NULL;
    }
    if (queue_ready && track_images) {
        WCHAR value[16];
        DWORD n = GetEnvironmentVariableW(L"EVQ_AV1_VP_PREPARE", value, ARRAYSIZE(value));
        if (n && n < ARRAYSIZE(value)) {
            if (!wcscmp(value, L"device")) b->prepare_at = EVQ_PREPARE_DEVICE;
            if (!wcscmp(value, L"decoder")) b->prepare_at = EVQ_PREPARE_DECODER;
        }
        if (b->prepare_at) {
            b->checked_warm = TRUE;
            video_prepare_pipeline(b, EVQ_PREPARE_DEVICE);
        }
    }
    b->gpu.user = b->ext;
    b->gpu.lock = video_lock;
    b->gpu.unlock = video_unlock;
    return b;
}

static void hold_texture(void *object)
{
    ID3D11Resource_AddRef((ID3D11Resource *)object);
}

static void drop_texture(void *object)
{
    ID3D11Resource_Release((ID3D11Resource *)object);
}

static HRESULT video_target(VGPU_AV1_VIEW *view, UINT family)
{
    video_surface *surface = NULL;
    HRESULT hr = ID3D11Resource_QueryInterface(view->resource, &iid_dxvk_surface, (void **)&surface);
    if (FAILED(hr)) return hr;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    evq_av1_target *t = &view->target;
    hr = surface->ops->image(surface, &t->image, &t->layout, &ci);
    if (SUCCEEDED(hr)) {
        if (ci.sharingMode == VK_SHARING_MODE_CONCURRENT && ci.pQueueFamilyIndices)
            for (UINT i = 0; i < ci.queueFamilyIndexCount; ++i)
                if (ci.pQueueFamilyIndices[i] == family) t->concurrent = 1;
        if (!t->concurrent || !t->image || ci.mipLevels != 1 || ci.imageType != VK_IMAGE_TYPE_2D ||
            ci.samples != VK_SAMPLE_COUNT_1_BIT || ci.format != VK_FORMAT_G8_B8R8_2PLANE_420_UNORM ||
            t->layout != VK_IMAGE_LAYOUT_GENERAL || !(ci.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
            hr = DXGI_ERROR_UNSUPPORTED;
        t->format = ci.format;
        t->size = (VkExtent2D){ci.extent.width, ci.extent.height};
        t->layer = view->subresource;
        t->layers = ci.arrayLayers;
        t->usage = ci.usage;
        t->flags = ci.flags;
        t->owner = view->resource;
        t->retain = hold_texture;
        t->release = drop_texture;
    }
    surface->ops->release(surface);
    if (FAILED(hr)) t->image = VK_NULL_HANDLE;
    return hr;
}

/* Private images can use the texture's last graphics submission as the
 * producer. The first DXVK command list touching the result consumes its
 * video timeline. Exported images keep a conservative Signal/Wait pair.
 * Both paths retain the output through completion, even after view release. */
#include "av1_vp_warm.h"

static void plane_written(VGPU_AV1_VIEW *v, ID3D11DeviceContext4 *ctx);

static HRESULT video_submit(video_bridge *b, VGPU_AV1_DECODER *decoder,
                            const BYTE *data[], const UINT lengths[], evq_av1_error *err)
{
    VGPU_AV1_VIEW *v = decoder->view;
    evq_av1_target *t = &v->target;
    UINT64 stamp = vgpuAv1TraceBegin();
    HRESULT hr = S_OK;
    if (!t->image) {
        hr = video_target(v, b->gpu.family);
        trace_frame(decoder, stamp, 9, t->layers, FAILED(hr) ? (UINT)hr : t->usage);
        if (SUCCEEDED(hr)) trace_frame(decoder, stamp, 32, t->size.width, t->size.height);
        if (FAILED(hr)) return hr;
    }
    if (!decoder->timeline) {
        hr = b->ext->ops->timeline(b->ext, &decoder->timeline, &decoder->semaphore);
        if (FAILED(hr)) return hr;
    }
    if (decoder->serial > UINT64_MAX - 2) return E_FAIL;
    t->timeline = decoder->semaphore;
    if (!decoder->serial) decoder->tracked = track_images && !t->shared;
    if (decoder->tracked && t->shared) return DXGI_ERROR_UNSUPPORTED;
    t->ready_timeline = VK_NULL_HANDLE;
    stamp = vgpuAv1TraceBegin();
    if (decoder->tracked && queue_ready) {
        /* One writer per timeline. Graphics need not wait for an unrelated
         * decode before it can hand the next surface to the video queue. */
        if (!decoder->producer) {
            hr = b->ext->ops->timeline(b->ext, &decoder->producer, &decoder->producer_semaphore);
            if (FAILED(hr)) return hr;
        }
        t->ready_timeline = decoder->producer_semaphore;
        t->ready = t->done = decoder->serial + 1;
        hr = ID3D11DeviceContext4_Signal(b->context, decoder->producer, t->ready);
        trace_frame(decoder, stamp, 30, (UINT)hr, t->layer);
    } else if (decoder->tracked) {
        hr = b->ext->ops->acquire(b->ext, v->resource, t->image, &t->ready_timeline, &t->ready);
        if (SUCCEEDED(hr) && (!t->ready_timeline || !t->ready)) hr = E_FAIL;
        t->done = decoder->serial + 1;
        trace_frame(decoder, stamp, 24, (UINT)t->ready, t->layer);
    } else {
        t->ready = decoder->serial + 1;
        t->done = decoder->serial + 2;
        hr = ID3D11DeviceContext4_Signal(b->context, decoder->timeline, t->ready);
        trace_frame(decoder, stamp, 19, (UINT)hr, t->layer);
    }
    if (FAILED(hr)) return hr;
    decoder->serial = t->done;
    stamp = vgpuAv1TraceBegin();
    if (!evq_av1_submit_gpu(decoder->venus, data[0], lengths[0], data[1], lengths[1],
                             data[2], lengths[2], t, err)) return E_FAIL;
    enum evq_av1_output path = evq_av1_output_mode(decoder->venus);
    trace_frame(decoder, stamp, path == EVQ_OUTPUT_DIRECT ? 8 : 7, t->layer, path);
    stamp = vgpuAv1TraceBegin();
    if (decoder->tracked) {
        hr = b->ext->ops->publish(b->ext, v->resource, decoder->timeline, t->done);
        trace_frame(decoder, stamp, 25, (UINT)t->done, t->layer);
    } else {
        hr = ID3D11DeviceContext4_Wait(b->context, decoder->timeline, t->done);
        trace_frame(decoder, stamp, 10, (UINT)hr, t->layer);
    }
    if (SUCCEEDED(hr)) plane_written(v, b->context);
    if (SUCCEEDED(hr) && !b->checked_warm && decoder->tracked && !t->shared &&
        v->reader && path == EVQ_OUTPUT_DIRECT) {
        b->checked_warm = TRUE;
        WCHAR policy[4];
        if (GetEnvironmentVariableW(L"EVQ_AV1_VP_WARM", policy, ARRAYSIZE(policy)) == 1 &&
            policy[0] == L'1') {
            stamp = vgpuAv1TraceBegin();
            HRESULT warm = av1_warm_draw(b->context, v);
            trace_frame(decoder, stamp, 47, (UINT)warm, t->layer);
        }
    }
    return hr;
}
