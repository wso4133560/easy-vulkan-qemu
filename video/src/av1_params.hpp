#pragma once
#include "dxva-av1-abi.h"
#include <ffnvcodec/dynlink_cuda.h>
#include <ffnvcodec/dynlink_cuviddec.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace evq::video::av1 {
static_assert(sizeof(DXVA_PicParams_AV1) == 912);
static constexpr unsigned surface_count = 32;
static_assert(sizeof(DXVA_Tile_AV1) == 16);

static void require(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}

static int relative_distance(int a, int b, unsigned bits)
{
    const unsigned half = 1u << (bits - 1);
    const unsigned diff = static_cast<unsigned>(a - b);
    return static_cast<int>(diff & (half - 1)) - static_cast<int>(diff & half);
}

static void set_skip_mode(CUVIDAV1PICPARAMS &av1, const std::array<int, surface_count> &hints,
                          unsigned bits)
{
    if (!av1.skip_mode)
        return;
    require(bits > 0 && bits <= 8, "invalid skip-mode order hint width");
    int past = -1, future = -1;
    std::array<int, 7> ref_hints{};
    for (unsigned i = 0; i < ref_hints.size(); ++i) {
        const unsigned index = av1.ref_frame[i].index;
        require(index < hints.size() && hints[index] >= 0, "missing skip-mode reference");
        ref_hints[i] = hints[index];
        const int delta = relative_distance(ref_hints[i], av1.frame_offset, bits);
        if (delta < 0 && (past < 0 || relative_distance(ref_hints[i], ref_hints[past], bits) > 0))
            past = i;
        if (delta > 0 && (future < 0 || relative_distance(ref_hints[i], ref_hints[future], bits) < 0))
            future = i;
    }
    require(past >= 0, "missing past skip-mode reference");
    if (future < 0) {
        for (unsigned i = 0; i < ref_hints.size(); ++i) {
            if (relative_distance(ref_hints[i], ref_hints[past], bits) < 0 &&
                (future < 0 || relative_distance(ref_hints[i], ref_hints[future], bits) > 0))
                future = i;
        }
    }
    require(future >= 0, "missing second skip-mode reference");
    av1.SkipModeFrame0 = 1 + std::min(past, future);
    av1.SkipModeFrame1 = 1 + std::max(past, future);
}

static bool coded_lossless(const DXVA_PicParams_AV1 &p)
{
    const auto &q = p.quantization;
    if (q.y_dc_delta_q || q.u_dc_delta_q || q.u_ac_delta_q || q.v_dc_delta_q || q.v_ac_delta_q)
        return false;
    for (unsigned i = 0; i < 8; ++i) {
        int base = q.base_qindex;
        if (p.segmentation.feature_mask[i].mask & 1)
            base += p.segmentation.feature_data[i][0];
        if (base > 0)
            return false;
    }
    return true;
}

