#include "win_gpu_view.h"
#ifdef Q_OS_WIN
#include <QWidget>
#include <QtEndian>
#include <qt_windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>

namespace launcher {
using Microsoft::WRL::ComPtr;
void WinDesktopNotice::reset()
{
    if (m_counter) UnmapViewOfFile(const_cast<const quint64 *>(m_counter));
    m_counter = nullptr;
    m_last = 0;
}

QByteArray WinDesktopNotice::next(const QByteArray &session)
{
    if (session.size() != 16) return {};
    if (!m_counter) {
        const auto name = QStringLiteral("Local\\EVQView-") + QString::fromLatin1(session.toHex());
        HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, reinterpret_cast<LPCWSTR>(name.utf16()));
        if (!map) return {};
        m_counter = static_cast<const volatile quint64 *>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 8));
        CloseHandle(map);
        if (!m_counter) return {};
    }
    // Aligned 64-bit reads are atomic on the supported x64 host. The keyed
    // mutex, not the counter, synchronizes the actual D3D11 copies.
    const quint64 current = *m_counter;
    // The exporter clears the counter before closing its last mapping handle.
    // A later exporter may create a new section with the same name.
    if (!current) { reset(); return {}; }
    if (current == m_last) return {};
    m_last = current;
    auto key = session;
    qToBigEndian<quint32>(current >> 32, key.data() + 12);
    return key;
}

struct WinGpuView::State {
    QByteArray id;
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> shared, frame, staging;
    ComPtr<IDXGIKeyedMutex> mutex;
    QByteArray recordId;
    ComPtr<ID3D11Texture2D> record;
    ComPtr<IDXGIKeyedMutex> recordMutex;
    ComPtr<IDXGISwapChain1> swap;
    D3D11_TEXTURE2D_DESC desc{};
    HWND child = nullptr;
    QRect bounds;
    ~State()
    {
        swap.Reset();
        if (child && IsWindow(child)) DestroyWindow(child);
    }

    bool createDevice()
    {
        ComPtr<ID3D11Device> base;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &base, nullptr, &context)) || FAILED(base.As(&device))) return false;
        return true;
    }

    bool open(const QByteArray &key, QSize size)
    {
        if (!createDevice()) return false;
        const auto name = QStringLiteral("Local\\EVQ2-") + QString::fromLatin1(key.toHex());
        if (FAILED(device->OpenSharedResourceByName(reinterpret_cast<LPCWSTR>(name.utf16()),
                DXGI_SHARED_RESOURCE_READ, IID_PPV_ARGS(&shared))) ||
            FAILED(shared.As(&mutex))) return false;
        shared->GetDesc(&desc);
        const bool dimensions = size.isValid()
            ? desc.Width == UINT(size.width()) && desc.Height == UINT(size.height())
            : desc.Width >= 640 && desc.Width <= 3840 && desc.Height >= 480 && desc.Height <= 2160;
        if (!dimensions ||
            desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.MipLevels != 1 ||
            desc.ArraySize != 1 || desc.SampleDesc.Count != 1) return false;
        desc.MiscFlags = desc.BindFlags = desc.CPUAccessFlags = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        id = key;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &frame));
    }

    bool createSwap(HWND parent)
    {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
        // Disabled child passes keyboard and mouse handling to VmConsole.
        child = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_CHILD | WS_DISABLED,
                                0, 0, 1, 1, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!child) return false;
        DXGI_SWAP_CHAIN_DESC1 sc{};
        sc.Width = desc.Width;
        sc.Height = desc.Height;
        sc.Format = desc.Format;
        sc.SampleDesc.Count = 1;
        sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc.BufferCount = 2;
        sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sc.Scaling = DXGI_SCALING_STRETCH;
        sc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        return SUCCEEDED(factory->CreateSwapChainForHwnd(device.Get(), child, &sc,
                                                        nullptr, nullptr, &swap));
    }
};

WinGpuView::WinGpuView() = default;
WinGpuView::~WinGpuView() = default;
void WinGpuView::reset() { d.reset(); }

void WinGpuView::releaseRecording()
{
    if (!d) return;
    d->recordId.clear();
    d->recordMutex.Reset();
    d->record.Reset();
}

