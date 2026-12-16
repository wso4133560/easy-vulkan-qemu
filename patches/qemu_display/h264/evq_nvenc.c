/* SPDX-License-Identifier: GPL-2.0-or-later
 * Independent Linux NVENC session for one RFB client. The QEMU VNC worker
 * serializes encode calls. Destruction runs only after vnc_jobs_join().
 */
#include "evq_h264.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ffnvcodec/dynlink_loader.h>

struct EvqAvc {
    int width, height;
    CudaFunctions *cu;
    CUdevice device;
    CUcontext ctx;
    NvencFunctions *lib;
    NV_ENCODE_API_FUNCTION_LIST api;
    void *encoder;
    NV_ENC_INPUT_PTR source;
    NV_ENC_OUTPUT_PTR bitstream;
    uint8_t *packet;
    size_t capacity;
    uint64_t frames, bytes;
};

static bool nv_ok(int result, const char *what)
{
    if (result) {
        fprintf(stderr, "EVQ-NVENC failed at %s, status %d\n", what, result);
    }
    return result == 0;
}

#define NV_CHECK(call) do { if (!nv_ok((call), #call)) return false; } while (0)

static bool open_cuda(EvqAvc *s)
{
    uint32_t driver_api = 0;
    if (cuda_load_functions(&s->cu, NULL) || nvenc_load_functions(&s->lib, NULL)) {
        return false;
    }
    NV_CHECK(s->lib->NvEncodeAPIGetMaxSupportedVersion(&driver_api));
    if (driver_api < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION)) {
        fprintf(stderr, "EVQ-NVENC unsupported API version %u\n", driver_api);
        return false;
    }
    s->api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    NV_CHECK(s->lib->NvEncodeAPICreateInstance(&s->api));
    NV_CHECK(s->cu->cuInit(0));
    NV_CHECK(s->cu->cuDeviceGet(&s->device, 0));
    NV_CHECK(s->cu->cuDevicePrimaryCtxRetain(&s->ctx, s->device));
    return true;
}

static bool create_encoder(EvqAvc *s)
{
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open = {0};
    NV_ENC_INITIALIZE_PARAMS init = {0};
    NV_ENC_PRESET_CONFIG preset = {0};
    NV_ENC_CONFIG *cfg = &preset.presetCfg;
    NV_ENC_CONFIG_H264 *avc = &cfg->encodeCodecConfig.h264Config;
    NV_ENC_CONFIG_H264_VUI_PARAMETERS *vui = &avc->h264VUIParameters;
    NV_ENC_CREATE_INPUT_BUFFER input = {0};
    NV_ENC_CREATE_BITSTREAM_BUFFER output = {0};

    open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open.apiVersion = NVENCAPI_VERSION;
    open.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    open.device = s->ctx;
    NV_CHECK(s->api.nvEncOpenEncodeSessionEx(&open, &s->encoder));

    init.version = NV_ENC_INITIALIZE_PARAMS_VER;
    init.encodeGUID = NV_ENC_CODEC_H264_GUID;
    init.presetGUID = NV_ENC_PRESET_P2_GUID;
    init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    init.maxEncodeWidth = init.encodeWidth = init.darWidth = s->width;
    init.maxEncodeHeight = init.encodeHeight = init.darHeight = s->height;
    init.frameRateNum = 60;
    init.frameRateDen = 1;
    init.enablePTD = 1;
    init.encodeConfig = cfg;
    preset.version = NV_ENC_PRESET_CONFIG_VER;
    cfg->version = NV_ENC_CONFIG_VER;
    NV_CHECK(s->api.nvEncGetEncodePresetConfigEx(s->encoder, init.encodeGUID,
             init.presetGUID, init.tuningInfo, &preset));

    cfg->version = NV_ENC_CONFIG_VER;
    cfg->profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
    cfg->gopLength = 120;
    cfg->frameIntervalP = 1;
    cfg->rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
    cfg->rcParams.constQP.qpIntra = 18;
    cfg->rcParams.constQP.qpInterP = 20;
    cfg->rcParams.constQP.qpInterB = 20;
    cfg->rcParams.enableLookahead = 0;
    cfg->rcParams.lookaheadDepth = 0;
    cfg->rcParams.enableAQ = 0;
    cfg->rcParams.enableTemporalAQ = 0;
    cfg->rcParams.zeroReorderDelay = 1;
    cfg->rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    avc->idrPeriod = cfg->gopLength;
    avc->sliceMode = 3;
    avc->sliceModeData = 1;
    avc->repeatSPSPPS = 1;
    avc->outputAUD = 0;
    avc->outputPictureTimingSEI = 0;
    avc->outputBufferingPeriodSEI = 0;
    avc->chromaFormatIDC = 1;
    /*
     * Publish zeroReorderDelay in the SPS, not just in the rate control
     * configuration. Windows WebCodecs may otherwise hold the first frame
     * while noVNC waits for it before requesting another update.
     */
    vui->bitstreamRestrictionFlag = 1;
    vui->videoSignalTypePresentFlag = 1;
    vui->videoFormat = 5;
    vui->videoFullRangeFlag = 0;
    vui->colourDescriptionPresentFlag = 1;
    vui->colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui->transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
    vui->colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    NV_CHECK(s->api.nvEncInitializeEncoder(s->encoder, &init));

    input.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
    input.width = s->width;
    input.height = s->height;
    input.bufferFmt = NV_ENC_BUFFER_FORMAT_ARGB;
    NV_CHECK(s->api.nvEncCreateInputBuffer(s->encoder, &input));
    s->source = input.inputBuffer;
    output.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    NV_CHECK(s->api.nvEncCreateBitstreamBuffer(s->encoder, &output));
    s->bitstream = output.bitstreamBuffer;
    return true;
}

