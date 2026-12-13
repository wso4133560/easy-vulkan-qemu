#include "params.h"
#include <string.h>

_Static_assert(sizeof(DXVA_PicParams_AV1) == 912, "unexpected DXVA AV1 ABI");
_Static_assert(sizeof(DXVA_Tile_AV1) == 16, "unexpected DXVA tile ABI");

void evq_av1_reset_history(evq_history *h)
{
    memset(h, 0, sizeof(*h));
    memset(h->logical, EVQ_UNUSED, sizeof(h->logical));
}

static uint8_t bits_minus_one(unsigned n)
{
    uint8_t bits = 0;
    for (n--; n > 1; n >>= 1) ++bits;
    return bits;
}

void evq_av1_sequence(evq_sequence *out, const DXVA_PicParams_AV1 *p)
{
    memset(out, 0, sizeof(*out));
    StdVideoAV1SequenceHeader *s = &out->header;
    s->seq_profile = STD_VIDEO_AV1_PROFILE_MAIN;
    s->flags.use_128x128_superblock = p->coding.use_128x128_superblock;
    s->flags.enable_filter_intra = p->coding.filter_intra;
    s->flags.enable_intra_edge_filter = p->coding.intra_edge_filter;
    s->flags.enable_interintra_compound = p->coding.interintra_compound;
    s->flags.enable_masked_compound = p->coding.masked_compound;
    /* DXVA reports the per-picture allow flag, not the sequence capability.
     * Enable the tool and let each picture decide whether it is used. */
    s->flags.enable_warped_motion = 1;
    s->flags.enable_dual_filter = p->coding.dual_filter;
    s->flags.enable_order_hint = p->order_hint_bits != 0;
    s->flags.enable_jnt_comp = p->coding.jnt_comp;
    s->flags.enable_ref_frame_mvs = p->coding.enable_ref_frame_mvs;
    s->flags.enable_cdef = p->coding.cdef;
    s->flags.enable_restoration = p->coding.restoration;
    s->frame_width_bits_minus_1 = bits_minus_one(p->max_width);
    s->frame_height_bits_minus_1 = bits_minus_one(p->max_height);
    s->max_frame_width_minus_1 = p->max_width - 1;
    s->max_frame_height_minus_1 = p->max_height - 1;
    s->order_hint_bits_minus_1 = p->order_hint_bits ? p->order_hint_bits - 1 : 0;
    s->seq_force_integer_mv = s->seq_force_screen_content_tools = 2;
    out->color.BitDepth = 8;
    out->color.subsampling_x = out->color.subsampling_y = 1;
    out->color.color_primaries = STD_VIDEO_AV1_COLOR_PRIMARIES_UNSPECIFIED;
    out->color.transfer_characteristics = STD_VIDEO_AV1_TRANSFER_CHARACTERISTICS_UNSPECIFIED;
    out->color.matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_UNSPECIFIED;
    s->pColorConfig = &out->color;
}

static int distance(unsigned a, unsigned b, unsigned bits)
{
    if (!bits) return 0;
    const int half = 1 << (bits - 1);
    const int delta = (int)((a - b) & (2u * half - 1));
    return delta < half ? delta : delta - 2 * half;
}

/* AV1 section 5.9.22. The seven named references use indices 1..7. */
static int skip_mode(StdVideoDecodeAV1PictureInfo *v, unsigned bits)
{
    int prev = 0, other = 0;
    for (int i = 1; i <= 7; ++i) {
        const uint8_t hint = v->OrderHints[i];
        int delta = distance(hint, v->OrderHint, bits);
        if (delta < 0 && (!prev || distance(hint, v->OrderHints[prev], bits) > 0)) prev = i;
        if (delta > 0 && (!other || distance(hint, v->OrderHints[other], bits) < 0)) other = i;
    }
    if (!prev) return 0;
    if (!other) {
        for (int i = 1; i <= 7; ++i) {
            const uint8_t hint = v->OrderHints[i];
            if (distance(hint, v->OrderHints[prev], bits) < 0 &&
                (!other || distance(hint, v->OrderHints[other], bits) > 0)) other = i;
        }
    }
    if (!other) return 0;
    v->SkipModeFrame[0] = prev < other ? prev : other;
    v->SkipModeFrame[1] = prev < other ? other : prev;
    return 1;
}