static CUVIDPICPARAMS translate(const DXVA_PicParams_AV1 &p,
                                const std::array<int, surface_count> &hints)
{
    const auto &c = p.coding;
    const auto &f = p.format;
    const auto &q = p.quantization;
    const auto &l = p.loop_filter;

    require(p.seq_profile == 0 && p.bitdepth == 8 && f.subsampling_x && f.subsampling_y &&
            !f.mono_chrome && !c.film_grain && !c.superres, "unsupported picture format");
    require(p.CurrPicTextureIndex < surface_count, "invalid output surface");
    require(p.tiles.cols && p.tiles.cols <= 64 && p.tiles.rows && p.tiles.rows <= 64,
            "invalid tile grid");
    require(p.tiles.context_update_id < p.tiles.cols * p.tiles.rows, "invalid tile context");
    for (auto ref : p.RefFrameMapTextureIndex)
        require(ref == 0xff || ref < surface_count, "invalid reference surface");
    require(p.order_hint_bits <= 8, "invalid order hint width");

    CUVIDPICPARAMS picture{};
    picture.PicWidthInMbs = (p.width + 15) / 16;
    picture.FrameHeightInMbs = (p.height + 15) / 16;
    picture.CurrPicIdx = p.CurrPicTextureIndex;
    picture.ref_pic_flag = 1;
    picture.intra_pic_flag = f.frame_type == 0 || f.frame_type == 2;

    auto &a = picture.CodecSpecific.av1;
    a.width = p.width;
    a.height = p.height;
    a.frame_offset = p.order_hint;
    a.decodePicIdx = p.CurrPicTextureIndex;
    a.profile = p.seq_profile;
    a.use_128x128_superblock = c.use_128x128_superblock;
    a.subsampling_x = f.subsampling_x;
    a.subsampling_y = f.subsampling_y;
    a.bit_depth_minus8 = p.bitdepth - 8;
    a.enable_filter_intra = c.filter_intra;
    a.enable_intra_edge_filter = c.intra_edge_filter;
    a.enable_interintra_compound = c.interintra_compound;
    a.enable_masked_compound = c.masked_compound;
    a.enable_dual_filter = c.dual_filter;
    a.enable_order_hint = p.order_hint_bits > 0;
    a.order_hint_bits_minus1 = p.order_hint_bits ? p.order_hint_bits - 1 : 0;
    a.enable_jnt_comp = c.jnt_comp;
    a.enable_cdef = c.cdef;
    a.enable_restoration = c.restoration;
    a.frame_type = f.frame_type;
    a.show_frame = f.show_frame;
    a.disable_cdf_update = c.disable_cdf_update;
    a.allow_screen_content_tools = c.screen_content_tools;
    a.force_integer_mv = c.integer_mv;
    a.allow_intrabc = c.intrabc;
    a.allow_high_precision_mv = c.high_precision_mv;
    a.interp_filter = p.interp_filter;
    a.switchable_motion_mode = c.switchable_motion_mode;
    a.use_ref_frame_mvs = c.use_ref_frame_mvs;
    a.disable_frame_end_update_cdf = c.disable_frame_end_update_cdf;
    a.delta_q_present = q.delta_q_present;
    a.delta_q_res = q.delta_q_res;
    a.using_qmatrix = q.qm_y != 0xff;
    a.coded_lossless = coded_lossless(p);
    a.tx_mode = c.tx_mode;
    a.reference_mode = c.reference_mode;
    a.allow_warped_motion = c.warped_motion;
    a.reduced_tx_set = c.reduced_tx_set;
    a.skip_mode = c.skip_mode;

    a.num_tile_cols = p.tiles.cols;
    a.num_tile_rows = p.tiles.rows;
    a.context_update_tile_id = p.tiles.context_update_id;
    std::copy_n(p.tiles.widths, p.tiles.cols, a.tile_widths);
    std::copy_n(p.tiles.heights, p.tiles.rows, a.tile_heights);

    a.cdef_damping_minus_3 = p.cdef.damping;
    a.cdef_bits = p.cdef.bits;
    for (unsigned i = 0; i < (1u << p.cdef.bits); ++i) {
        a.cdef_y_strength[i] = p.cdef.y_strengths[i].primary | (p.cdef.y_strengths[i].secondary << 4);
        a.cdef_uv_strength[i] = p.cdef.uv_strengths[i].primary | (p.cdef.uv_strengths[i].secondary << 4);
    }

    a.base_qindex = q.base_qindex;
    a.qp_y_dc_delta_q = q.y_dc_delta_q;
    a.qp_u_dc_delta_q = q.u_dc_delta_q;
    a.qp_v_dc_delta_q = q.v_dc_delta_q;
    a.qp_u_ac_delta_q = q.u_ac_delta_q;
    a.qp_v_ac_delta_q = q.v_ac_delta_q;
    if (a.using_qmatrix) {
        a.qm_y = q.qm_y;
        a.qm_u = q.qm_u;
        a.qm_v = q.qm_v;
    }

    a.segmentation_enabled = p.segmentation.enabled;
    a.segmentation_update_map = p.segmentation.update_map;
    a.segmentation_update_data = p.segmentation.update_data;
    a.segmentation_temporal_update = p.segmentation.temporal_update;
    for (unsigned i = 0; i < 8; ++i) {
        a.segmentation_feature_mask[i] = p.segmentation.feature_mask[i].mask;
        std::copy_n(p.segmentation.feature_data[i], 8, a.segmentation_feature_data[i]);
    }

    a.loop_filter_level[0] = l.filter_level[0];
    a.loop_filter_level[1] = l.filter_level[1];
    a.loop_filter_level_u = l.filter_level_u;
    a.loop_filter_level_v = l.filter_level_v;
    a.loop_filter_sharpness = l.sharpness_level;
    a.loop_filter_delta_enabled = l.mode_ref_delta_enabled;
    a.loop_filter_delta_update = l.mode_ref_delta_update;
    std::copy_n(l.mode_deltas, 2, a.loop_filter_mode_deltas);
    std::copy_n(l.ref_deltas, 8, a.loop_filter_ref_deltas);
    a.delta_lf_present = l.delta_lf_present;
    a.delta_lf_res = l.delta_lf_res;
    a.delta_lf_multi = l.delta_lf_multi;
    for (unsigned i = 0; i < 3; ++i) {
        a.lr_type[i] = l.frame_restoration_type[i];
        if (a.lr_type[i] == 0)
            continue;
        require(l.log2_restoration_unit_size[i] >= 5 && l.log2_restoration_unit_size[i] <= 8,
                "invalid restoration unit size");
        a.lr_unit_size[i] = l.log2_restoration_unit_size[i] - 5;
    }

    std::copy_n(p.RefFrameMapTextureIndex, 8, a.ref_frame_map);
    for (unsigned i = 0; i < 7; ++i) {
        const auto &ref = p.frame_refs[i];
        require(ref.Index == 0xff || ref.Index < 8, "invalid named reference index");
        a.ref_frame[i].index = ref.Index == 0xff ? 0xff : a.ref_frame_map[ref.Index];
        a.ref_frame[i].width = ref.width;
        a.ref_frame[i].height = ref.height;
        a.global_motion[i].invalid = ref.wminvalid || ref.wmtype == 0;
        a.global_motion[i].wmtype = ref.wmtype;
        std::copy_n(ref.wmmat, 6, a.global_motion[i].wmmat);
    }
    require(p.primary_ref_frame <= 7, "invalid primary reference index");
    a.primary_ref_frame = p.primary_ref_frame == 7 ? 0xff : a.ref_frame[p.primary_ref_frame].index;
    set_skip_mode(a, hints, p.order_hint_bits);
    return picture;
}
} // namespace evq::video::av1