void evq_avc_close(EvqAvc **session)
{
    EvqAvc *s = *session;
    CUcontext prior = NULL;
    bool pushed;

    if (!s) {
        return;
    }
    *session = NULL;
    pushed = s->ctx && s->cu->cuCtxPushCurrent(s->ctx) == CUDA_SUCCESS;
    if (s->encoder) {
        if (s->bitstream) {
            s->api.nvEncDestroyBitstreamBuffer(s->encoder, s->bitstream);
        }
        if (s->source) {
            s->api.nvEncDestroyInputBuffer(s->encoder, s->source);
        }
        s->api.nvEncDestroyEncoder(s->encoder);
    }
    if (pushed) {
        s->cu->cuCtxPopCurrent(&prior);
    }
    if (s->ctx) {
        s->cu->cuDevicePrimaryCtxRelease(s->device);
    }
    if (s->frames) {
        fprintf(stderr, "EVQ-NVENC H264 frames=%" PRIu64 " bytes=%" PRIu64
                " size=%dx%d\n", s->frames, s->bytes, s->width, s->height);
    }
    nvenc_free_functions(&s->lib);
    cuda_free_functions(&s->cu);
    free(s->packet);
    free(s);
}

static bool compress_frame(EvqAvc *s, const uint8_t *bgrx, bool refresh,
                           EvqAvcOutput *packet)
{
    NV_ENC_LOCK_INPUT_BUFFER in = {0};
    NV_ENC_PIC_PARAMS pic = {0};
    NV_ENC_LOCK_BITSTREAM out = {0};
    size_t row = (size_t)s->width * 4;

    if (!s->encoder && !create_encoder(s)) {
        return false;
    }

    in.version = NV_ENC_LOCK_INPUT_BUFFER_VER;
    in.inputBuffer = s->source;
    NV_CHECK(s->api.nvEncLockInputBuffer(s->encoder, &in));
    if (!in.bufferDataPtr || in.pitch < row) {
        s->api.nvEncUnlockInputBuffer(s->encoder, s->source);
        return false;
    }
    for (int y = 0; y < s->height; y++) {
        memcpy((uint8_t *)in.bufferDataPtr + (size_t)y * in.pitch, bgrx + y * row, row);
    }
    NV_CHECK(s->api.nvEncUnlockInputBuffer(s->encoder, s->source));

    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth = s->width;
    pic.inputHeight = s->height;
    pic.inputPitch = in.pitch;
    pic.frameIdx = (uint32_t)s->frames;
    pic.inputTimeStamp = s->frames + 1;
    pic.inputDuration = 1;
    pic.inputBuffer = s->source;
    pic.bufferFmt = NV_ENC_BUFFER_FORMAT_ARGB;
    pic.outputBitstream = s->bitstream;
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    if (refresh) {
        pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    }
    NV_CHECK(s->api.nvEncEncodePicture(s->encoder, &pic));

    out.version = NV_ENC_LOCK_BITSTREAM_VER;
    out.outputBitstream = s->bitstream;
    NV_CHECK(s->api.nvEncLockBitstream(s->encoder, &out));
    size_t n = out.bitstreamSizeInBytes;
    bool ok = out.outputTimeStamp == pic.inputTimeStamp &&
              evq_h264_packet(out.bitstreamBufferPtr, n, refresh);
    if (ok && n > s->capacity) {
        uint8_t *next = realloc(s->packet, n);
        if (next) {
            s->packet = next;
            s->capacity = n;
        } else {
            ok = false;
        }
    }
    if (ok) {
        memcpy(s->packet, out.bitstreamBufferPtr, n);
    }
    NV_CHECK(s->api.nvEncUnlockBitstream(s->encoder, s->bitstream));
    if (!ok) {
        fprintf(stderr, "EVQ-NVENC invalid access unit (%zu bytes)\n", n);
        return false;
    }
    s->frames++;
    s->bytes += n;
    packet->bytes = s->packet;
    packet->count = n;
    packet->flags = refresh ? EVQ_AVC_RESET_ALL : 0;
    return true;
}

bool evq_avc_encode(EvqAvc **session, int width, int height,
                    const uint8_t *bgrx, bool refresh, EvqAvcOutput *packet)
{
    EvqAvc *s = *session;
    CUcontext current = NULL;
    bool ok = false;

    *packet = (EvqAvcOutput){0};
    if (!evq_h264_geometry(width, height) || !bgrx) {
        return false;
    }
    if (s && (s->width != width || s->height != height)) {
        evq_avc_close(session);
        s = NULL;
    }
    if (!s) {
        *session = s = calloc(1, sizeof(*s));
        if (!s) {
            return false;
        }
        s->width = width;
        s->height = height;
        if (!open_cuda(s)) {
            goto fail;
        }
        refresh = true;
    }
    if (s->cu->cuCtxPushCurrent(s->ctx) == CUDA_SUCCESS) {
        ok = compress_frame(s, bgrx, refresh, packet);
        if (s->cu->cuCtxPopCurrent(&current) != CUDA_SUCCESS || current != s->ctx) {
            ok = false;
        }
    }
    if (ok) {
        return true;
    }
fail:
    evq_avc_close(session);
    *packet = (EvqAvcOutput){0};
    return false;
}
