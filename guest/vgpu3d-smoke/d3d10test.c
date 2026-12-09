/* Check the system D3D10 runtime on a hardware device and read each rendered pixel. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d10.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    printf("[FAIL] %s: 0x%08lx\n", #call, (unsigned long)hr); return 1; } } while (0)

int main(void)
{
    ID3D10Device *device;
    IDXGIDevice *dxgi;
    IDXGIAdapter *adapter;
    DXGI_ADAPTER_DESC desc;
    D3D10_TEXTURE2D_DESC tex = {0};
    ID3D10Texture2D *target, *staging;
    ID3D10RenderTargetView *view;
    const FLOAT color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    D3D10_MAPPED_TEXTURE2D map;
    unsigned x, y, errors = 0;

    CHECK(D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &device));
    CHECK(ID3D10Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi));
    CHECK(IDXGIDevice_GetAdapter(dxgi, &adapter));
    CHECK(IDXGIAdapter_GetDesc(adapter, &desc));
    printf("[INFO] adapter: %ls (vendor 0x%04x device 0x%04x)\n", desc.Description, desc.VendorId, desc.DeviceId);
    tex.Width = 32;
    tex.Height = 32;
    tex.MipLevels = 1;
    tex.ArraySize = 1;
    tex.SampleDesc.Count = 1;
    tex.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex.Usage = D3D10_USAGE_DEFAULT;
    tex.BindFlags = D3D10_BIND_RENDER_TARGET;
    CHECK(ID3D10Device_CreateTexture2D(device, &tex, NULL, &target));
    CHECK(ID3D10Device_CreateRenderTargetView(device, (ID3D10Resource *)target, NULL, &view));
    tex.Usage = D3D10_USAGE_STAGING;
    tex.BindFlags = 0;
    tex.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK(ID3D10Device_CreateTexture2D(device, &tex, NULL, &staging));
    ID3D10Device_ClearRenderTargetView(device, view, color);
    ID3D10Device_CopyResource(device, (ID3D10Resource *)staging, (ID3D10Resource *)target);
    CHECK(ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map));
    for (y = 0; y < tex.Height; ++y) {
        const BYTE *row = (const BYTE *)map.pData + y * map.RowPitch;
        for (x = 0; x < tex.Width; ++x) {
            const BYTE *p = row + 4 * x;
            if (abs(p[0] - 64) > 1 || abs(p[1] - 128) > 1 || abs(p[2] - 191) > 1 || p[3] != 255)
                ++errors;
        }
    }
    ID3D10Texture2D_Unmap(staging, 0);
    ID3D10Texture2D_Release(staging);
    ID3D10RenderTargetView_Release(view);
    ID3D10Texture2D_Release(target);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    ID3D10Device_Release(device);
    printf("[%s] D3D10 clear/readback: %u mismatches across 1024 pixels\n", errors ? "FAIL" : "PASS", errors);
    return errors ? 1 : 0;
}
