/* Real D3D11 test. Recreate decoder, views and textures on the same device.
 * The CPU copies are the test oracle, never part of the decoder itself. */
#define COBJMACROS
#include <d3d11.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WIDTH = 1280, HEIGHT = 720, SURFACES = 14, MAX_FRAME = 4194304 };
static const D3D11_VIDEO_DECODER_DESC av1 = {
    .Guid = {0xb8be4ccb, 0xcf53, 0x46ba, {0x8d,0x59,0xd6,0xb8,0xa6,0xda,0x5d,0x2a}},
    .SampleWidth = WIDTH, .SampleHeight = HEIGHT, .OutputFormat = DXGI_FORMAT_NV12,
};

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); goto done; } } while (0)
#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { \
    fprintf(stderr, "line %d: %s: %08lx\n", __LINE__, #x, (unsigned long)hr_); goto done; \
} } while (0)

#include "venus_planes.h"

static int verify_frame(ID3D11DeviceContext *ctx, ID3D11Texture2D *staging, ID3D11Texture2D *source,
                        UINT layer, BCRYPT_ALG_HANDLE sha, FILE *reference)
{
    ID3D11Resource *dst = (ID3D11Resource *)staging;
    D3D11_MAPPED_SUBRESOURCE map = {0};
    BCRYPT_HASH_HANDLE hash = NULL;
    BYTE digest[32];
    char expected[66], actual[65];
    int ok = 0;
    if (fscanf(reference, "%65s", expected) != 1 || strlen(expected) != 64) return 0;
    ID3D11DeviceContext_CopySubresourceRegion(ctx, dst, 0, 0, 0, 0, (ID3D11Resource *)source, layer, NULL);
    if (FAILED(ID3D11DeviceContext_Map(ctx, dst, 0, D3D11_MAP_READ, 0, &map))) return 0;
    REQUIRE(map.pData && map.RowPitch >= WIDTH);
    REQUIRE(!BCryptCreateHash(sha, &hash, NULL, 0, NULL, 0, 0));
    for (UINT y = 0; y < HEIGHT * 3 / 2; ++y)
        REQUIRE(!BCryptHashData(hash, (BYTE *)map.pData + (size_t)y * map.RowPitch, WIDTH, 0));
    REQUIRE(!BCryptFinishHash(hash, digest, sizeof(digest), 0));
    for (UINT i = 0; i < sizeof(digest); ++i) sprintf(actual + 2*i, "%02x", digest[i]);
    ok = !strcmp(actual, expected);
    if (!ok) fprintf(stderr, "layer=%u expected=%s actual=%s\n", layer, expected, actual);
done:
    if (hash) BCryptDestroyHash(hash);
    ID3D11DeviceContext_Unmap(ctx, dst, 0);
    return ok;
}

