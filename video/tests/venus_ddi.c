#include <dxva.h>
#include "triton.h"
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
BOOL vgpuAv1HostSupported(void) { return FALSE; }
/* This test calls the DDI from a Windows application, outside the UMD.
 * The outer D3D11 runtime does not expose DXVK's private interface. */
BOOL vgpuAv1Adapter(PTRITON_DEVICE d, void **instance, void **physical)
{
    (void)d;
    (void)instance;
    (void)physical;
    return FALSE;
}

#define WIDTH 1280
#define HEIGHT 720
#define SURFACES 32
#define FRAME_BYTES (WIDTH * HEIGHT * 3 / 2)
#define CHECK(x) do { HRESULT result=(x); if (FAILED(result)) { \
    fprintf(stderr,"%s: 0x%08lX\n",#x,(unsigned long)result); goto done; \
} } while (0)
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"failed: %s\n",#x); goto done; } } while (0)

void APIENTRY tritonCheckFormatSupport(D3D10DDI_HDEVICE device, DXGI_FORMAT format, UINT *support)
{
    (void)device;
    (void)format;
    *support = 0;
}

int main(int argc, char **argv)
{
    char *end = NULL;
    unsigned long loops = argc == 4 ? strtoul(argv[3], &end, 10) : 1;
    if ((argc != 3 && argc != 4) || !loops || loops > 16 || (end && *end)) {
        fputs("usage: ddi-harness.exe captured-submit.bin output.nv12 [loops]\n", stderr);
        return 2;
    }

    int failure = 1;
    FILE *input = fopen(argv[1],"rb"), *output = fopen(argv[2],"wb");
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11Texture2D *textures[SURFACES] = {0}, *staging = NULL;
    TRITON_DEVICE triton = {0};
    TRITON_RESOURCE texture_resources[SURFACES] = {{0}};
    D3D10DDI_HDEVICE handle = {&triton};
    D3DWDDM2_1DDI_VIDEODEVICEFUNCS video = {0};
    D3DWDDM2_1DDI_VIDEO_INPUT video_input = {FALSE, &video};
    D3DWDDM2_1DDI_VIDEO_OUTPUT video_output = {0};
    D3D11_1DDI_HDECODE decoder = {0};
    BOOL decoder_created = FALSE;
    D3D11_1DDI_HVIDEODECODEROUTPUTVIEW views[SURFACES] = {{0}};
    UINT views_created = 0;
    unsigned submitted = 0, shown = 0;
    BYTE *bits = malloc(4 * 1024 * 1024);
    REQUIRE(input && output && bits);
    REQUIRE(vgpuAv1Configure(&triton));
    CHECK(CreateDXGIFactory1(&IID_IDXGIFactory1,(void **)&factory));
    CHECK(IDXGIFactory1_EnumAdapters1(factory,0,&adapter));
    DXGI_ADAPTER_DESC1 adapter_desc;
    CHECK(IDXGIAdapter1_GetDesc1(adapter,&adapter_desc));
    REQUIRE(adapter_desc.VendorId == 0x1af4 && adapter_desc.DeviceId == 0x1050);
    printf("adapter=0x%04x:0x%04x\n", adapter_desc.VendorId, adapter_desc.DeviceId);
    CHECK(D3D11CreateDevice((IDXGIAdapter *)adapter,D3D_DRIVER_TYPE_UNKNOWN,NULL,0,
                            NULL,0,D3D11_SDK_VERSION,&device,NULL,&context));
    CHECK(ID3D11DeviceContext_QueryInterface(context,&IID_ID3D11DeviceContext1,(void **)&triton.pCtx1));

    D3D11_TEXTURE2D_DESC desc = {0};
    desc.Width = WIDTH;
    desc.Height = HEIGHT;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const UINT tested[] = {2, 4, 8, 12, 16, 20, 24, 32};
    for (UINT i=0;i<ARRAYSIZE(tested);++i) {
        D3D11_TEXTURE2D_DESC test = desc;
        test.ArraySize = tested[i];
        ID3D11Texture2D *array = NULL;
        HRESULT status = ID3D11Device_CreateTexture2D(device,&test,NULL,&array);
        printf("nv12_array_shader_resource_layers=%u hr=0x%08lX\n",tested[i],(unsigned long)status);
        if (array) ID3D11Texture2D_Release(array);
    }
    desc.ArraySize = 2;
    for (UINT i=0;i<SURFACES/2;++i) {
        CHECK(ID3D11Device_CreateTexture2D(device,&desc,NULL,&textures[i]));
        texture_resources[i].pResource = (ID3D11Resource *)textures[i];
        texture_resources[i].Format = desc.Format;
        texture_resources[i].ArraySize = desc.ArraySize;
        texture_resources[i].MipLevels = desc.MipLevels;
    }
    desc.ArraySize = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateTexture2D(device,&desc,NULL,&staging));

    CHECK(vgpuAv1RetrieveSubObject(handle,D3DWDDM2_1DDI_VIDEO_FUNCTIONS,
                                   sizeof(video_input),&video_input,sizeof(video_output),&video_output));
    UINT profile_count = 0;
    video.pfnGetVideoDecoderProfileCount(handle,&profile_count);
    REQUIRE(profile_count == 1);
    D3D11_1DDIARG_CREATEVIDEODECODER create = {0};
    video.pfnGetVideoDecoderProfile(handle,0,&create.Desc.Guid);
    create.Desc.SampleWidth = WIDTH;
    create.Desc.SampleHeight = HEIGHT;
    create.Desc.OutputFormat = DXGI_FORMAT_NV12;
    BOOL format_supported = FALSE;
    video.pfnCheckVideoDecoderFormat(handle,&create.Desc.Guid,DXGI_FORMAT_NV12,&format_supported);
    REQUIRE(format_supported);
    UINT configs = 0, decoder_buffers = 0;
    video.pfnGetVideoDecoderConfigCount(handle,&create.Desc,&configs);
    video.pfnGetVideoDecoderBufferTypeCount(handle,&create.Desc,&decoder_buffers);
    REQUIRE(configs == 1 && decoder_buffers == 3);
    video.pfnGetVideoDecoderConfig(handle,&create.Desc,0,&create.Config);
    decoder.pDrvPrivate = calloc(1,video.pfnCalcPrivateVideoDecoderSize(handle,&create));
    REQUIRE(decoder.pDrvPrivate);
    /* Match an application that probes the profile without submitting data. */
    CHECK(video.pfnCreateVideoDecoder(handle,&create,decoder,(D3D11_1DDI_HRTDECODE){0}));
    video.pfnDestroyVideoDecoder(handle,decoder);
    REQUIRE(triton.Av1Idle == NULL);

    for (UINT i=0;i<SURFACES;++i) {
        D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW view = {0};
        view.hDrvResource.pDrvPrivate = &texture_resources[i/2];
        view.DecodeProfile = create.Desc.Guid;
        view.FirstArraySlice = i % 2;
        view.ArraySize = 1;
        views[i].pDrvPrivate = calloc(1,video.pfnCalcPrivateVideoDecoderOutputViewSize(handle,&view));
        REQUIRE(views[i].pDrvPrivate);
        CHECK(video.pfnCreateVideoDecoderOutputView(handle,&view,views[i],(D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW){0}));
        ++views_created;
    }

    for (unsigned long k=0;k<loops;++k) {
        REQUIRE(!fseek(input,0,SEEK_SET));
        CHECK(video.pfnCreateVideoDecoder(handle,&create,decoder,(D3D11_1DDI_HRTDECODE){0}));
        decoder_created = TRUE;
        UINT record[4];
        size_t got;
        while ((got = fread(record,1,sizeof(record),input)) == sizeof(record)) {
            if (record[0] == 2) {
                REQUIRE(record[1] < SURFACES);
                ID3D11DeviceContext_CopySubresourceRegion(context,(ID3D11Resource *)staging,0,0,0,0,
                                                         (ID3D11Resource *)textures[record[1]/2],record[1]%2,NULL);
                D3D11_MAPPED_SUBRESOURCE mapped = {0};
                CHECK(ID3D11DeviceContext_Map(context,(ID3D11Resource *)staging,0,D3D11_MAP_READ,0,&mapped));
                BOOL written = mapped.RowPitch >= WIDTH;
                for (UINT row=0;written && row<HEIGHT*3/2;++row)
                    written = fwrite((BYTE *)mapped.pData + row*mapped.RowPitch,1,WIDTH,output) == WIDTH;
                ID3D11DeviceContext_Unmap(context,(ID3D11Resource *)staging,0);
                REQUIRE(written);
                ++shown;
                continue;
            }
            DXVA_PicParams_AV1 picture;
            DXVA_Tile_AV1 tiles[256];
            REQUIRE(record[0] == 1 && record[1] == sizeof(picture) &&
                    record[2] > 0 && record[2] <= ARRAYSIZE(tiles) && record[3] > 0 && record[3] <= 4*1024*1024);
            REQUIRE(fread(&picture,1,record[1],input) == record[1] &&
                    fread(tiles,sizeof(tiles[0]),record[2],input) == record[2] &&
                    fread(bits,1,record[3],input) == record[3]);
            REQUIRE(picture.CurrPicTextureIndex < SURFACES);
            D3D11_1DDIARG_VIDEODECODERBEGINFRAME begin = {0};
            begin.hOutputView = views[picture.CurrPicTextureIndex];
            PTRITON_RESOURCE buf;
            TRITON_RESOURCE resources[3] = {{0}};
            BYTE *contents[3] = {(BYTE *)&picture,(BYTE *)tiles,bits};
            const UINT lengths[3] = {record[1],record[2] * sizeof(tiles[0]),record[3]};
            D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1 buffers[3] = {{0}};
            for (UINT i=0;i<3;++i) {
                buf = &resources[i];
                buf->Av1Bytes = contents[i];
                buf->Av1Size = lengths[i];
                D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO info;
                video.pfnGetVideoDecoderBufferInfo(handle,&create.Desc,i,&info);
                buffers[i].hResource.pDrvPrivate = buf;
                buffers[i].BufferType = info.Type;
                buffers[i].DataSize = lengths[i];
            }
            CHECK(video.pfnVideoDecoderBeginFrame(handle,decoder,&begin));
            if (!submitted) {
                buffers[2].DataOffset = UINT_MAX;
                REQUIRE(video.pfnVideoDecoderSubmitBuffers1(handle,decoder,ARRAYSIZE(buffers),buffers) == E_INVALIDARG);
                buffers[2].DataOffset = 0;
            }
            CHECK(video.pfnVideoDecoderSubmitBuffers1(handle,decoder,ARRAYSIZE(buffers),buffers));
            video.pfnVideoDecoderEndFrame(handle,decoder);
            ++submitted;
        }
        REQUIRE(!got && feof(input) && submitted == (k+1)*156 && shown == (k+1)*150);
        video.pfnDestroyVideoDecoder(handle,decoder);
        decoder_created = FALSE;
        REQUIRE(triton.Av1Idle != NULL);
    }
    REQUIRE(!fflush(output));
    failure = 0;
done:
    printf("submitted=%u displayed=%u exit=%d\n",submitted,shown,failure);
    for (UINT i=0;i<SURFACES;++i) {
        if (i<views_created)
            video.pfnDestroyVideoDecoderOutputView(handle,views[i]);
        free(views[i].pDrvPrivate);
    }
    if (decoder_created)
        video.pfnDestroyVideoDecoder(handle,decoder);
    vgpuAv1Release(&triton);
    free(decoder.pDrvPrivate);
    if (staging) ID3D11Texture2D_Release(staging);
    for (UINT i=0;i<SURFACES;++i)
        if (textures[i]) ID3D11Texture2D_Release(textures[i]);
    if (triton.pCtx1) ID3D11DeviceContext1_Release(triton.pCtx1);
    if (context) ID3D11DeviceContext_Release(context);
    if (device) ID3D11Device_Release(device);
    if (adapter) IDXGIAdapter1_Release(adapter);
    if (factory) IDXGIFactory1_Release(factory);
    if (input) fclose(input);
    if (output) fclose(output);
    free(bits);
    return failure;
}
