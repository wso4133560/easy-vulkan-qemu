/* A normal Win32 D3D11 client. An all-black clear cannot satisfy the draw oracle. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIDTH 64
#define HEIGHT 48
#define TRY(expr) do { HRESULT hr_ = (expr); if (FAILED(hr_)) { \
    fprintf(stderr, "FAIL %s HRESULT=0x%08lx\n", #expr, (unsigned long)hr_); goto done; } } while (0)
#define RELEASE(ptr) do { if (ptr) IUnknown_Release((IUnknown *)(ptr)); } while (0)

static const char shader[] =
    "float4 vs(uint i:SV_VertexID):SV_Position {"
    " float2 uv=float2((i<<1)&2,i&2); return float4(uv*float2(2,-2)+float2(-1,1),0,1); }"
    "float4 ps(float4 p:SV_Position):SV_Target {"
    " return float4(p.x < 32 ? 1:0,p.y < 24 ? 1:0,1,1); }";

static HRESULT compile(const char *entry, const char *target, ID3DBlob **blob) {
    ID3DBlob *message = NULL;
    HRESULT hr = D3DCompile(shader, sizeof(shader)-1, "draw.hlsl", NULL, NULL, entry, target,
                            D3DCOMPILE_ENABLE_STRICTNESS, 0, blob, &message);
    if (message) {
        fwrite(ID3D10Blob_GetBufferPointer(message), 1, ID3D10Blob_GetBufferSize(message), stderr);
        ID3D10Blob_Release(message);
    }
    return hr;
}

static void module(const char *name) {
    char path[MAX_PATH];
    HMODULE dll = GetModuleHandleA(name);
    if (dll && GetModuleFileNameA(dll, path, sizeof(path)))
        printf("module %s %s\n", name, path);
}

int main(void) {
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    ID3D11Texture2D *rt = NULL, *staging = NULL;
    ID3D11RenderTargetView *view = NULL;
    ID3DBlob *vsCode = NULL, *psCode = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11RasterizerState *raster = NULL;
    D3D_FEATURE_LEVEL chosen, levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    DXGI_ADAPTER_DESC desc;
    D3D11_TEXTURE2D_DESC tex = {0};
    D3D11_RASTERIZER_DESC rs = {0};
    D3D11_VIEWPORT vp = {0, 0, WIDTH, HEIGHT, 0, 1};
    D3D11_MAPPED_SUBRESOURCE mapped = {0};
    const float clear[] = {0, 0, 0, 0};
    uint32_t hash = UINT32_C(2166136261);
    unsigned mismatches = 0;
    int result = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    module("d3d11.dll");
    module("dxgi.dll");
    TRY(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, ARRAYSIZE(levels),
                          D3D11_SDK_VERSION, &device, &chosen, &context));
    TRY(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi));
    TRY(IDXGIDevice_GetAdapter(dxgi, &adapter));
    TRY(IDXGIAdapter_GetDesc(adapter, &desc));
    char description[512] = {0};
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, description, sizeof(description), NULL, NULL);
    printf("adapter=%s vendor=%04x device=%04x feature_level=0x%x\n",
           description, desc.VendorId, desc.DeviceId, chosen);
    TRY(compile("vs", "vs_4_0", &vsCode));
    TRY(compile("ps", "ps_4_0", &psCode));
    TRY(ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(vsCode),
                                       ID3D10Blob_GetBufferSize(vsCode), NULL, &vs));
    TRY(ID3D11Device_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(psCode),
                                      ID3D10Blob_GetBufferSize(psCode), NULL, &ps));
    tex.Width = WIDTH;
    tex.Height = HEIGHT;
    tex.MipLevels = tex.ArraySize = tex.SampleDesc.Count = 1;
    tex.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex.BindFlags = D3D11_BIND_RENDER_TARGET;
    TRY(ID3D11Device_CreateTexture2D(device, &tex, NULL, &rt));
    TRY(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)rt, NULL, &view));
    tex.Usage = D3D11_USAGE_STAGING;
    tex.BindFlags = 0;
    tex.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    TRY(ID3D11Device_CreateTexture2D(device, &tex, NULL, &staging));
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    TRY(ID3D11Device_CreateRasterizerState(device, &rs, &raster));
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &view, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(context, view, clear);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ID3D11DeviceContext_Draw(context, 3, 0);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)rt);
    TRY(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped));
    for (unsigned y = 0; y < HEIGHT; ++y) {
        const unsigned char *row = (const unsigned char *)mapped.pData + y * mapped.RowPitch;
        for (unsigned x = 0; x < WIDTH; ++x) {
            const unsigned char expected[] = { x < WIDTH/2 ? 255 : 0, y < HEIGHT/2 ? 255 : 0, 255, 255 };
            const unsigned char *p = row + 4*x;
            if (memcmp(p, expected, 4) != 0) {
                if (mismatches == 0) printf("first_mismatch=%u,%u rgba=%u,%u,%u,%u\n", x,y,p[0],p[1],p[2],p[3]);
                ++mismatches;
            }
            for (int c = 0; c < 4; ++c) hash = (hash ^ p[c]) * UINT32_C(16777619);
        }
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    printf("pixels=%d mismatches=%u fnv1a32=%08x %s\n", WIDTH*HEIGHT, mismatches, hash, mismatches ? "FAIL" : "PASS");
    result = mismatches != 0;
done:
    RELEASE(raster); RELEASE(ps); RELEASE(vs); RELEASE(psCode); RELEASE(vsCode);
    RELEASE(view); RELEASE(staging); RELEASE(rt); RELEASE(adapter); RELEASE(dxgi);
    RELEASE(context); RELEASE(device);
    return result;
}
