/* Optional D3D11 shader consumer. Render NV12 bytes to a packed R32_UINT
 * texture, then compare the same per-frame SHA as the decoder readback. */
#include <d3dcompiler.h>
typedef struct {
    ID3D11ComputeShader *shaders[SURFACES];
    BOOL persistent, bound;
    ID3D11Texture2D *output;
    ID3D11UnorderedAccessView *uav;
    ID3D11ShaderResourceView *views[SURFACES][2];
} plane_reader;

static void plane_close(plane_reader *p)
{
    for (UINT i = 0; i < SURFACES; ++i)
        for (UINT k = 0; k < 2; ++k)
            if (p->views[i][k]) ID3D11ShaderResourceView_Release(p->views[i][k]);
    if (p->uav) ID3D11UnorderedAccessView_Release(p->uav);
    if (p->output) ID3D11Texture2D_Release(p->output);
    for (UINT i = 0; i < SURFACES; ++i)
        if (p->shaders[i]) ID3D11ComputeShader_Release(p->shaders[i]);
}

static int plane_open(plane_reader *p, ID3D11Device *dev, ID3D11Texture2D *array,
                      D3D11_TEXTURE2D_DESC *staging, BOOL persistent)
{
    static const char hlsl[] =
        "Texture2DArray<float> yPlane : register(YSLOT);"
        "Texture2DArray<float2> uvPlane : register(UVSLOT);"
        "RWTexture2D<uint> dst : register(u0);"
        "[numthreads(8,8,1)] void main(uint3 t:SV_DispatchThreadID){"
        " if(t.x>=320 || t.y>=1080) return;"
        " uint x=t.x*4, y=t.y;"
        " float4 v;"
        " if (y<720) {"
        "   v=float4(yPlane.Load(int4(x,y,0,0)), yPlane.Load(int4(x+1,y,0,0)),"
        "            yPlane.Load(int4(x+2,y,0,0)), yPlane.Load(int4(x+3,y,0,0)));"
        " } else {"
        "   v=float4(uvPlane.Load(int4(x/2,y-720,0,0)), uvPlane.Load(int4(x/2+1,y-720,0,0)));"
        " }"
        " uint4 b=(uint4)round(v*255.0);"
        " dst[t.xy]=b.x|(b.y<<8)|(b.z<<16)|(b.w<<24);"
        "}";
    ID3DBlob *code = NULL, *errors = NULL;
    int ok = 0;
    p->persistent = persistent;
    for (UINT i = 0; i < SURFACES; ++i) {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc = {
            .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
            .Texture2DArray = {.MipLevels = 1, .FirstArraySlice = i, .ArraySize = 1},
        };
        for (UINT k = 0; k < 2; ++k) {
            desc.Format = k ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
            CHECK(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)array, &desc, &p->views[i][k]));
        }
    }
    /* Decoder arrays can reject an SRV spanning multiple layers. Use one
     * Y/UV pair per layer and keep all 28 slots bound. Select the layer by
     * changing only the shader, so a new bind cannot hide stale content. */
    for (UINT i = 0; i < (persistent ? SURFACES : 1); ++i) {
        char y[16], uv[16];
        snprintf(y, sizeof(y), "t%u", 2 * i);
        snprintf(uv, sizeof(uv), "t%u", 2 * i + 1);
        const D3D_SHADER_MACRO defs[] = {{"YSLOT", y}, {"UVSLOT", uv}, {NULL, NULL}};
        CHECK(D3DCompile(hlsl, sizeof(hlsl) - 1, "planes", defs, NULL, "main", "cs_5_0",
                         D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors));
        CHECK(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(code),
              ID3D10Blob_GetBufferSize(code), NULL, &p->shaders[i]));
        ID3D10Blob_Release(code);
        code = NULL;
        if (errors) ID3D10Blob_Release(errors);
        errors = NULL;
    }
    staging->Width = WIDTH / 4;
    staging->Height = HEIGHT * 3 / 2;
    staging->Format = DXGI_FORMAT_R32_UINT;
    staging->ArraySize = 1;
    staging->BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    CHECK(ID3D11Device_CreateTexture2D(dev, staging, NULL, &p->output));
    CHECK(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)p->output, NULL, &p->uav));
    ok = 1;
done:
    if (errors) {
        fprintf(stderr, "%s\n", (const char *)ID3D10Blob_GetBufferPointer(errors));
        ID3D10Blob_Release(errors);
    }
    if (code) ID3D10Blob_Release(code);
    return ok;
}

static void plane_draw(plane_reader *p, ID3D11DeviceContext *ctx, UINT i)
{
    ID3D11UnorderedAccessView *none = NULL;
    ID3D11DeviceContext_CSSetShader(ctx, p->shaders[p->persistent ? i : 0], NULL, 0);
    if (!p->persistent) {
        ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 2, p->views[i]);
    } else if (!p->bound) {
        for (UINT j = 0; j < SURFACES; ++j)
            ID3D11DeviceContext_CSSetShaderResources(ctx, 2 * j, 2, p->views[j]);
        p->bound = TRUE;
    }
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &p->uav, NULL);
    ID3D11DeviceContext_Dispatch(ctx, WIDTH / 32, (HEIGHT * 3 / 2 + 7) / 8, 1);
    if (!p->persistent) {
        ID3D11ShaderResourceView *empty[2] = {0};
        ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 2, empty);
    }
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &none, NULL);
    ID3D11DeviceContext_CSSetShader(ctx, NULL, NULL, 0);
}
