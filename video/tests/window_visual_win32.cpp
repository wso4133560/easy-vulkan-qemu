/* Visible SDR output only. Each row has guest QPC times in microseconds.
 * Run with flip or surface, never during a performance measurement.
 * Optional --stress uses alternating partial updates, bursts and recreation. */
#define _WIN32_WINNT 0x0a00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { HRESULT status=(expr); if (FAILED(status)) { \
    fprintf(stderr,"line=%d status=%08lx\n",__LINE__,(unsigned long)status);return 2; } } while(0)
enum { Width=320, Height=180, Steps=30 };
static HWND windows[2];
static IDXGISwapChain1 *flip[2];
static IDCompositionTarget *target[2];
static IDCompositionVisual *visual[2];
static IDCompositionSurface *surface[2];
static IDCompositionDevice *composition;
static ID3D11Device *device;
static ID3D11DeviceContext *context;
static LARGE_INTEGER freq;
static COLORREF expected[2], halves[2][2];
static bool stress;
static unsigned pixels[Width*Height];
static long long begin,stop,commit;

static long long now()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart/freq.QuadPart*1000000 + t.QuadPart%freq.QuadPart*1000000/freq.QuadPart;
}
static void pump()
{
    MSG msg;
    while (PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static int paint(unsigned i,unsigned n,int side=-1)
{
    unsigned r=i?209:33, g=20+3*n, b=18+((n*71+i*31)%219);
    expected[i]=RGB(r,g,b);
    for (auto &pixel:pixels) pixel=0xff000000u|(r<<16)|(g<<8)|b;
    RECT region={side==1 ? Width/2 : 0,0,side==0 ? Width/2 : Width,Height};
    UINT width=region.right-region.left;
    if (side!=1) halves[i][0]=expected[i];
    if (side!=0) halves[i][1]=expected[i];
    POINT p={};
    ID3D11Texture2D *image=nullptr;
    if (composition) {
        IDXGISurface *dx=nullptr;
        CHECK(surface[i]->BeginDraw(side<0 ? nullptr : &region,__uuidof(IDXGISurface),(void **)&dx,&p));
        CHECK(dx->QueryInterface(__uuidof(ID3D11Texture2D),(void **)&image));
        dx->Release();
    } else {
        p.x=region.left;
        CHECK(flip[i]->GetBuffer(0,__uuidof(ID3D11Texture2D),(void **)&image));
    }
    D3D11_TEXTURE2D_DESC desc={};
    image->GetDesc(&desc);
    if (p.x<0 || p.y<0 || (unsigned)p.x+width>desc.Width || (unsigned)p.y+Height>desc.Height) return 2;
    D3D11_BOX box={(UINT)p.x,(UINT)p.y,0,(UINT)p.x+width,(UINT)p.y+Height,1};
    // One writer in this test process. Communicate the exact valid region
    // independently of the texture allocation dimensions or application name.
    WCHAR value[80];
    if (!stress && (swprintf(value,80,L"%u,%u,%u,%u",box.left,box.top,box.right,box.bottom)<0 ||
        !SetEnvironmentVariableW(L"EVQ_WINDOW_TEST_BOX",value))) return 2;
    context->UpdateSubresource(image,0,&box,pixels,Width*4,0);
    image->Release();
    begin=now();
    if (composition) {
        CHECK(surface[i]->EndDraw());
        stop=now();
        CHECK(composition->Commit());
    } else {
        if (side>=0) {
            DXGI_PRESENT_PARAMETERS params={};
            params.DirtyRectsCount=1;
            params.pDirtyRects=&region;
            CHECK(flip[i]->Present1(0,0,&params));
        } else CHECK(flip[i]->Present(0,0));
        stop=now();
    }
    commit=now();
    return 0;
}
static int sample(unsigned n,unsigned changed,unsigned pass)
{
    static const POINT points[]={{16,16},{Width-17,16},{Width/2,Height/2},
                                {16,Height-17},{Width-17,Height-17}};
    CHECK(DwmFlush());
    pump();
    HDC desktop=GetDC(nullptr);
    if (!desktop) return 2;
    HDC memory=CreateCompatibleDC(desktop);
    HBITMAP bitmap=CreateCompatibleBitmap(desktop,360+Width,Height);
    HGDIOBJ old=memory && bitmap ? SelectObject(memory,bitmap) : nullptr;
    if (!old || old==HGDI_ERROR) return 2;
    POINT p[2]={};
    for (unsigned i=0;i<2;i++) if (!ClientToScreen(windows[i],&p[i])) return 2;
    if (p[1].x-p[0].x!=360 || p[1].y!=p[0].y) return 2;
    // One desktop capture for both windows. Ten separate desktop GetPixel
    // calls could span several refreshes and mimic tearing.
    long long first=now();
    if (!BitBlt(memory,0,0,360+Width,Height,desktop,p[0].x,p[0].y,SRCCOPY) || !GdiFlush()) return 2;
    long long last=now();
    int mismatch=0;
    for (unsigned i=0;i<2;i++) {
        printf("%u,%u,%u,%u,%lu",n,changed,pass,i,(unsigned long)expected[i]);
        if (stress) printf(",%lu,%lu",(unsigned long)halves[i][0],(unsigned long)halves[i][1]);
        for (POINT point:points) {
            COLORREF c=GetPixel(memory,point.x+360*i,point.y);
            if (c==CLR_INVALID) return 2;
            printf(",%lu",(unsigned long)c);
            if (c!=halves[i][point.x>=Width/2]) mismatch=1;
        }
        printf(",%lld,%lld,%lld,%lld,%lld\n",begin,stop,commit,first,last);
    }
    SelectObject(memory,old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr,desktop);
    return mismatch;
}

int main(int argc,char **argv)
{
    if (argc<2 || (strcmp(argv[1],"flip") && strcmp(argv[1],"surface"))) return 2;
    const bool dc=!strcmp(argv[1],"surface");
    stress=argc>=3 && !strcmp(argv[2],"--stress");
    SetProcessDPIAware();
    if (!QueryPerformanceFrequency(&freq) || GetSystemMetrics(SM_CXSCREEN)<780 ||
        GetSystemMetrics(SM_CYSCREEN)<300) return 2;
    CHECK(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                         nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
    IDXGIDevice *dx=nullptr;
    IDXGIAdapter *adapter=nullptr;
    IDXGIFactory2 *factory=nullptr;
    CHECK(device->QueryInterface(__uuidof(IDXGIDevice),(void **)&dx));
    CHECK(dx->GetAdapter(&adapter));
    CHECK(adapter->GetParent(__uuidof(IDXGIFactory2),(void **)&factory));
    if (dc) CHECK(DCompositionCreateDevice(dx,__uuidof(IDCompositionDevice),(void **)&composition));
    for (unsigned i=0;i<2;i++) {
        windows[i]=CreateWindowExW(WS_EX_TOPMOST|(dc?WS_EX_NOREDIRECTIONBITMAP:0),
            L"STATIC",L"Window handoff check",WS_POPUP|WS_VISIBLE,
            64+360*i,88,Width,Height,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if (!windows[i]) return 2;
        UpdateWindow(windows[i]);
        if (dc) {
            CHECK(composition->CreateTargetForHwnd(windows[i],TRUE,&target[i]));
            CHECK(composition->CreateVisual(&visual[i]));
            CHECK(composition->CreateSurface(Width,Height,DXGI_FORMAT_B8G8R8A8_UNORM,
                  DXGI_ALPHA_MODE_IGNORE,&surface[i]));
            CHECK(visual[i]->SetContent(surface[i]));
            CHECK(target[i]->SetRoot(visual[i]));
        } else {
            DXGI_SWAP_CHAIN_DESC1 desc={};
            desc.Width=Width;desc.Height=Height;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count=1;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount=2;desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            CHECK(factory->CreateSwapChainForHwnd(device,windows[i],&desc,nullptr,nullptr,&flip[i]));
        }
    }
    pump();
    if (paint(0,0) || paint(1,0)) return 2;
    CHECK(DwmFlush());
    Sleep(200);
    unsigned mismatches[3]={};
    if (stress) {
        puts("frame,updated,pass,window,expected,left,right,tl,tr,centre,bl,br,begin,stop,commit,first,last");
        for (unsigned epoch=0;epoch<4;epoch++) {
            for (unsigned burst=0;burst<5;burst++) {
                // No desktop flush between the 16 updates. Each side has its
                // own colour history, including the untouched half-window.
                for (unsigned j=0;j<8;j++) {
                    unsigned n=1+(epoch*40+burst*8+j)%70;
                    for (unsigned i=0;i<2;i++)
                        if (paint(i,n,(j+i)%2)) return 2;
                }
                CHECK(DwmFlush());
                Sleep(120);
                int rc=sample(epoch,burst,3);
                if (rc==2) return 2;
                mismatches[2]+=rc;
            }
            // Submit once more immediately before release or resize.
            for (unsigned i=0;i<2;i++) {
                if (paint(i,epoch+1)) return 2;
                if (epoch==3) continue;
                if (dc) {
                    IDCompositionSurface *replacement=nullptr;
                    CHECK(composition->CreateSurface(Width,Height,DXGI_FORMAT_B8G8R8A8_UNORM,
                          DXGI_ALPHA_MODE_IGNORE,&replacement));
                    CHECK(visual[i]->SetContent(replacement));
                    surface[i]->Release();
                    surface[i]=replacement;
                } else {
                    CHECK(flip[i]->ResizeBuffers(2,Width,Height,DXGI_FORMAT_B8G8R8A8_UNORM,0));
                }
                if (paint(i,0)) return 2;
            }
        }
    } else {
        puts("frame,updated,pass,window,expected,tl,tr,centre,bl,br,begin,stop,commit,first,last");
        for (unsigned n=1;n<=Steps;n++) {
            for (unsigned i=0;i<2;i++) {
                if (paint(i,n)) return 2;
                for (unsigned k=0;k<3;k++) {
                    if (k==2) Sleep(110);
                    int rc=sample(n,i,k+1);
                    if (rc==2) return 2;
                    mismatches[k]+=rc;
                }
            }
        }
    }
    for (unsigned i=0;i<2;i++) {
        if (dc) {
            target[i]->Release();visual[i]->Release();surface[i]->Release();
        } else flip[i]->Release();
        DestroyWindow(windows[i]);
    }
    if (composition) composition->Release();
    factory->Release();adapter->Release();dx->Release();context->Release();device->Release();
    fprintf(stderr,"steps=%u first=%u second=%u settled=%u\n",stress?20:2*Steps,mismatches[0],mismatches[1],mismatches[2]);
    return mismatches[2]!=0;
}
