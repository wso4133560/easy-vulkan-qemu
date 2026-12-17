/* Interactive WDDM tests. Never fall back to a different guest adapter. */
#define main offscreen_main
#include "d3d-check.c"
#undef main
#define TRY(x) do { HRESULT hr_=(x); if (FAILED(hr_)) {printf("FAIL %s hr=%08lx\n",#x,hr_); return 1;} } while(0)
static ID3D11Device *dev;
static ID3D11DeviceContext *dc;
static IDXGIFactory1 *factory;
static int init(void)
{
    TRY(CreateDXGIFactory1(&IID_IDXGIFactory1,(void**)&factory));
    IDXGIAdapter1 *adapter=NULL;
    for (UINT i=0;IDXGIFactory1_EnumAdapters1(factory,i,&adapter)==S_OK;i++) {
        DXGI_ADAPTER_DESC1 d={0};
        TRY(IDXGIAdapter1_GetDesc1(adapter,&d));
        if(d.VendorId==0x1af4 && d.DeviceId==0x1050 && !(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) {
            D3D_FEATURE_LEVEL level;
            TRY(D3D11CreateDevice((IDXGIAdapter *)adapter,D3D_DRIVER_TYPE_UNKNOWN,NULL,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,NULL,0,D3D11_SDK_VERSION,&dev,&level,&dc));
            printf("adapter=1af4:1050 pid=%lu feature=%x\n",GetCurrentProcessId(),level);
            IDXGIAdapter1_Release(adapter);
            return 0;
        }
        IDXGIAdapter1_Release(adapter);
    }
    return 2;
}
static int read_pattern(ID3D11Texture2D *tex)
{
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(tex,&desc);
    if(desc.Width!=256 || desc.Height!=256 || desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM) return 3;
    desc.Usage=D3D11_USAGE_STAGING;
    desc.BindFlags=desc.MiscFlags=0;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stage=NULL;
    TRY(ID3D11Device_CreateTexture2D(dev,&desc,NULL,&stage));
    ID3D11DeviceContext_CopyResource(dc,(ID3D11Resource*)stage,(ID3D11Resource*)tex);
    D3D11_MAPPED_SUBRESOURCE map;
    TRY(ID3D11DeviceContext_Map(dc,(ID3D11Resource*)stage,0,D3D11_MAP_READ,0,&map));
    unsigned errors=0;
    for(unsigned y=0;y<256;y++) {
        const uint32_t *row=(const uint32_t*)((const char*)map.pData+y*map.RowPitch);
        for(unsigned x=0;x<256;x++) errors+=row[x]!=(0xff000000u|(x<128?0xff0000u:0u)|(y<128?0xff00u:0u));
    }
    printf("readback pixels=65536 errors=%u\n",errors);
    ID3D11DeviceContext_Unmap(dc,(ID3D11Resource*)stage,0);
    ID3D11Texture2D_Release(stage);
    return errors?4:0;
}
static int draw(ID3D11Texture2D *tex)
{
    ID3D11RenderTargetView *view=NULL;
    TRY(ID3D11Device_CreateRenderTargetView(dev,(ID3D11Resource*)tex,NULL,&view));
    ID3D11DeviceContext_OMSetRenderTargets(dc,1,&view,NULL);
    const float clear[]={0,0,1,1};
    ID3D11DeviceContext_ClearRenderTargetView(dc,view,clear);
    ID3D11DeviceContext_Draw(dc,3,0);
    ID3D11DeviceContext_OMSetRenderTargets(dc,0,NULL,NULL);
    ID3D11RenderTargetView_Release(view);
    return 0;
}
static int share(const char *object)
{
    ID3D11Texture2D *tex=NULL;
    if(object) {
        HANDLE h=(HANDLE)(uintptr_t)strtoull(object,NULL,16);
        TRY(ID3D11Device_OpenSharedResource(dev,h,&IID_ID3D11Texture2D,(void**)&tex));
        printf("child opened texture\n");
        int rc=read_pattern(tex);
        ID3D11Texture2D_Release(tex);
        return rc;
    }
    D3D11_TEXTURE2D_DESC desc={.Width=256,.Height=256,.MipLevels=1,.ArraySize=1,
        .Format=DXGI_FORMAT_B8G8R8A8_UNORM,.SampleDesc={1,0},.MiscFlags=D3D11_RESOURCE_MISC_SHARED,
        .BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE};
    TRY(ID3D11Device_CreateTexture2D(dev,&desc,NULL,&tex));
    IDXGIResource *res=NULL;
    TRY(ID3D11Texture2D_QueryInterface(tex,&IID_IDXGIResource,(void**)&res));
    HANDLE shared=NULL;
    TRY(IDXGIResource_GetSharedHandle(res,&shared));
    if(!shared || draw(tex) || read_pattern(tex)) return 5;
    char path[MAX_PATH],line[2*MAX_PATH];
    if (!GetModuleFileNameA(NULL,path,MAX_PATH)) return 6;
    snprintf(line,sizeof(line),"\"%s\" child %llx",path,(unsigned long long)(uintptr_t)shared);
    STARTUPINFOA si={.cb=sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(path,line,NULL,NULL,TRUE,0,NULL,NULL,&si,&pi)) return 7;
    DWORD rc=8;
    if (WaitForSingleObject(pi.hProcess,60000)==WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess,&rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    IDXGIResource_Release(res);
    ID3D11Texture2D_Release(tex);
    printf("SHARE child exit=%lu\n",rc);
    return (int)rc;
}
static int present(int pace)
{
    HWND wnd=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"EVQ Venus",WS_POPUP|WS_VISIBLE,
        80,80,256,256,NULL,NULL,GetModuleHandleW(NULL),NULL);
    if (!wnd) return 9;
    DXGI_SWAP_CHAIN_DESC desc={.BufferDesc={.Width=256,.Height=256,.Format=DXGI_FORMAT_B8G8R8A8_UNORM},
        .SampleDesc={1,0},.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT,.BufferCount=2,
        .OutputWindow=wnd,.Windowed=TRUE,.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD};
    IDXGISwapChain *chain=NULL;
    TRY(IDXGIFactory1_CreateSwapChain(factory,(IUnknown*)dev,&desc,&chain));
    printf("DXGI swapchain created\n");
    LARGE_INTEGER freq,begin,now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&begin);
    const unsigned motion=pace?360:80;
    for (unsigned i=0;i<motion+(pace?25:0);i++) {
        MSG m;
        int advance=i<=motion;
        ULONGLONG timeout=GetTickCount64()+6000;
        do {
            while(PeekMessageW(&m,NULL,0,0,PM_REMOVE)) {
                if (m.message==WM_KEYDOWN && m.wParam==VK_F8 && !(m.lParam & (1L<<30))) advance=1;
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (!advance) MsgWaitForMultipleObjects(0,NULL,FALSE,20,QS_ALLINPUT);
        } while (!advance && GetTickCount64()<timeout);
        if (!advance) { printf("PACE input timeout frame=%u\n",i); return 13; }
        ID3D11Texture2D *tex=NULL;
        TRY(IDXGISwapChain_GetBuffer(chain,0,&IID_ID3D11Texture2D,(void**)&tex));
        /* Leave a moving blue strip to distinguish a live stream from a repeated frame. */
        const float edge=i<motion ? 4.0f*(i%16) : 80.0f+16.0f*((i-motion)%2);
        D3D11_VIEWPORT vp={edge,0,256-edge,256,0,1};
        ID3D11DeviceContext_RSSetViewports(dc,1,&vp);
        if (draw(tex)) return 10;
        ID3D11Texture2D_Release(tex);
        HRESULT r=IDXGISwapChain_Present(chain,0,0);
        if(i==0 || r!=S_OK) printf("Present frame=%u hr=%08lx\n",i,r);
        if(r!=S_OK) return 11;
        if (!pace) Sleep(100);
        else if (i<motion) {
            // Cap the producer at 60 Hz without accumulating Sleep jitter.
            for (;;) {
                QueryPerformanceCounter(&now);
                if ((now.QuadPart-begin.QuadPart)*60 >= freq.QuadPart*(i+1)) break;
                Sleep(1);
            }
            if (i+1==motion)
                printf("PACE motion=%u ms=%.3f\n",motion,
                       (now.QuadPart-begin.QuadPart)*1000.0/freq.QuadPart);
        } else if (i==motion+24) Sleep(400);
    }
    IDXGISwapChain_Release(chain);
    DestroyWindow(wnd);
    if (pace) printf("PACE inputs=24\n");
    else printf("DXGI_PRESENT count=80 edge_period=16\n");
    return 0;
}
int main(int argc,char **argv)
{
    setvbuf(stdout,NULL,_IONBF,0);
    for (DWORD i=0;i<16;i++) {
        DISPLAY_DEVICEA display={.cb=sizeof(display)};
        DEVMODEA mode={.dmSize=sizeof(mode)};
        if (!EnumDisplayDevicesA(NULL,i,&display,0)) break;
        if (EnumDisplaySettingsA(display.DeviceName,ENUM_CURRENT_SETTINGS,&mode))
            printf("DISPLAY name=%s id=%.22s primary=%u origin=%ld,%ld size=%lux%lu\n",
                   display.DeviceName,display.DeviceID,!!(display.StateFlags&DISPLAY_DEVICE_PRIMARY_DEVICE),
                   mode.dmPosition.x,mode.dmPosition.y,mode.dmPelsWidth,mode.dmPelsHeight);
    }
    if (argc==2 && !strcmp(argv[1],"displays")) return 0;
    if (!((argc==2 && (!strcmp(argv[1],"window") || !strcmp(argv[1],"pace") || !strcmp(argv[1],"share"))) ||
          (argc==3 && !strcmp(argv[1],"child"))) || init()) return 12;
    if(argc==2) TRY(setup_shaders(dev,dc));
    int rc=!strcmp(argv[1],"pace")?present(1):
        !strcmp(argv[1],"window")?present(0):share(argc==3?argv[2]:NULL);
    ID3D11DeviceContext_ClearState(dc);
    ID3D11DeviceContext_Release(dc);
    ID3D11Device_Release(dev);
    IDXGIFactory1_Release(factory);
    return rc;
}
