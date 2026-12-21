/*
 * Per-viewer low-delay H.264 relay. Only the pinned local QEMU can supply
 * access units. Consume the reference chain, retain just the newest CUDA
 * frame, and create the outgoing reference chain only on an ENCODE credit.
 * No guest capture files, TCP listeners, or changes to the running QEMU.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <ffnvcodec/dynlink_loader.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_cuda.h>
#include <libavutil/log.h>

#define REQUIRE(c) do { if (!(c)) die(__LINE__, -1); } while (0)
#define NV(c) do { int r_ = (c); if (r_) die(__LINE__, r_); } while (0)
#define AV(c) do { int r_ = (c); if (r_ < 0) die(__LINE__, r_); } while (0)
enum { DECODE = 1, ENCODE = 2, RESET = 3, MAX_PACKET = 16 * 1024 * 1024 };
static void die(int line, int status) {
    fprintf(stderr, "relay line=%d status=%d\n", line, status);
    exit(2);
}
static int read_exact(void *p, size_t len, int eof_ok) {
    size_t pos = 0;
    while (pos < len) {
        ssize_t n = read(0, (uint8_t *)p + pos, len - pos);
        if (n < 0 && errno == EINTR) continue;
        if (!n && !pos && eof_ok) return 0;
        REQUIRE(n > 0);
        pos += n;
    }
    return 1;
}
static void write_exact(const void *p, size_t len) {
    while (len) {
        ssize_t n = write(1, p, len);
        if (n < 0 && errno == EINTR) continue;
        REQUIRE(n > 0);
        p = (const uint8_t *)p + n;
        len -= n;
    }
}
static void reply(uint32_t type, uint32_t n, uint32_t key) {
    uint32_t h[] = { htonl(type), htonl(n), htonl(key) };
    write_exact(h, sizeof h);
}
typedef struct {
    AVBufferRef *device;
    AVCodecContext *dec;
    AVFrame *latest;
    AVPacket *packet;
    CUcontext cuda;
    CudaFunctions *cu;
    NvencFunctions *lib;
    NV_ENCODE_API_FUNCTION_LIST api;
    NV_ENC_INITIALIZE_PARAMS init;
    NV_ENC_CONFIG config;
    NV_ENC_OUTPUT_PTR output;
    void *enc;
    uint32_t w, h, ticks;
} Relay;

static enum AVPixelFormat gpu_format(AVCodecContext *ctx, const enum AVPixelFormat *p) {
    (void)ctx;
    for (; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_CUDA) return *p;
    return AV_PIX_FMT_NONE;
}
static void prepare(Relay *s) {
    NV(cuda_load_functions(&s->cu, NULL));
    NV(nvenc_load_functions(&s->lib, NULL));
    s->api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    NV(s->lib->NvEncodeAPICreateInstance(&s->api));
    AV(av_hwdevice_ctx_create(&s->device, AV_HWDEVICE_TYPE_CUDA, NULL, NULL, 0));
    AVHWDeviceContext *device = (AVHWDeviceContext *)s->device->data;
    s->cuda = ((AVCUDADeviceContext *)device->hwctx)->cuda_ctx;
    s->packet = av_packet_alloc();
    s->latest = av_frame_alloc();
    REQUIRE(s->packet && s->latest && s->cuda);
}
static void close_stream(Relay *s) {
    if (s->enc) {
        NV(s->cu->cuCtxPushCurrent(s->cuda));
        NV(s->api.nvEncDestroyBitstreamBuffer(s->enc, s->output));
        NV(s->api.nvEncDestroyEncoder(s->enc));
        NV(s->cu->cuCtxPopCurrent(NULL));
        s->enc = NULL;
        s->output = NULL;
    }
    av_frame_unref(s->latest);
    avcodec_free_context(&s->dec);
    s->ticks = 0;
}
static void open_decoder(Relay *s, uint32_t w, uint32_t h) {
    REQUIRE(w >= 160 && h >= 96 && w <= 4096 && h <= 2160 && !(w % 2 || h % 2));
    s->w = w;
    s->h = h;
    const AVCodec *h264 = avcodec_find_decoder(AV_CODEC_ID_H264);
    REQUIRE(h264);
    s->dec = avcodec_alloc_context3(h264);
    REQUIRE(s->dec);
    s->dec->hw_device_ctx = av_buffer_ref(s->device);
    REQUIRE(s->dec->hw_device_ctx);
    s->dec->thread_count = 1;
    s->dec->get_format = gpu_format;
    s->dec->extra_hw_frames = 4;
    s->dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    s->dec->max_pixels = 4096LL * 2176;
    AV(avcodec_open2(s->dec, h264, NULL));
}
static void decode(Relay *s, uint32_t n, uint32_t w, uint32_t h, int reset) {
    REQUIRE(n >= 4 && n <= MAX_PACKET);
    if (reset || w != s->w || h != s->h) close_stream(s);
    if (!s->dec) open_decoder(s, w, h);
    AV(av_new_packet(s->packet, (int)n));
    read_exact(s->packet->data, n, 0);
    AV(avcodec_send_packet(s->dec, s->packet));
    av_packet_unref(s->packet);
    av_frame_unref(s->latest);
    AV(avcodec_receive_frame(s->dec, s->latest));
    AVFrame *f = s->latest;
    REQUIRE(f->format == AV_PIX_FMT_CUDA && f->hw_frames_ctx &&
            f->width == (int)w && f->height == (int)h && !f->decode_error_flags);
    AVHWFramesContext *pool = (AVHWFramesContext *)f->hw_frames_ctx->data;
    REQUIRE(pool->sw_format == AV_PIX_FMT_NV12 && pool->device_ctx->type == AV_HWDEVICE_TYPE_CUDA);
    REQUIRE(f->linesize[0] >= (int)w && f->linesize[0] == f->linesize[1]);
    reply(DECODE, 0, 0);
}
static void set_rate(NV_ENC_CONFIG *cfg, uint32_t bps) {
    cfg->rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    cfg->rcParams.averageBitRate = bps;
    cfg->rcParams.maxBitRate = bps;
    cfg->rcParams.vbvBufferSize = bps / 8;
    cfg->rcParams.vbvInitialDelay = cfg->rcParams.vbvBufferSize;
}
static void open_encoder(Relay *s, uint32_t bps) {
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS session = {0};
    session.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    session.apiVersion = NVENCAPI_VERSION;
    session.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    session.device = s->cuda;
    NV(s->api.nvEncOpenEncodeSessionEx(&session, &s->enc));
    NV_ENC_INITIALIZE_PARAMS *p = &s->init;
    *p = (NV_ENC_INITIALIZE_PARAMS){0};
    p->version = NV_ENC_INITIALIZE_PARAMS_VER;
    p->encodeGUID = NV_ENC_CODEC_H264_GUID;
    p->presetGUID = NV_ENC_PRESET_P4_GUID;
    p->tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    p->maxEncodeWidth = p->encodeWidth = p->darWidth = s->w;
    p->maxEncodeHeight = p->encodeHeight = p->darHeight = s->h;
    p->frameRateNum = 30;
    p->frameRateDen = 1;
    p->enablePTD = 1;
    NV_ENC_PRESET_CONFIG preset = {0};
    preset.version = NV_ENC_PRESET_CONFIG_VER;
    preset.presetCfg.version = NV_ENC_CONFIG_VER;
    NV(s->api.nvEncGetEncodePresetConfigEx(s->enc, p->encodeGUID, p->presetGUID,
                                          p->tuningInfo, &preset));
    NV_ENC_CONFIG *cfg = p->encodeConfig = &s->config;
    *cfg = preset.presetCfg;
    cfg->version = NV_ENC_CONFIG_VER;
    cfg->profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
    cfg->gopLength = NVENC_INFINITE_GOPLENGTH;
    cfg->frameIntervalP = 1;
    cfg->rcParams.enableLookahead = 0;
    cfg->rcParams.lookaheadDepth = 0;
    cfg->rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    cfg->rcParams.zeroReorderDelay = 1;
    cfg->rcParams.enableTemporalAQ = 0;
    set_rate(cfg, bps);
    NV_ENC_CONFIG_H264 *avc = &cfg->encodeCodecConfig.h264Config;
    avc->idrPeriod = cfg->gopLength;
    avc->sliceMode = 3;
    avc->sliceModeData = 1;
    avc->repeatSPSPPS = 1;
    avc->outputAUD = avc->outputPictureTimingSEI = avc->outputBufferingPeriodSEI = 0;
    avc->chromaFormatIDC = 1;
    // Keep WebCodecs' first-frame latency at zero reorder frames.
    NV_ENC_CONFIG_H264_VUI_PARAMETERS *v = &avc->h264VUIParameters;
    v->bitstreamRestrictionFlag = v->videoSignalTypePresentFlag = v->colourDescriptionPresentFlag = 1;
    v->videoFormat = 5;
    v->videoFullRangeFlag = 0;
    v->colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    v->transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
    v->colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    NV(s->api.nvEncInitializeEncoder(s->enc, p));
    NV_ENC_CREATE_BITSTREAM_BUFFER out = {0};
    out.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    NV(s->api.nvEncCreateBitstreamBuffer(s->enc, &out));
    s->output = out.bitstreamBuffer;
}
static void encode(Relay *s, uint32_t bps, uint32_t force) {
    REQUIRE(s->latest->data[0] && bps >= 120000 && bps <= 8000000);
    NV(s->cu->cuCtxPushCurrent(s->cuda));
    if (!s->enc) open_encoder(s, bps);
    if (bps != s->config.rcParams.averageBitRate) {
        set_rate(&s->config, bps);
        NV_ENC_RECONFIGURE_PARAMS rc = {0};
        rc.version = NV_ENC_RECONFIGURE_PARAMS_VER;
        rc.reInitEncodeParams = s->init;
        // Retain the prediction chain; a bandwidth change must not force an IDR.
        NV(s->api.nvEncReconfigureEncoder(s->enc, &rc));
    }
    AVFrame *f = s->latest;
    NV_ENC_REGISTER_RESOURCE reg = {0};
    reg.version = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    reg.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
    reg.bufferUsage = NV_ENC_INPUT_IMAGE;
    reg.resourceToRegister = f->data[0];
    reg.pitch = f->linesize[0];
    reg.width = s->w;
    uintptr_t delta = (uintptr_t)f->data[1] - (uintptr_t)f->data[0];
    REQUIRE(!(delta % reg.pitch) && delta / reg.pitch >= s->h && delta / reg.pitch <= 2304);
    reg.height = (uint32_t)(delta / reg.pitch);
    NV(s->api.nvEncRegisterResource(s->enc, &reg));
    NV_ENC_MAP_INPUT_RESOURCE map = {0};
    map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = reg.registeredResource;
    NV(s->api.nvEncMapInputResource(s->enc, &map));
    NV_ENC_PIC_PARAMS pic = {0};
    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputBuffer = map.mappedResource;
    pic.bufferFmt = map.mappedBufferFmt;
    pic.inputWidth = s->w;
    pic.inputHeight = s->h;
    pic.inputPitch = reg.pitch;
    pic.outputBitstream = s->output;
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pic.inputTimeStamp = s->ticks;
    if (!s->ticks++ || force) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    NV(s->api.nvEncEncodePicture(s->enc, &pic));
    NV_ENC_LOCK_BITSTREAM bs = {0};
    bs.version = NV_ENC_LOCK_BITSTREAM_VER;
    bs.outputBitstream = s->output;
    NV(s->api.nvEncLockBitstream(s->enc, &bs));
    REQUIRE(bs.bitstreamSizeInBytes && bs.bitstreamSizeInBytes <= MAX_PACKET);
    reply(ENCODE, bs.bitstreamSizeInBytes, bs.pictureType == NV_ENC_PIC_TYPE_IDR);
    write_exact(bs.bitstreamBufferPtr, bs.bitstreamSizeInBytes);
    NV(s->api.nvEncUnlockBitstream(s->enc, s->output));
    NV(s->api.nvEncUnmapInputResource(s->enc, map.mappedResource));
    NV(s->api.nvEncUnregisterResource(s->enc, reg.registeredResource));
    NV(s->cu->cuCtxPopCurrent(NULL));
}
int main(void) {
    Relay s = {0};
    av_log_set_level(AV_LOG_ERROR);
    prepare(&s);
    uint32_t cmd[4];
    while (read_exact(cmd, sizeof cmd, 1)) {
        uint32_t op = ntohl(cmd[0]), arg = ntohl(cmd[1]);
        if (op == DECODE || op == RESET) decode(&s, arg, ntohl(cmd[2]), ntohl(cmd[3]), op == RESET);
        else if (op == ENCODE) encode(&s, arg, ntohl(cmd[2]));
        else die(__LINE__, 0);
    }
    close_stream(&s);
    av_packet_free(&s.packet);
    av_frame_free(&s.latest);
    av_buffer_unref(&s.device);
    nvenc_free_functions(&s.lib);
    cuda_free_functions(&s.cu);
    return 0;
}