static const char *assign_refs(evq_picture *o, const evq_history *h, const DXVA_PicParams_AV1 *p)
{
    const int intra = p->format.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY ||
                      p->format.frame_type == STD_VIDEO_AV1_FRAME_TYPE_INTRA_ONLY;
    const int reset = p->format.frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY && p->format.show_frame;
    uint8_t map[8];
    memset(map, EVQ_UNUSED, sizeof(map));
    evq_av1_reset_history(&o->next);
    /* Only the logical reference map survives a submit. Do not confuse a
     * DXVA texture index with a DPB layer or a named reference index. */
    for (unsigned i = 0; i < 8 && !reset; ++i) {
        uint8_t logical = p->RefFrameMapTextureIndex[i];
        if (logical == EVQ_UNUSED) continue;
        if (logical >= EVQ_MAX_DXVA_TEXTURES || logical == p->CurrPicTextureIndex)
            return "invalid reference texture";
        unsigned slot = 0;
        while (slot < EVQ_DPB && h->logical[slot] != logical) ++slot;
        if (slot == EVQ_DPB) return "missing DPB reference";
        map[i] = (uint8_t)slot;
        o->next.logical[slot] = logical;
        o->next.refs[slot] = h->refs[slot];
    }
    for (o->dst = 0; o->dst < EVQ_DPB; ++o->dst)
        if (o->next.logical[o->dst] == EVQ_UNUSED) break;
    if (o->dst == EVQ_DPB) return "DPB full";
    o->next.logical[o->dst] = p->CurrPicTextureIndex;
    StdVideoDecodeAV1ReferenceInfo *current = &o->next.refs[o->dst];
    current->frame_type = p->format.frame_type;
    current->OrderHint = p->order_hint;
    current->flags.disable_frame_end_update_cdf = p->coding.disable_frame_end_update_cdf;
    current->flags.segmentation_enabled = p->segmentation.enabled;
    for (unsigned i = 0; i < 7; ++i) {
        o->vk.referenceNameSlotIndices[i] = -1;
        if (intra) continue;
        const unsigned idx = p->frame_refs[i].Index;
        if (idx >= 8 || map[idx] == EVQ_UNUSED) return "missing named reference";
        const uint8_t slot = map[idx];
        o->vk.referenceNameSlotIndices[i] = slot;
        unsigned j = 0;
        while (j < o->ref_count && o->slots[j] != slot) ++j;
        if (j == o->ref_count) o->slots[o->ref_count++] = slot;
        const uint8_t hint = h->refs[slot].OrderHint;
        current->SavedOrderHints[i+1] = o->std.OrderHints[i+1] = hint;
        if (distance(hint, p->order_hint, p->order_hint_bits) > 0)
            current->RefFrameSignBias |= 1u << (i+1);
        o->motion.GmType[i+1] = p->frame_refs[i].wmtype;
        memcpy(o->motion.gm_params[i+1], p->frame_refs[i].wmmat, sizeof(p->frame_refs[i].wmmat));
    }
    if (p->coding.skip_mode && !skip_mode(&o->std, p->order_hint_bits))
        return "invalid skip-mode references";
    return NULL;
}

static int axis(uint16_t *starts, uint16_t *spans, const uint16_t *src,
                unsigned count, unsigned size, unsigned sb)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint16_t width;
        memcpy(&width, &src[i], sizeof(width));
        if (!width || width > (size + sb - 1) / sb) return 0;
        starts[i] = (uint16_t)(sum * (sb / 4));
        spans[i] = width - 1;
        sum += width;
    }
    starts[count] = (uint16_t)(2 * ((size + 7) / 8));
    return sum == (size + sb - 1) / sb;
}

