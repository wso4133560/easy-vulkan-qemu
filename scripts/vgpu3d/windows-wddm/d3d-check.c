/* Build with UCRT64 gcc -static d3d-check.c -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47.
 * Explicit adapter selection, no WARP fallback. */
#define COBJMACROS
#include <d3d11.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <d3dcompiler.h>

static HRESULT setup_shaders(ID3D11Device *device,ID3D11DeviceContext *ctx)
{
    const char *source=
        "float4 vs(uint i:SV_VertexID):SV_Position {"
        "return float4(i==1?3:-1,i==2?-3:1,0.5,1);}"
        "float4 ps(float4 p:SV_Position):SV_Target {"
        "return float4(p.x<128?1:0,p.y<128?1:0,0,1);}";
    ID3DBlob *vs=NULL,*ps=NULL;
    ID3D11VertexShader *vertex=NULL;
    ID3D11PixelShader *pixel=NULL;
    HRESULT hr=D3DCompile(source,strlen(source),NULL,NULL,NULL,"vs","vs_5_0",0,0,&vs,NULL);
    if (FAILED(hr)) goto done;
    hr=D3DCompile(source,strlen(source),NULL,NULL,NULL,"ps","ps_5_0",0,0,&ps,NULL);
    if (FAILED(hr)) goto done;
    hr=ID3D11Device_CreateVertexShader(device,ID3D10Blob_GetBufferPointer(vs),
                                     ID3D10Blob_GetBufferSize(vs),NULL,&vertex);
    if (FAILED(hr)) goto done;
    hr=ID3D11Device_CreatePixelShader(device,ID3D10Blob_GetBufferPointer(ps),
                                    ID3D10Blob_GetBufferSize(ps),NULL,&pixel);
    if (FAILED(hr)) goto done;
    ID3D11DeviceContext_VSSetShader(ctx,vertex,NULL,0);
    ID3D11DeviceContext_PSSetShader(ctx,pixel,NULL,0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx,D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_VIEWPORT viewport={0,0,256,256,0,1};
    ID3D11DeviceContext_RSSetViewports(ctx,1,&viewport);
done:
    if (vertex) ID3D11VertexShader_Release(vertex);
    if (pixel) ID3D11PixelShader_Release(pixel);
    if (vs) ID3D10Blob_Release(vs);
    if (ps) ID3D10Blob_Release(ps);
    return hr;
}

static int check_texture(ID3D11Device *device,ID3D11DeviceContext *ctx,unsigned seconds,BOOL draw)
{
    ID3D11Texture2D *rt=NULL,*staging=NULL;
    ID3D11RenderTargetView *view=NULL;
    D3D11_TEXTURE2D_DESC desc={.Width=256,.Height=256,.MipLevels=1,.ArraySize=1,
        .Format=DXGI_FORMAT_R8G8B8A8_UNORM,.SampleDesc={1,0},
        .Usage=D3D11_USAGE_DEFAULT,.BindFlags=D3D11_BIND_RENDER_TARGET};
    HRESULT hr=ID3D11Device_CreateTexture2D(device,&desc,NULL,&rt);
    if (FAILED(hr)) goto done;
    hr=ID3D11Device_CreateRenderTargetView(device,(ID3D11Resource *)rt,NULL,&view);
    if (FAILED(hr)) goto done;
    desc.Usage=D3D11_USAGE_STAGING;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    desc.BindFlags=0;
    hr=ID3D11Device_CreateTexture2D(device,&desc,NULL,&staging);
    if (FAILED(hr)) goto done;
    if (draw) {
        hr=setup_shaders(device,ctx);
        if (FAILED(hr)) goto done;
        ID3D11DeviceContext_OMSetRenderTargets(ctx,1,&view,NULL);
    }
    const ULONGLONG start=GetTickCount64();
    unsigned pass=0;
    do {
        const float rgba[]={pass%2?0:1,pass%2?1:0,1,1};
        const uint32_t expected=pass%2?0xffffff00u:0xffff00ffu;
        ID3D11DeviceContext_ClearRenderTargetView(ctx,view,rgba);
        if (draw) ID3D11DeviceContext_Draw(ctx,3,0);
        ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource *)staging,(ID3D11Resource *)rt);
        D3D11_MAPPED_SUBRESOURCE map={0};
        hr=ID3D11DeviceContext_Map(ctx,(ID3D11Resource *)staging,0,D3D11_MAP_READ,0,&map);
        if (FAILED(hr)) goto done;
        unsigned errors=0;
        for (unsigned y=0;y<desc.Height;y++) {
            const uint32_t *row=(const uint32_t *)((const char *)map.pData+y*map.RowPitch);
            for (unsigned x=0;x<desc.Width;x++) {
                const uint32_t pattern=0xff000000u | (x<128?255u:0u) | (y<128?0xff00u:0u);
                errors+=row[x]!=(draw?pattern:expected);
            }
        }
        ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource *)staging,0);
        if (draw && (pass<2 || errors))
            printf("draw pass=%u quadrants=4 pixels=65536 errors=%u\n",pass,errors);
        else if (pass<2 || errors)
            printf("texture pass=%u expected=%08x pixels=65536 errors=%u\n",pass,expected,errors);
        if (errors) { hr=E_FAIL; break; }
        pass++;
    } while (pass<2 || GetTickCount64()-start<seconds*1000ULL);
    if (SUCCEEDED(hr)) printf("D3D_PASS frames=%u elapsed_ms=%llu\n",pass,GetTickCount64()-start);
