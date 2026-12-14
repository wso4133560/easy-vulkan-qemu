/* Probe the actual D3D11 runtime before recommending a video output array.
 * This is an allocation test. It does not prove video or sharing correctness. */
#define COBJMACROS
#include <d3d11.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
int main(void)
{
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                    D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
                                    D3D11_SDK_VERSION, &dev, NULL, &ctx);
    if (FAILED(hr)) {
        fprintf(stderr, "Device creation failed %08lx\n", (unsigned long)hr);
        return 1;
    }
    D3D11_TEXTURE2D_DESC desc = {
        .Width = 1280, .Height = 720, .MipLevels = 1, .Format = DXGI_FORMAT_NV12,
        .SampleDesc.Count = 1, .Usage = D3D11_USAGE_DEFAULT
    };
    const UINT sizes[] = {1, 2, 4, 9, 14, 16};
    const UINT flags[] = {D3D11_BIND_DECODER, D3D11_BIND_SHADER_RESOURCE,
                          D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE};
    int ok = 1;
    ID3D11VideoDevice *video = NULL;
    D3D11_VIDEO_DECODER_DESC decoder = {
        .Guid = {0xb8be4ccb, 0xcf53, 0x46ba, {0x8d,0x59,0xd6,0xb8,0xa6,0xda,0x5d,0x2a}},
        .SampleWidth = 1280, .SampleHeight = 720, .OutputFormat = DXGI_FORMAT_NV12,
    };
    D3D11_VIDEO_DECODER_CONFIG config = {0};
    hr = ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&video);
    if (SUCCEEDED(hr)) {
        hr = ID3D11VideoDevice_GetVideoDecoderConfig(video, &decoder, 0, &config);
        ID3D11VideoDevice_Release(video);
    }
    const char *mode = getenv("EVQ_AV1_OUTPUT"), *backend = getenv("EVQ_AV1_BACKEND");
    const int prefer_array = mode && backend && !strcmp(backend, "venus") &&
                             (!strcmp(mode, "direct") || !strcmp(mode, "tracked") || !strcmp(mode, "queued"));
    printf("config=%08lx specific=%u expected_array=%d\n", (unsigned long)hr,
           config.ConfigDecoderSpecific, prefer_array);
    if (FAILED(hr) || (!!(config.ConfigDecoderSpecific & (1u << 14)) == prefer_array)) ok = 0;
    printf("layers,bind,misc,create,reason,share\n");
    for (UINT i = 0; i < ARRAYSIZE(sizes); i++) {
        desc.ArraySize = sizes[i];
        for (UINT j = 0; j < ARRAYSIZE(flags); j++) {
            desc.BindFlags = flags[j];
            for (UINT share = 0; share < 2; share++) {
                ID3D11Texture2D *tex = NULL;
                desc.MiscFlags = share ? D3D11_RESOURCE_MISC_SHARED : 0;
                hr = ID3D11Device_CreateTexture2D(dev, &desc, NULL, &tex);
                HRESULT reason = ID3D11Device_GetDeviceRemovedReason(dev);
                HRESULT share_hr = S_FALSE;
                if (share && tex) {
                    IDXGIResource *resource = NULL;
                    HANDLE shared = NULL;
                    share_hr = ID3D11Texture2D_QueryInterface(tex, &IID_IDXGIResource, (void **)&resource);
                    if (SUCCEEDED(share_hr)) {
                        share_hr = IDXGIResource_GetSharedHandle(resource, &shared);
                        if (SUCCEEDED(share_hr) && !shared) share_hr = E_HANDLE;
                        IDXGIResource_Release(resource);
                    }
                }
                printf("%u,%u,%u,%08lx,%08lx,%08lx\n", desc.ArraySize, desc.BindFlags, desc.MiscFlags,
                       (unsigned long)hr, (unsigned long)reason, (unsigned long)share_hr);
                fflush(stdout);
                if (tex) ID3D11Texture2D_Release(tex);
                if (FAILED(reason)) { ok = 0; goto cleanup; }
                if ((sizes[i] == 1 && j == 2 && share) || (sizes[i] == 14 && !j && !share))
                    if (FAILED(hr)) ok = 0;
            }
        }
    }
cleanup:
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    return !ok;
}