const char *evq_av1_translate(evq_picture *o, const evq_history *history,
                              const DXVA_PicParams_AV1 *p, const DXVA_Tile_AV1 *tiles,
                              uint32_t count, uint32_t bytes, uint32_t w, uint32_t h)
{
    memset(o, 0, sizeof(*o));
    if (p->width != w || p->height != h || p->max_width < w || p->max_height < h ||
        p->max_width > 65536 || p->max_height > 65536 ||
        p->bitdepth != 8 || p->seq_profile || p->format.mono_chrome ||
        !p->format.subsampling_x || !p->format.subsampling_y || p->coding.film_grain ||
        p->film_grain.apply_grain || p->coding.superres)
        return "unsupported AV1 dimensions or format";
    if (p->CurrPicTextureIndex >= EVQ_MAX_DXVA_TEXTURES || p->order_hint_bits > 8 ||
        p->order_hint >= (1u << p->order_hint_bits) || p->primary_ref_frame > 7 ||
        p->interp_filter > 4 || p->coding.tx_mode > 2)
        return "invalid picture parameters";
    if (!count || count > EVQ_TILES || !bytes || bytes > EVQ_BITSTREAM ||
        p->tiles.cols > 64 || p->tiles.rows > 64 ||
        count != (unsigned)p->tiles.cols * p->tiles.rows || p->tiles.context_update_id >= count)
        return "invalid tile grid";
    const unsigned sb = p->coding.use_128x128_superblock ? 128 : 64;
    if (!axis(o->x, o->widths, p->tiles.widths, p->tiles.cols, w, sb) ||
        !axis(o->y, o->heights, p->tiles.heights, p->tiles.rows, h, sb))
        return "invalid superblock extents";
    for (unsigned i = 0, end = 0; i < count; ++i) {
        const DXVA_Tile_AV1 *t = &tiles[i];
        if (t->row != i / p->tiles.cols || t->column != i % p->tiles.cols ||
            t->DataOffset < end || t->DataOffset > bytes || !t->DataSize ||
            t->DataSize > bytes - t->DataOffset) return "invalid tile range";
        o->offsets[i] = t->DataOffset;
        o->sizes[i] = t->DataSize;
        end = t->DataOffset + t->DataSize;
    }
    o->vk = (VkVideoDecodeAV1PictureInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PICTURE_INFO_KHR,
        .pStdPictureInfo = &o->std, .tileCount = count,
        .pTileOffsets = o->offsets, .pTileSizes = o->sizes,
    };
    o->tile = (StdVideoAV1TileInfo){
        .flags.uniform_tile_spacing_flag = count == 1,
        .TileCols = p->tiles.cols, .TileRows = p->tiles.rows,
        .context_update_tile_id = p->tiles.context_update_id,
        .pMiColStarts = o->x, .pMiRowStarts = o->y,
        .pWidthInSbsMinus1 = o->widths, .pHeightInSbsMinus1 = o->heights,
    };
    StdVideoDecodeAV1PictureInfo *v = &o->std;
    v->frame_type = (StdVideoAV1FrameType)p->format.frame_type;
    v->flags.error_resilient_mode = (v->frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY && p->format.show_frame) ||
                                    v->frame_type == STD_VIDEO_AV1_FRAME_TYPE_SWITCH;
    v->flags.disable_cdf_update = p->coding.disable_cdf_update;
    v->flags.allow_screen_content_tools = p->coding.screen_content_tools;
    v->flags.is_filter_switchable = p->interp_filter == 4;
    v->flags.force_integer_mv = p->coding.integer_mv;
    v->flags.allow_intrabc = p->coding.intrabc;
    v->flags.allow_high_precision_mv = p->coding.high_precision_mv;
    v->flags.is_motion_mode_switchable = p->coding.switchable_motion_mode;
    v->flags.use_ref_frame_mvs = p->coding.use_ref_frame_mvs;
    v->flags.disable_frame_end_update_cdf = p->coding.disable_frame_end_update_cdf;
    v->flags.allow_warped_motion = p->coding.warped_motion;
    v->flags.reduced_tx_set = p->coding.reduced_tx_set;
    v->flags.reference_select = p->coding.reference_mode;
    v->flags.skip_mode_present = p->coding.skip_mode;
    v->flags.delta_q_present = p->quantization.delta_q_present;
    v->flags.delta_lf_present = p->loop_filter.delta_lf_present;
    v->flags.delta_lf_multi = p->loop_filter.delta_lf_multi;
    v->flags.segmentation_enabled = p->segmentation.enabled;
    v->flags.segmentation_update_map = p->segmentation.update_map;
    v->flags.segmentation_temporal_update = p->segmentation.temporal_update;
    v->flags.segmentation_update_data = p->segmentation.update_data;
    v->OrderHint = p->order_hint;
    v->primary_ref_frame = p->primary_ref_frame;
    /* DXVA supplies an explicit texture map for each picture. It does not
     * carry an AV1 refresh mask. Never use this inferred flag for slot reuse. */
    v->refresh_frame_flags = v->frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY ? 255 :
                             (uint8_t)p->coding.reference_frame_update;
    v->interpolation_filter = (StdVideoAV1InterpolationFilter)p->interp_filter;
    v->TxMode = (StdVideoAV1TxMode)p->coding.tx_mode;
    v->delta_q_res = p->quantization.delta_q_res;
    v->delta_lf_res = p->loop_filter.delta_lf_res;
    v->pTileInfo = &o->tile;
    v->pQuantization = &o->quant;
    v->pSegmentation = &o->seg;
    v->pLoopFilter = &o->filter;
    v->pCDEF = &o->cdef;
    v->pLoopRestoration = &o->restore;
    v->pGlobalMotion = &o->motion;
    o->quant.base_q_idx = p->quantization.base_qindex;
    o->quant.DeltaQYDc = p->quantization.y_dc_delta_q;
    o->quant.DeltaQUDc = p->quantization.u_dc_delta_q;
    o->quant.DeltaQUAc = p->quantization.u_ac_delta_q;
    o->quant.DeltaQVDc = p->quantization.v_dc_delta_q;
    o->quant.DeltaQVAc = p->quantization.v_ac_delta_q;
    o->quant.flags.diff_uv_delta = o->quant.DeltaQUDc != o->quant.DeltaQVDc ||
                                   o->quant.DeltaQUAc != o->quant.DeltaQVAc;
    if (p->quantization.qm_y != 255) {
        o->quant.flags.using_qmatrix = 1;
        o->quant.qm_y = p->quantization.qm_y;
        o->quant.qm_u = p->quantization.qm_u;
        o->quant.qm_v = p->quantization.qm_v;
    }
    o->filter.flags.loop_filter_delta_enabled = p->loop_filter.mode_ref_delta_enabled;
    o->filter.flags.loop_filter_delta_update = p->loop_filter.mode_ref_delta_update;
    o->filter.loop_filter_level[0] = p->loop_filter.filter_level[0];
    o->filter.loop_filter_level[1] = p->loop_filter.filter_level[1];
    o->filter.loop_filter_level[2] = p->loop_filter.filter_level_u;
    o->filter.loop_filter_level[3] = p->loop_filter.filter_level_v;
    o->filter.loop_filter_sharpness = p->loop_filter.sharpness_level;
    memcpy(o->filter.loop_filter_ref_deltas, p->loop_filter.ref_deltas, 8);
    memcpy(o->filter.loop_filter_mode_deltas, p->loop_filter.mode_deltas, 2);
    o->cdef.cdef_bits = p->cdef.bits;
    o->cdef.cdef_damping_minus_3 = p->cdef.damping;
    for (unsigned i = 0; i < 8; ++i) {
        o->seg.FeatureEnabled[i] = p->segmentation.feature_mask[i].mask;
        memcpy(o->seg.FeatureData[i], p->segmentation.feature_data[i], sizeof(o->seg.FeatureData[i]));
        o->cdef.cdef_y_pri_strength[i] = p->cdef.y_strengths[i].primary;
        o->cdef.cdef_y_sec_strength[i] = p->cdef.y_strengths[i].secondary;
        o->cdef.cdef_uv_pri_strength[i] = p->cdef.uv_strengths[i].primary;
        o->cdef.cdef_uv_sec_strength[i] = p->cdef.uv_strengths[i].secondary;
    }
    for (unsigned i = 0; i < 3; ++i) {
        unsigned type = p->loop_filter.frame_restoration_type[i];
        unsigned log = p->loop_filter.log2_restoration_unit_size[i];
        if (type > 3 || (type && (log < 5 || log > 8))) return "invalid restoration unit";
        o->restore.FrameRestorationType[i] = (StdVideoAV1FrameRestorationType)type;
        o->restore.LoopRestorationSize[i] = (log >= 5 && log <= 8) ? log - 5 : 1;
        if (type) {
            v->flags.UsesLr = 1;
            if (i) v->flags.usesChromaLr = 1;
        }
    }
    return assign_refs(o, history, p);
}