done:
    if (view) ID3D11RenderTargetView_Release(view);
    if (rt) ID3D11Texture2D_Release(rt);
    if (staging) ID3D11Texture2D_Release(staging);
    printf("texture readback hr=0x%08lx\n",hr);
    return FAILED(hr)?4:0;
}
int main(int argc,char **argv)
{
    setvbuf(stdout,NULL,_IONBF,0);
    IDXGIFactory1 *factory=NULL;
    HRESULT hr=CreateDXGIFactory1(&IID_IDXGIFactory1,(void **)&factory);
    if (FAILED(hr)) { printf("DXGI factory=0x%08lx\n",hr); return 1; }
    int result=2;
    IDXGIAdapter1 *adapter;
    for (UINT i=0; IDXGIFactory1_EnumAdapters1(factory,i,&adapter)==S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc={0};
        hr=IDXGIAdapter1_GetDesc1(adapter,&desc);
        printf("adapter=%u vendor=%04x device=%04x flags=%x hr=0x%08lx\n",
            i,desc.VendorId,desc.DeviceId,desc.Flags,hr);
        fflush(stdout);
        if (SUCCEEDED(hr) && desc.VendorId==0x1af4 && desc.DeviceId==0x1050 &&
            !(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) {
            ID3D11Device *device=NULL;
            ID3D11DeviceContext *context=NULL;
            D3D_FEATURE_LEVEL level=0;
            hr=D3D11CreateDevice((IDXGIAdapter *)adapter,D3D_DRIVER_TYPE_UNKNOWN,NULL,0,
                                 NULL,0,D3D11_SDK_VERSION,&device,&level,&context);
            printf("D3D11CreateDevice hr=0x%08lx feature_level=0x%x\n",hr,level);
            fflush(stdout);
            result=SUCCEEDED(hr)?check_texture(device,context,
                argc==2 && (!strcmp(argv[1],"--repeat") || !strcmp(argv[1],"--draw-repeat")) ? 16 : 0,
                argc==2 && (!strcmp(argv[1],"--draw") || !strcmp(argv[1],"--draw-repeat"))):3;
            if (context) ID3D11DeviceContext_Release(context);
            if (device) ID3D11Device_Release(device);
        }
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    return result;
}
