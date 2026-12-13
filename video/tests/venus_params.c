/* No Vulkan loader, device, guest or private capture required. */
#include "params.h"
#include "av1.h"
#include <stdio.h>
#include <string.h>

#define EXPECT(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static DXVA_PicParams_AV1 make_key(void)
{
    DXVA_PicParams_AV1 p = {0};
    p.width = p.max_width = 1280;
    p.height = p.max_height = 720;
    p.bitdepth = 8;
    p.format.subsampling_x = p.format.subsampling_y = p.format.show_frame = 1;
    p.CurrPicTextureIndex = 20;
    p.tiles.cols = p.tiles.rows = 1;
    p.tiles.widths[0] = 20;
    p.tiles.heights[0] = 12;
    p.quantization.qm_y = 255;
    p.primary_ref_frame = 7;
    p.order_hint_bits = 4;
    memset(p.RefFrameMapTextureIndex, EVQ_UNUSED, sizeof(p.RefFrameMapTextureIndex));
    return p;
}

int main(void)
{
    evq_picture o;
    evq_history h;
    evq_av1_reset_history(&h);
    DXVA_PicParams_AV1 p = make_key();
    DXVA_Tile_AV1 t[2] = {{.DataOffset = 4, .DataSize = 124},
                           {.DataOffset = 128, .DataSize = 128, .column = 1}};
#define TRANSLATE(n) evq_av1_translate(&o, &h, &p, t, n, 256, 1280, 720)
    EXPECT(!TRANSLATE(1));
    EXPECT(o.dst == 0 && o.next.logical[0] == 20 && h.logical[0] == EVQ_UNUSED);
    EXPECT(!o.ref_count && o.vk.referenceNameSlotIndices[0] == -1);
    EXPECT(o.vk.pStdPictureInfo == &o.std && o.std.pTileInfo->pMiRowStarts[1] == 180);
    EXPECT(o.std.refresh_frame_flags == 255 && o.tile.flags.uniform_tile_spacing_flag);
    evq_sequence s;
    evq_av1_sequence(&s, &p);
    EXPECT(s.header.pColorConfig == &s.color && s.color.BitDepth == 8);
    EXPECT(s.header.max_frame_width_minus_1 == 1279 && s.header.max_frame_height_minus_1 == 719);
    EXPECT(s.header.frame_width_bits_minus_1 == 10 && s.header.frame_height_bits_minus_1 == 9);

    p.tiles.cols = 2;
    p.tiles.widths[0] = p.tiles.widths[1] = 10;
    EXPECT(!TRANSLATE(2));
    EXPECT(o.tile.pMiColStarts[1] == 160 && o.tile.pMiColStarts[2] == 320);
    EXPECT(o.vk.pTileOffsets[1] == 128 && o.vk.pTileSizes[1] == 128);
    t[1].DataOffset = 127;
    EXPECT(TRANSLATE(2));
    t[1].DataOffset = UINT32_MAX;
    EXPECT(TRANSLATE(2));
    t[1].DataOffset = 128;
    t[1].DataSize = 129;
    EXPECT(TRANSLATE(2));
    t[1].DataSize = 128;
    p.tiles.widths[1] = 9;
    EXPECT(TRANSLATE(2));
    EXPECT(TRANSLATE(0) && TRANSLATE(EVQ_TILES + 1));
    p = make_key();
#define REJECT(field, value) do { p.field = value; EXPECT(TRANSLATE(1)); p = make_key(); } while (0)
    REJECT(bitdepth, 10);
    REJECT(film_grain.apply_grain, 1);
    REJECT(format.mono_chrome, 1);
    REJECT(coding.superres, 1);
    REJECT(height, 718);
    REJECT(tiles.context_update_id, 1);
    REJECT(order_hint_bits, 9);
    REJECT(order_hint, 16);
    REJECT(CurrPicTextureIndex, 32);
    REJECT(coding.skip_mode, 1);
    REJECT(format.frame_type, STD_VIDEO_AV1_FRAME_TYPE_INTER);

    p.format.frame_type = STD_VIDEO_AV1_FRAME_TYPE_INTER;
    p.CurrPicTextureIndex = 31;
    for (unsigned i = 0; i < 8; ++i) {
        h.logical[i] = p.RefFrameMapTextureIndex[i] = (uint8_t)(23 - i);
        h.refs[i].OrderHint = 15;
    }
    /* Forward + backward around the wrap point, with repeated named references. */
    h.refs[3].OrderHint = 1;
    p.frame_refs[4].Index = 3;
    p.coding.skip_mode = 1;
    EXPECT(!TRANSLATE(1));
    EXPECT(o.ref_count == 2 && o.dst == 8 && o.next.logical[8] == 31);
    EXPECT(o.std.SkipModeFrame[0] == 1 && o.std.SkipModeFrame[1] == 5);
    EXPECT(o.next.refs[8].RefFrameSignBias == (1 << 5));
    EXPECT(o.next.refs[8].SavedOrderHints[5] == 1);
    h = o.next;
    h.refs[3].OrderHint = 14;
    p.CurrPicTextureIndex = 23;
    EXPECT(TRANSLATE(1)); /* Cannot overwrite an active reference. */
    p.RefFrameMapTextureIndex[0] = 31;
    h.refs[8].OrderHint = 15;
    EXPECT(!TRANSLATE(1) && o.dst == 0 && o.ref_count == 2);
    EXPECT(o.std.SkipModeFrame[0] == 1 && o.std.SkipModeFrame[1] == 5);
    EXPECT(o.next.refs[0].RefFrameSignBias == 0);
    p.RefFrameMapTextureIndex[0] = EVQ_UNUSED;
    EXPECT(TRANSLATE(1));
    p.RefFrameMapTextureIndex[0] = 14;
    EXPECT(TRANSLATE(1));
    p = make_key();
    p.RefFrameMapTextureIndex[0] = 14;
    EXPECT(!TRANSLATE(1) && o.dst == 0 && o.next.logical[1] == EVQ_UNUSED);

    evq_av1 *d = (evq_av1 *)(uintptr_t)1;
    evq_av1_error err;
    EXPECT(!evq_av1_open(&d, 1281, 720, 0, &err) && !d && err.where);
    EXPECT(!evq_av1_open(&d, 1280, 720, 4, NULL));
    const uint8_t *pixels = (const uint8_t *)"old";
    EXPECT(!evq_av1_submit(NULL, NULL, 0, NULL, 0, NULL, 0, &pixels, &err));
    EXPECT(!pixels && err.where);
    EXPECT(!evq_av1_restart(NULL, 1280, 720));
    evq_av1_close(NULL);
    puts("DXVA AV1 mapping, references, tiles and error paths passed");
    return 0;
}
