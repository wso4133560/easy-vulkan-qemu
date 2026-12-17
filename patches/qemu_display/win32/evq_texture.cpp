// SPDX-License-Identifier: GPL-2.0-or-later
// Private to one VNC worker. No Qt or QEMU C headers in this translation unit.
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <new>
#include <cstdio>

using Microsoft::WRL::ComPtr;
struct Publisher {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE handle = nullptr;
    unsigned width = 0, height = 0;
    ~Publisher() { if (handle) CloseHandle(handle); }

    bool init(const unsigned char *id, unsigned w, unsigned h)
    {
        width = w;
        height = h;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &device, nullptr, &context))) return false;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        ComPtr<IDXGIResource1> resource;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &texture)) ||
            FAILED(texture.As(&resource)) || FAILED(texture.As(&mutex))) return false;
        wchar_t name[64] = L"Local\\EVQ2-";
        auto p = name + wcslen(name);
        for (int i = 0; i < 16; ++i) swprintf(p + 2*i, 3, L"%02x", unsigned(id[i]));
        return SUCCEEDED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ,
                                                      name, &handle));
    }
};

extern "C" void evq_gpu_close(void *state)
{
    delete static_cast<Publisher *>(state);
}

extern "C" int evq_gpu_begin(void **state, const unsigned char *id,
                             unsigned w, unsigned h, const void *pixels, unsigned pitch)
{
    auto *p = static_cast<Publisher *>(*state);
    bool fresh = !p || p->width != w || p->height != h;
    if (fresh) {
        delete p;
        *state = p = new(std::nothrow) Publisher;
        if (!p || !p->init(id, w, h)) return 0;
    }
    if (p->mutex->AcquireSync(0, 5) != S_OK) return 0;
    if (fresh) p->context->UpdateSubresource(p->texture.Get(), 0, nullptr, pixels, pitch, 0);
    return fresh ? 2 : 1;
}

extern "C" void evq_gpu_rect(void *state, unsigned x, unsigned y, unsigned w,
                            unsigned h, const void *pixels, unsigned pitch)
{
    auto *p = static_cast<Publisher *>(state);
    D3D11_BOX box{x, y, 0, x+w, y+h, 1};
    p->context->UpdateSubresource(p->texture.Get(), 0, &box, pixels, pitch, 0);
}

extern "C" int evq_gpu_end(void *state)
{
    auto *p = static_cast<Publisher *>(state);
    p->context->Flush();
    return p->mutex->ReleaseSync(1) == S_OK && p->device->GetDeviceRemovedReason() == S_OK;
}
