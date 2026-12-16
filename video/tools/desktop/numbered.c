/* Isolated correctness workload. Two inverse eight-bit bars per row.
 * Never presents in exclusive mode, never changes the desktop mode. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static LONGLONG freq;
static long long now(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart / freq * 1000000 + (t.QuadPart % freq) * 1000000 / freq;
}
enum { COUNT = 150 };
static int W=640,H=360;
static uint32_t pixels[640*480];
static void paint(unsigned id) {
    for (int x=0; x<W; ++x) {
        unsigned c=x/32;
        int bit = c<2 ? c == 0 : c<10 ? (id>>(c-2))&1 :
                  c<18 ? 1-((id>>(c-10))&1) : c==19;
        for (int y=0; y<H; ++y)
            pixels[y*W+x] = bit ? 0xffe8e8e8u : 0xff161616u;
    }
}
#define OK(f) do { HRESULT hr=(f); if (hr!=S_OK) { fprintf(stderr,"line=%d hr=%08lx\n",__LINE__,(unsigned long)hr); return 1; } } while(0)
int main(int argc,char **argv) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f); freq=f.QuadPart;
    if (argc!=3 && argc!=4) return 2;
    uint32_t *raw=NULL;
    int control=!strcmp(argv[1],"control");
    int resize=!strcmp(argv[1],"resize");
    if (argc==4) {
        if (strcmp(argv[1],"present")) return 2;
        FILE *in=fopen(argv[3],"rb");
        W=960; H=540;
        size_t bytes=(size_t)W*H*4*COUNT;
        raw=malloc(bytes);
        if (!in || !raw || fread(raw,1,bytes,in)!=bytes || fgetc(in)!=EOF) return 5;
        fclose(in);
    } else if (!control && !resize && strcmp(argv[1],"present") && strcmp(argv[1],"present1")) return 2;
    int extended=control || resize || !strcmp(argv[1],"present1");
    FILE *out=fopen(argv[2],"wb");
    if (!out) return 3;
    SetProcessDPIAware();
    int left=(GetSystemMetrics(SM_CXSCREEN)-W)/2, top=(GetSystemMetrics(SM_CYSCREEN)-H)/2;
    HWND wnd=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"Frame delivery",WS_POPUP|WS_VISIBLE,
                             left,top,W,H,NULL,NULL,GetModuleHandleW(NULL),NULL);
    if (!wnd) return 4;
    DXGI_SWAP_CHAIN_DESC desc={0};
    desc.BufferDesc.Width=W; desc.BufferDesc.Height=H;
    desc.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count=1; desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount=2; desc.OutputWindow=wnd; desc.Windowed=TRUE;
    desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain *swap=NULL; IDXGISwapChain1 *swap1=NULL;
    ID3D11Device *dev=NULL; ID3D11DeviceContext *ctx=NULL;
    ID3D11VideoDecoder *decoder=NULL;
    char opt[4]={0};
    int trace=GetEnvironmentVariableA("EVQ_AV1_TRACE",opt,sizeof(opt))==1 && opt[0]=='1';
    OK(D3D11CreateDeviceAndSwapChain(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT|(trace ? D3D11_CREATE_DEVICE_VIDEO_SUPPORT : 0),NULL,0,D3D11_SDK_VERSION,&desc,&swap,&dev,NULL,&ctx));
    /* Request the existing driver diagnostic ring only on explicit opt-in.
     * Creation maps the ring. No bitstream or frames are sent to this decoder. */
    if (trace) {
        ID3D11VideoDevice *video=NULL;
        D3D11_VIDEO_DECODER_DESC profile={0};
        D3D11_VIDEO_DECODER_CONFIG config={0};
        OK(ID3D11Device_QueryInterface(dev,&IID_ID3D11VideoDevice,(void**)&video));
        OK(ID3D11VideoDevice_GetVideoDecoderProfile(video,0,&profile.Guid));
        profile.SampleWidth=1280;
        profile.SampleHeight=720;
        profile.OutputFormat=DXGI_FORMAT_NV12;
        OK(ID3D11VideoDevice_GetVideoDecoderConfig(video,&profile,0,&config));
        OK(ID3D11VideoDevice_CreateVideoDecoder(video,&profile,&config,&decoder));
        ID3D11VideoDevice_Release(video);
    }
    if (extended) OK(IDXGISwapChain_QueryInterface(swap,&IID_IDXGISwapChain1,(void**)&swap1));
    ID3D11Texture2D *buffer=NULL;
    OK(IDXGISwapChain_GetBuffer(swap,0,&IID_ID3D11Texture2D,(void**)&buffer));
    fprintf(out,"submitted,encoded,left,top,start_us,call_us,end_us\n");
    long long origin=now()+450000;
    for (unsigned k=1;k<=COUNT;k++) {
        MSG msg;
        while(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
            TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        if (resize && (k==51 || k==101)) {
            H=k==51 ? 480 : 360;
            top=(GetSystemMetrics(SM_CYSCREEN)-H)/2;
            ID3D11Texture2D_Release(buffer);
            ID3D11DeviceContext_ClearState(ctx);
            if (!SetWindowPos(wnd,HWND_TOPMOST,left,top,W,H,SWP_NOACTIVATE)) return 6;
            OK(IDXGISwapChain_ResizeBuffers(swap,2,W,H,DXGI_FORMAT_UNKNOWN,0));
            OK(IDXGISwapChain_GetBuffer(swap,0,&IID_ID3D11Texture2D,(void**)&buffer));
        }
        unsigned id=k;
        /* Present1 provides a negative control with intentional content errors. */
        if (control && k==41) id=40;
        if (control && k==90) id=88;
        if (!raw) paint(id);
        long long remain;
        while ((remain=origin+(k-1)*40000LL-now())>0) {
            if (remain>2300) Sleep(1); else SwitchToThread();
        }
        long long start=now();
        ID3D11DeviceContext_UpdateSubresource(ctx,(ID3D11Resource*)buffer,0,NULL,raw ? raw+(k-1)*W*H : pixels,W*4,W*H*4);
        long long call=now();
        if (extended) {
            DXGI_PRESENT_PARAMETERS params={0};
            OK(IDXGISwapChain1_Present1(swap1,0,0,&params));
        } else OK(IDXGISwapChain_Present(swap,0,0));
        fprintf(out,"%u,%u,%d,%d,%lld,%lld,%lld\n",k,id,left,top,start,call,now());
    }
    Sleep(500);
    fclose(out);
    ID3D11Texture2D_Release(buffer);
    if (decoder) ID3D11VideoDecoder_Release(decoder);
    if (swap1) IDXGISwapChain1_Release(swap1);
    IDXGISwapChain_Release(swap);ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);DestroyWindow(wnd); free(raw);
    return 0;
}