static int replay(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11VideoDevice *video,
                  ID3D11VideoContext *vc, BCRYPT_ALG_HANDLE sha, FILE *input, FILE *reference, int array, int planes)
{
    ID3D11VideoDecoder *decoder = NULL;
    plane_reader reader = {0};
    ID3D11Texture2D *textures[SURFACES] = {0}, *staging = NULL;
    ID3D11VideoDecoderOutputView *views[SURFACES] = {0};
    D3D11_VIDEO_DECODER_CONFIG config = {0};
    D3D11_TEXTURE2D_DESC texture = {
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = array ? SURFACES : 1,
        .Format = DXGI_FORMAT_NV12, .SampleDesc.Count = 1, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE,
    };
    const D3D11_VIDEO_DECODER_BUFFER_TYPE types[] = {
        D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL,
        D3D11_VIDEO_DECODER_BUFFER_BITSTREAM,
    };
    UINT r[4], submitted = 0, shown = 0;
    size_t n;
    int ok = 0;
    BYTE picture[912], tiles[256*16], *bits = malloc(MAX_FRAME);
    BYTE *payload[] = {picture, tiles, bits};
    REQUIRE(bits && !fseek(input, 0, SEEK_SET) && !fseek(reference, 0, SEEK_SET));
    CHECK(ID3D11VideoDevice_GetVideoDecoderConfig(video, &av1, 0, &config));
    CHECK(ID3D11VideoDevice_CreateVideoDecoder(video, &av1, &config, &decoder));
    for (UINT i = 0; i < SURFACES; ++i) {
        if (!array || i == 0)
            CHECK(ID3D11Device_CreateTexture2D(dev, &texture, NULL, &textures[i]));
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC view = {
            .DecodeProfile = av1.Guid, .ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D,
            .Texture2D.ArraySlice = array ? i : 0,
        };
        CHECK(ID3D11VideoDevice_CreateVideoDecoderOutputView(video,
              (ID3D11Resource *)textures[array ? 0 : i], &view, &views[i]));
    }
    if (planes) REQUIRE(array && plane_open(&reader, dev, textures[0], &texture, planes == 2));
    texture.ArraySize = 1;
    texture.BindFlags = 0;
    texture.Usage = D3D11_USAGE_STAGING;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateTexture2D(dev, &texture, NULL, &staging));
    while ((n = fread(r, 1, sizeof(r), input)) == sizeof(r)) {
        if (r[0] == 2) {
            REQUIRE(r[1] < SURFACES);
            if (planes) {
                plane_draw(&reader, ctx, r[1]);
                REQUIRE(verify_frame(ctx, staging, reader.output, 0, sha, reference));
            } else {
                REQUIRE(verify_frame(ctx, staging, textures[array ? 0 : r[1]], array ? r[1] : 0, sha, reference));
            }
            ++shown;
            continue;
        }
        REQUIRE(r[0] == 1 && r[1] == sizeof(picture) && r[2] && r[2] <= 256 && r[3] && r[3] <= MAX_FRAME);
        UINT sizes[] = {r[1], r[2]*16, r[3]};
        for (UINT i = 0; i < 3; ++i) REQUIRE(fread(payload[i], 1, sizes[i], input) == sizes[i]);
        REQUIRE(picture[16] < SURFACES);
        CHECK(ID3D11VideoContext_DecoderBeginFrame(vc, decoder, views[picture[16]], 0, NULL));
        D3D11_VIDEO_DECODER_BUFFER_DESC buffers[3] = {0};
        for (UINT i = 0; i < 3; ++i) {
            void *dst = NULL;
            UINT capacity;
            CHECK(ID3D11VideoContext_GetDecoderBuffer(vc, decoder, types[i], &capacity, &dst));
            if (dst && sizes[i] <= capacity) memcpy(dst, payload[i], sizes[i]);
            CHECK(ID3D11VideoContext_ReleaseDecoderBuffer(vc, decoder, types[i]));
            REQUIRE(dst && sizes[i] <= capacity);
            buffers[i].BufferType = types[i];
            buffers[i].DataSize = sizes[i];
        }
        CHECK(ID3D11VideoContext_SubmitDecoderBuffers(vc, decoder, 3, buffers));
        CHECK(ID3D11VideoContext_DecoderEndFrame(vc, decoder));
        ++submitted;
    }
    REQUIRE(!n && feof(input) && submitted == 156 && shown == 150);
    CHECK(ID3D11Device_GetDeviceRemovedReason(dev));
    ok = 1;
done:
    if (reader.bound) {
        ID3D11ShaderResourceView *empty[2 * SURFACES] = {0};
        ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 2 * SURFACES, empty);
    }
    plane_close(&reader);
    if (decoder) ID3D11VideoDecoder_Release(decoder);
    for (UINT i = 0; i < SURFACES; ++i) {
        if (views[i]) ID3D11VideoDecoderOutputView_Release(views[i]);
        if (textures[i]) ID3D11Texture2D_Release(textures[i]);
    }
    if (staging) ID3D11Texture2D_Release(staging);
    free(bits);
    printf("array=%d submitted=%u verified=%u removed=%08lx ok=%d\n", array, submitted, shown,
           (unsigned long)ID3D11Device_GetDeviceRemovedReason(dev), ok);
    return ok;
}

int main(int argc, char **argv)
{
    int planes = argc == 4 && !strcmp(argv[3], "--planes");
    if (argc == 4 && !strcmp(argv[3], "--bound-planes")) planes = 2;
    if (argc != 3 && !planes) {
        fprintf(stderr, "usage: evq-venus-surfaces submit.bin reference.sha256 [--planes|--bound-planes]\n");
        return 2;
    }
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11VideoDevice *video = NULL;
    ID3D11VideoContext *vc = NULL;
    BCRYPT_ALG_HANDLE sha = NULL;
    FILE *input = fopen(argv[1], "rb"), *reference = fopen(argv[2], "r");
    int ok = 0;
    REQUIRE(input && reference);
    REQUIRE(!BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, NULL, 0));
    CHECK(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                            NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx));
    CHECK(ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&video));
    CHECK(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&vc));
    if (planes) {
        REQUIRE(replay(dev, ctx, video, vc, sha, input, reference, 1, planes));
    } else {
        for (int i = 0; i < 3; ++i)
            REQUIRE(replay(dev, ctx, video, vc, sha, input, reference, i != 1, 0));
    }
    ok = 1;
done:
    if (vc) ID3D11VideoContext_Release(vc);
    if (video) ID3D11VideoDevice_Release(video);
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (dev) ID3D11Device_Release(dev);
    if (sha) BCryptCloseAlgorithmProvider(sha, 0);
    if (input) fclose(input);
    if (reference) fclose(reference);
    return !ok;
}
