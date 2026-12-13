#ifndef EVQ_VENUS_PARAMS_H
#define EVQ_VENUS_PARAMS_H
#include <stdint.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxva.h>
#else
#include "dxva-av1-abi.h"
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

enum {
    EVQ_DPB = 9,                 /* 8 logical AV1 references + current */
    EVQ_MAX_DXVA_TEXTURES = 32,
    EVQ_TILES = 256,
    EVQ_BITSTREAM = 4 * 1024 * 1024,
    EVQ_UNUSED = 255
};

typedef struct {
    uint8_t logical[EVQ_DPB];
    StdVideoDecodeAV1ReferenceInfo refs[EVQ_DPB];
} evq_history;

typedef struct {
    StdVideoAV1SequenceHeader header;
    StdVideoAV1ColorConfig color;
} evq_sequence;

typedef struct {
    evq_history next;
    uint8_t dst, ref_count, slots[7];
    StdVideoDecodeAV1PictureInfo std;
    StdVideoAV1TileInfo tile;
    StdVideoAV1Quantization quant;
    StdVideoAV1Segmentation seg;
    StdVideoAV1LoopFilter filter;
    StdVideoAV1CDEF cdef;
    StdVideoAV1LoopRestoration restore;
    StdVideoAV1GlobalMotion motion;
    uint16_t x[65], y[65], widths[64], heights[64];
    uint32_t offsets[EVQ_TILES], sizes[EVQ_TILES];
    VkVideoDecodeAV1PictureInfoKHR vk;
} evq_picture;

void evq_av1_reset_history(evq_history *history);
void evq_av1_sequence(evq_sequence *out, const DXVA_PicParams_AV1 *p);
const char *evq_av1_translate(evq_picture *out, const evq_history *history,
                              const DXVA_PicParams_AV1 *p, const DXVA_Tile_AV1 *tiles,
                              uint32_t count, uint32_t bytes, uint32_t w, uint32_t h);
#endif