bool WinGpuView::publishRecording(const QByteArray &id, const QImage *raw)
{
    if (id.size() != 16 || (!raw && (!d || !d->frame))) return false;
    if (!d) {
        d = std::make_unique<State>();
        if (!d->createDevice()) { reset(); return false; }
    }
    if (d->recordId != id) {
        releaseRecording();
        const auto name = QStringLiteral("Local\\EVQRecord-") + QString::fromLatin1(id.toHex());
        if (FAILED(d->device->OpenSharedResourceByName(reinterpret_cast<LPCWSTR>(name.utf16()),
                DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, IID_PPV_ARGS(&d->record))) ||
            FAILED(d->record.As(&d->recordMutex))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        d->record->GetDesc(&desc);
        const QSize size = raw ? raw->size() : QSize(d->desc.Width, d->desc.Height);
        if (QSize(desc.Width, desc.Height) != size || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            return false;
        d->recordId = id;
    }
    if (d->recordMutex->AcquireSync(0, 0) != S_OK) return false;
    if (raw)
        d->context->UpdateSubresource(d->record.Get(), 0, nullptr, raw->constBits(), raw->bytesPerLine(), 0);
    else
        d->context->CopyResource(d->record.Get(), d->frame.Get());
    d->context->Flush();
    return d->recordMutex->ReleaseSync(1) == S_OK;
}

QSize WinGpuView::frameSize() const
{
    return d && d->frame ? QSize(d->desc.Width, d->desc.Height) : QSize();
}

WinGpuView::Result WinGpuView::consume(const QByteArray &id, QSize size)
{
    if (id.size() != 16) return Result::Failed;
    const bool opening = !d || d->id != id;
    // A new generation must not evict a visible frame before it is usable.
    std::unique_ptr<State> candidate;
    if (opening) {
        candidate = std::make_unique<State>();
        if (!candidate->open(id, size)) return Result::Failed;
    }
    auto &view = opening ? *candidate : *d;
    if (!opening && size.isValid() && frameSize() != size) return Result::Failed;
    // The nonzero DWM notice proves this generation has published a frame.
    // A previous viewer may already have returned key 0 on an idle desktop.
    // Reattach under that same lock. EVQ2 notices still require key 1.
    const bool reattach = opening && !size.isValid();
    HRESULT hr = view.mutex->AcquireSync(1, reattach ? 0 : 20);
    if (reattach && hr == WAIT_TIMEOUT) {
        hr = view.mutex->AcquireSync(0, 0);
        if (hr == WAIT_TIMEOUT) hr = view.mutex->AcquireSync(1, 20);
    }
    if (hr == WAIT_TIMEOUT) return Result::Busy;
    if (hr != S_OK) return Result::Failed;
    view.context->CopyResource(view.frame.Get(), view.shared.Get());
    view.context->Flush();
    if (view.mutex->ReleaseSync(0) != S_OK || view.device->GetDeviceRemovedReason() != S_OK)
        return Result::Failed;
    if (opening) d = std::move(candidate);
    return Result::Ready;
}

bool WinGpuView::present(QWidget *parent, const QRect &rect)
{
    if (!d || rect.isEmpty() || !parent->isVisible()) return true;
    if (!d->swap && !d->createSwap(reinterpret_cast<HWND>(parent->winId()))) return false;
    const qreal scale = parent->devicePixelRatioF();
    const QRect bounds(qRound(rect.x()*scale), qRound(rect.y()*scale),
                       qRound(rect.width()*scale), qRound(rect.height()*scale));
    if (bounds != d->bounds) {
        if (!SetWindowPos(d->child, HWND_TOP, bounds.x(), bounds.y(), bounds.width(),
                          bounds.height(), SWP_NOACTIVATE | SWP_SHOWWINDOW)) return false;
        d->bounds = bounds;
    }
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(d->swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    d->context->CopyResource(back.Get(), d->frame.Get());
    return SUCCEEDED(d->swap->Present(0, 0));
}

QImage WinGpuView::snapshot()
{
    if (!d) return {};
    if (!d->staging) {
        auto desc = d->desc;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(d->device->CreateTexture2D(&desc, nullptr, &d->staging))) return {};
    }
    d->context->CopyResource(d->staging.Get(), d->frame.Get());
    D3D11_MAPPED_SUBRESOURCE view{};
    if (FAILED(d->context->Map(d->staging.Get(), 0, D3D11_MAP_READ, 0, &view))) return {};
    QImage image(int(d->desc.Width), int(d->desc.Height), QImage::Format_RGB32);
    if (!image.isNull()) {
        for (int y = 0; y < image.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(static_cast<const uchar *>(view.pData)
                                                            + y * view.RowPitch);
            auto *out = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) out[x] = row[x] | 0xff000000u;
        }
    }
    d->context->Unmap(d->staging.Get(), 0);
    return image;
}
}
#endif
