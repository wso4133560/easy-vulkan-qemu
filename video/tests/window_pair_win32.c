/* Independent D3D11 correctness workload, no video decoder or browser.
 * Build: gcc -O2 window_pair_win32.c -ld3d11 -ldxgi -ldxguid -ldwmapi -lgdi32 -o pair.exe
 * Requires a visible, unoccluded SDR desktop. Never run in a timing pass. */
#define _WIN32_WINNT 0x0a00
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <stdio.h>

#define HR(call) do { HRESULT result=(call); if (FAILED(result)) { \
    fprintf(stderr,"failure line %d hr=%08lx\n",__LINE__,(unsigned long)result);return 2; } } while(0)
enum { Width=320, Height=180, Frames=60 };
static HWND windows[2];
static COLORREF expected[2];
static IDXGISwapChain *chains[2];
static ID3D11RenderTargetView *views[2];
static ID3D11Device *device;
static ID3D11DeviceContext *context;

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static int present(unsigned i, unsigned n)
{
    unsigned r=i?209:33, g=20+3*n, b=18+((n*71+i*31)%219);
    const float colour[4]={r/255.f,g/255.f,b/255.f,1.f};
    expected[i]=RGB(r,g,b);
    ID3D11DeviceContext_ClearRenderTargetView(context,views[i],colour);
    HR(IDXGISwapChain_Present(chains[i],0,0));
    return 0;
}

static int sample(unsigned n, unsigned changed, unsigned pass)
{
    static const POINT points[]={{16,16},{Width-17,16},{Width/2,Height/2},
                                {16,Height-17},{Width-17,Height-17}};
    HR(DwmFlush());
    pump();
    HDC desktop=GetDC(NULL);
    if (!desktop) return 2;
    int mismatch=0;
    for (unsigned i=0;i<2;i++) {
        printf("%u,%u,%u,%u,%lu",n,changed,pass,i,(unsigned long)expected[i]);
        for (unsigned k=0;k<5;k++) {
            POINT p=points[k];
            if (!ClientToScreen(windows[i],&p)) { ReleaseDC(NULL,desktop); return 2; }
            COLORREF c=GetPixel(desktop,p.x,p.y);
            printf(",%lu",(unsigned long)c);
            if (c!=expected[i]) mismatch=1;
        }
        puts("");
    }
    ReleaseDC(NULL,desktop);
    return mismatch;
}

int main(void)
{
    SetProcessDPIAware();
    if (GetSystemMetrics(SM_CXSCREEN)<780 || GetSystemMetrics(SM_CYSCREEN)<300) return 2;
    HR(D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                         NULL,0,D3D11_SDK_VERSION,&device,NULL,&context));
    IDXGIDevice *dx=NULL;
    IDXGIAdapter *adapter=NULL;
    IDXGIFactory *factory=NULL;
    HR(ID3D11Device_QueryInterface(device,&IID_IDXGIDevice,(void **)&dx));
    HR(IDXGIDevice_GetAdapter(dx,&adapter));
    HR(IDXGIAdapter_GetParent(adapter,&IID_IDXGIFactory,(void **)&factory));
    for (unsigned i=0;i<2;i++) {
        windows[i]=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"Window pool check",WS_POPUP|WS_VISIBLE,
            64+360*i,88,Width,Height,NULL,NULL,GetModuleHandleW(NULL),NULL);
        if (!windows[i]) return 2;
        UpdateWindow(windows[i]);
        DXGI_SWAP_CHAIN_DESC desc={0};
        desc.BufferDesc.Width=Width;desc.BufferDesc.Height=Height;
        desc.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count=1;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount=1;desc.OutputWindow=windows[i];desc.Windowed=TRUE;
        desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
        HR(IDXGIFactory_CreateSwapChain(factory,(IUnknown *)device,&desc,&chains[i]));
        ID3D11Texture2D *image=NULL;
        HR(IDXGISwapChain_GetBuffer(chains[i],0,&IID_ID3D11Texture2D,(void **)&image));
        HR(ID3D11Device_CreateRenderTargetView(device,(ID3D11Resource *)image,NULL,&views[i]));
        ID3D11Texture2D_Release(image);
    }
    pump();
    if (present(0,0) || present(1,0)) return 2;
    HR(DwmFlush());
    Sleep(200);
    unsigned first=0,second=0;
    puts("frame,updated,pass,window,expected,tl,tr,centre,bl,br");
    for (unsigned n=1;n<=Frames;n++) {
        for (unsigned i=0;i<2;i++) {
            if (present(i,n)) return 2;
            int a=sample(n,i,1);
            int b=sample(n,i,2);
            if (a==2 || b==2) return 2;
            first+=(unsigned)a; second+=(unsigned)b;
        }
    }
    for (unsigned i=0;i<2;i++) {
        ID3D11RenderTargetView_Release(views[i]);
        IDXGISwapChain_Release(chains[i]);
        DestroyWindow(windows[i]);
    }
    IDXGIFactory_Release(factory);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dx);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    fprintf(stderr,"observations=%u first_mismatch=%u second_mismatch=%u\n",2*Frames,first,second);
    return first || second;
}
