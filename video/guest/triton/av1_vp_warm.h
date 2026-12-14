/* Opt-in first-use experiment. Run the same NV12 conversion against a
 * private 16x16 BGRA target after the first tracked decode publication.
 * Never display, export, Map, or explicitly wait on this scratch draw.
 * It is ordered like any other read by the immediate context. */
static HRESULT av1_warm_draw(ID3D11DeviceContext4 *ctx, VGPU_AV1_VIEW *input)
{
    ID3D11Device *dev = NULL;
    ID3D11VideoDevice *video = NULL;
    ID3D11VideoContext *context = NULL;
    ID3D11Texture2D *scratch = NULL;
    ID3D11VideoProcessorEnumerator *en = NULL;
    ID3D11VideoProcessor *vp = NULL;
    ID3D11VideoProcessorInputView *src = NULL;
    ID3D11VideoProcessorOutputView *dst = NULL;
    const D3D11_TEXTURE2D_DESC target = {
        .Width = 16, .Height = 16, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1,0},
        .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC config = {
        .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
        .InputFrameRate = {30,1}, .OutputFrameRate = {30,1},
        .InputWidth = input->target.size.width, .InputHeight = input->target.size.height,
        .OutputWidth = target.Width, .OutputHeight = target.Height,
        .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL,
    };
    const D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC source = {
        .ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D,
        .Texture2D = { .ArraySlice = input->target.layer },
    };
    const D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output = {
        .ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D,
    };
    ID3D11DeviceContext4_GetDevice(ctx, &dev);
    if (!dev) return E_FAIL;
    HRESULT hr = ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&video);
    if (SUCCEEDED(hr))
        hr = ID3D11DeviceContext4_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&context);
    if (SUCCEEDED(hr))
        hr = ID3D11VideoDevice_CreateVideoProcessorEnumerator(video, &config, &en);
    if (SUCCEEDED(hr))
        hr = ID3D11VideoDevice_CreateVideoProcessor(video, en, 0, &vp);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateTexture2D(dev, &target, NULL, &scratch);
    if (SUCCEEDED(hr))
        hr = ID3D11VideoDevice_CreateVideoProcessorInputView(video, input->resource, en, &source, &src);
    if (SUCCEEDED(hr))
        hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(video, (ID3D11Resource *)scratch,
                                                             en, &output, &dst);
    if (SUCCEEDED(hr)) {
        const D3D11_VIDEO_PROCESSOR_STREAM stream = {.Enable = TRUE, .pInputSurface = src};
        hr = ID3D11VideoContext_VideoProcessorBlt(context, vp, dst, 0, 1, &stream);
    }
    if (dst) ID3D11VideoProcessorOutputView_Release(dst);
    if (src) ID3D11VideoProcessorInputView_Release(src);
    if (scratch) ID3D11Texture2D_Release(scratch);
    if (vp) ID3D11VideoProcessor_Release(vp);
    if (en) ID3D11VideoProcessorEnumerator_Release(en);
    if (context) ID3D11VideoContext_Release(context);
    if (video) ID3D11VideoDevice_Release(video);
    ID3D11Device_Release(dev);
    return hr;
}
