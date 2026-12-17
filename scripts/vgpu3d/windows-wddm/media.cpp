// Optional capture for the isolated DXGI window and DWM desktop probes.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <fcntl.h>
#include <io.h>
#include "core/Factory.h"
#include "components/VideoEncoderVCE.h"
#include "components/VideoConverter.h"
using Microsoft::WRL::ComPtr;
using namespace amf;

namespace {
struct Capture {
    HMODULE runtime = nullptr;
    FILE *file = nullptr;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> dc;
    ComPtr<ID3D11Texture2D> surface[4];
    ComPtr<ID3D11Query> complete[4];
    bool submitted[4]{};
    ComPtr<ID3D11Texture2D> live;
    ComPtr<IDXGIKeyedMutex> mutex;
    HANDLE texture = nullptr, mapping = nullptr, wake = nullptr;
    volatile LONG64 *notice = nullptr;
    DWORD generation = 0;
    AMFContextPtr context;
    AMFComponentPtr convert, encoder;
    unsigned frames = 0, fps = 10;
    unsigned width = 0, height = 0;
    bool initialized = false;
    ~Capture() {
        if (notice) {
            InterlockedExchange64(notice,0);
            UnmapViewOfFile((void *)notice);
        }
        if (mapping) CloseHandle(mapping);
        if (wake) CloseHandle(wake);
        if (texture) CloseHandle(texture);
        if (encoder) { encoder->Terminate(); encoder = nullptr; }
        if (convert) { convert->Terminate(); convert = nullptr; }
        if (context) { context->Terminate(); context = nullptr; }
        if (file) fclose(file);
        if (runtime) FreeLibrary(runtime);
    }
};
Capture *cap;
#define OK(expr) do {auto rc=(expr); if(rc!=0){fprintf(stderr,"MEDIA error line=%d code=%08x\n",__LINE__,unsigned(rc));return false;}}while(0)
bool start(Capture &c, HANDLE *shared, LUID luid) {
#ifdef EVQ_AMF_WORKER
    const wchar_t *view=nullptr;
    c.file=stdout;
    c.fps=30;
#else
    auto path = _wgetenv(L"EVQ_LAB_H264");
    auto view = _wgetenv(L"EVQ_LAB_VIEW");
    if (view) {
        if (path || wcslen(view)!=32 || wcsspn(view,L"0123456789abcdef")!=32) return false;
    } else if (!path || !(c.file = _wfopen(path,L"wbx"))) return false;
#endif
    ComPtr<IDXGIFactory1> factory;
    OK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> gpu;
    for (UINT i=0; ;++i) {
        OK(factory->EnumAdapters1(i,gpu.ReleaseAndGetAddressOf()));
        DXGI_ADAPTER_DESC1 desc{};
        OK(gpu->GetDesc1(&desc));
        if (desc.VendorId==0x1002 && desc.DeviceId==0x15bf &&
            ((!luid.LowPart && !luid.HighPart) || (luid.LowPart==desc.AdapterLuid.LowPart && luid.HighPart==desc.AdapterLuid.HighPart))) {
            fprintf(stderr,"MEDIA pid=%lu AMD 1002:15bf luid=%08lx:%08lx\n",GetCurrentProcessId(),desc.AdapterLuid.HighPart,desc.AdapterLuid.LowPart);
            break;
        }
    }
    OK(D3D11CreateDevice(gpu.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,&c.dev,nullptr,&c.dc));
    D3D11_TEXTURE2D_DESC tex{};
    tex.Width=c.width;
    tex.Height=c.height;
    tex.MipLevels=tex.ArraySize=tex.SampleDesc.Count=1;
    tex.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    tex.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    tex.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};
    for (unsigned i=0;i<(shared ? 4u : 1u);++i) {
        OK(c.dev->CreateTexture2D(&tex,nullptr,&c.surface[i]));
        OK(c.dev->CreateQuery(&query,&c.complete[i]));
        if (!shared) break;
        ComPtr<IDXGIResource> dx;
        OK(c.surface[i].As(&dx));
        OK(dx->GetSharedHandle(&shared[i]));
    }
    if (view) {
        // Only an atomic generation:frame counter crosses this mapping. A new
        // DWM device gets a fresh texture even while the UI holds the old one.
        auto name=std::wstring(L"Local\\EVQView-")+view;
        c.wake=CreateEventW(nullptr,FALSE,FALSE,(std::wstring(L"Local\\EVQWake-")+view).c_str());
        c.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,8,name.c_str());
        if (!c.mapping) return false;
        c.notice=(volatile LONG64 *)MapViewOfFile(c.mapping,FILE_MAP_WRITE,0,0,8);
        if (!c.notice) return false;
        GUID guid{};
        OK(CoCreateGuid(&guid));
        c.generation=guid.Data1;
        wchar_t suffix[9];
        swprintf(suffix,9,L"%08lx",c.generation);
        name=std::wstring(L"Local\\EVQ2-")+std::wstring(view,24)+suffix;
        tex.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        OK(c.dev->CreateTexture2D(&tex,nullptr,&c.live));
        ComPtr<IDXGIResource1> dx;
        OK(c.live.As(&dx));
        OK(c.live.As(&c.mutex));
        OK(dx->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ,name.c_str(),&c.texture));
        c.initialized=true;
        return true;
    }
    c.runtime=LoadLibraryExW(L"amfrt64.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto init=c.runtime ? reinterpret_cast<AMFInit_Fn>(GetProcAddress(c.runtime,"AMFInit")) : nullptr;
    if(!init) return false;
    AMFFactory *amf=nullptr;
    OK(init(AMF_FULL_VERSION,&amf));
    OK(amf->CreateContext(&c.context));
    OK(c.context->InitDX11(c.dev.Get()));
    OK(amf->CreateComponent(c.context,AMFVideoConverter,&c.convert));
    OK(c.convert->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_FORMAT,AMF_SURFACE_NV12));
    OK(c.convert->Init(AMF_SURFACE_BGRA,c.width,c.height));
    OK(amf->CreateComponent(c.context,AMFVideoEncoderVCE_AVC,&c.encoder));
    OK(c.encoder->SetProperty(AMF_VIDEO_ENCODER_USAGE,AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
    OK(c.encoder->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE,AMFConstructSize(c.width,c.height)));
    OK(c.encoder->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE,AMFConstructRate(c.fps,1)));
    OK(c.encoder->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE,amf_int64(c.width>256 ? 6000000 : 1500000)));
    OK(c.encoder->Init(AMF_SURFACE_NV12,c.width,c.height));
    c.initialized=true;
    return true;
}
bool receive(AMFComponent *component, AMFDataPtr &out) {
    const auto end=GetTickCount64()+3000;
    while(GetTickCount64()<end) {
        AMF_RESULT rc=component->QueryOutput(&out);
        if(rc==AMF_OK && out) return true;
        if(rc!=AMF_REPEAT && rc!=AMF_OK) {fprintf(stderr,"MEDIA query=%d\n",rc);return false;}
        Sleep(1);
    }
    fprintf(stderr,"MEDIA timeout\n");
    return false;
}
}
extern "C" __declspec(dllexport) bool media_open_sized(LUID luid,HANDLE *handles,unsigned width,unsigned height) {
    if(cap || !handles || width<256 || height<256 || width>3840 || height>2160) return false;
    cap=new Capture;
    cap->width=width;
    cap->height=height;
    if(start(*cap,handles,luid)) return true;
    delete cap;
    cap=nullptr;
    return false;
}
extern "C" __declspec(dllexport) bool media_slot_ready(unsigned index) {
    if (!cap || index>=4 || !cap->initialized) return false;
    if (!cap->submitted[index]) return true;
    if (cap->dc->GetData(cap->complete[index].Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)
        return false;
    cap->submitted[index]=false;
    return true;
}
extern "C" __declspec(dllexport) bool media_frame(unsigned index) {
    if(!cap || !cap->initialized || index>=4) return false;
    auto &c=*cap;
    AMFSurfacePtr input;
    auto tex=c.live.Get();
    if (tex) {
        // Never stall the guest for a hidden console. Replace an unread frame.
        HRESULT hr=c.mutex->AcquireSync(0,0);
        if (hr==WAIT_TIMEOUT) hr=c.mutex->AcquireSync(1,0);
        if (hr==WAIT_TIMEOUT) return true;
        if (hr!=S_OK) return false;
    } else {
        OK(c.context->AllocSurface(AMF_MEMORY_DX11,AMF_SURFACE_BGRA,c.width,c.height,&input));
        tex=static_cast<ID3D11Texture2D*>(input->GetPlaneAt(0)->GetNative());
    }
    c.dc->CopyResource(tex,c.surface[index].Get());
    if(c.live) {
        // Retire the KMT source lazily. Vulkan must not reuse it until this
        // device's read has completed. The keyed mutex orders the NT reader.
        c.dc->End(c.complete[index].Get());
        c.dc->Flush();
        c.submitted[index]=true;
        OK(c.mutex->ReleaseSync(1));
        InterlockedExchange64(c.notice,(ULONG64(c.generation)<<32)|++c.frames);
        if (c.wake) SetEvent(c.wake);
        if(c.frames==1 || c.frames%300==0) fprintf(stderr,"VIEW DWM D3D11 published=%u\n",c.frames);
        return true;
    }
    c.dc->Flush();
    input->SetPts(c.frames*10000000LL/c.fps);
    OK(c.convert->SubmitInput(input));
    AMFDataPtr nv12,packet;
    if(!receive(c.convert,nv12) || nv12->GetMemoryType()!=AMF_MEMORY_DX11) return false;
    OK(c.encoder->SubmitInput(nv12));
    if(!receive(c.encoder,packet)) return false;
    AMFBufferPtr bytes(packet);
    if(!bytes || !bytes->GetSize() || fwrite(bytes->GetNative(),1,bytes->GetSize(),c.file)!=bytes->GetSize() || fflush(c.file)) return false;
    ++c.frames;
    if (c.fps==10 || c.frames==1 || c.frames%300==0)
        fprintf(stderr,"MEDIA frame=%u DX11 NV12 AVC bytes=%zu\n",c.frames,bytes->GetSize());
    return true;
}
extern "C" __declspec(dllexport) void media_close() {
    delete cap;
    cap=nullptr;
}
#ifdef MEDIA_SELFTEST
int main() {
    HANDLE handles[4]{};
    if(!media_open_sized({},handles,256,256)) return 1;
    ComPtr<ID3D11RenderTargetView> view;
    if(FAILED(cap->dev->CreateRenderTargetView(cap->surface[0].Get(),nullptr,&view))) return 2;
    for(int i=0;i<3;i++) {
        float color[]={i==0?1.f:0.f,i==1?1.f:0.f,i==2?1.f:0.f,1.f};
        cap->dc->ClearRenderTargetView(view.Get(),color);
        if(!media_frame(0)) return 3;
    }
    media_close();
}
#endif
