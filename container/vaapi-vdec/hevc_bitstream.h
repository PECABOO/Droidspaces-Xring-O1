// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// hevc_bitstream.h - Clean-room HEVC/H.265 Annex-B bitstream synthesis for the
// T74 Phase 2 VA-API driver.
//
// Synthesizes Annex-B VPS (NAL type 32), SPS (NAL type 33) and PPS (NAL type
// 34) from VAPictureParameterBufferHEVC (+ optional VAIQMatrixBufferHEVC) and
// wraps HEVC slice NAL units with Annex-B start codes.

#ifndef U2604_HEVC_BITSTREAM_H
#define U2604_HEVC_BITSTREAM_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "h264_bitstream.h"

namespace u2604 {

struct HevcParamSets {
    std::vector<uint8_t> vps_nal;  // 2-byte NAL header + EBSP, no start code
    std::vector<uint8_t> sps_nal;
    std::vector<uint8_t> pps_nal;
    std::vector<uint8_t> annexb;   // VPS + SPS + PPS with 00 00 00 01
};

inline void hevc_write_nal_header(BitWriter& w, uint8_t nal_type,
                                  uint8_t layer_id = 0,
                                  uint8_t temporal_id_plus1 = 1) {
    w.write_bit(0);  // forbidden_zero_bit
    w.write_bits(nal_type & 0x3fu, 6);
    w.write_bits(layer_id & 0x3fu, 6);
    w.write_bits(temporal_id_plus1 & 0x7u, 3);
}

inline uint32_t hevc_level_idc_for_dims(uint32_t width, uint32_t height) {
    const uint64_t area = static_cast<uint64_t>(width) * height;
    if (area > 1920ull * 1080ull) {
        return 153u;  // level 5.1
    }
    if (area > 1280ull * 720ull) {
        return 120u;  // level 4.0
    }
    return 93u;       // level 3.1
}

// profile_tier_level(profilePresentFlag=1, maxNumSubLayersMinus1=0) for
// HEVC Main (general_profile_idc = 1) or Main 10 (general_profile_idc = 2).
inline void hevc_write_profile_tier_level(BitWriter& w, uint32_t level_idc,
                                          uint32_t profile_idc = 1u) {
    const uint32_t pidc = (profile_idc == 2u) ? 2u : 1u;
    w.write_bits(0, 2);     // general_profile_space = 0
    w.write_bit(0);         // general_tier_flag = 0 (Main tier)
    w.write_bits(pidc, 5);  // general_profile_idc (1=Main, 2=Main 10)
    for (int j = 0; j < 32; ++j) {
        w.write_bit(static_cast<uint32_t>(j) == pidc ? 1u : 0u);
    }
    w.write_bit(1);  // general_progressive_source_flag
    w.write_bit(0);  // general_interlaced_source_flag
    w.write_bit(1);  // general_non_packed_constraint_flag
    w.write_bit(1);  // general_frame_only_constraint_flag
    // For Main / Main 10 profile: general_reserved_zero_43bits + inbld bit.
    for (int i = 0; i < 44; ++i) {
        w.write_bit(0);
    }
    w.write_bits(level_idc & 0xffu, 8);  // general_level_idc
}

inline uint32_t hevc_profile_idc_for_pp(
    const VAPictureParameterBufferHEVC& pp) {
    return (pp.bit_depth_luma_minus8 > 0u || pp.bit_depth_chroma_minus8 > 0u)
               ? 2u
               : 1u;
}

inline void hevc_write_scaling_list_data(BitWriter& w,
                                         const VAIQMatrixBufferHEVC& iq) {
    for (int size_id = 0; size_id < 4; ++size_id) {
        const int matrix_count = (size_id == 3) ? 2 : 6;
        const int coef_num = std::min(64, 1 << (4 + (size_id << 1)));
        for (int m = 0; m < matrix_count; ++m) {
            const uint8_t* vals = nullptr;
            switch (size_id) {
                case 0:
                    vals = iq.ScalingList4x4[m];
                    break;
                case 1:
                    vals = iq.ScalingList8x8[m];
                    break;
                case 2:
                    vals = iq.ScalingList16x16[m];
                    break;
                default:
                    vals = iq.ScalingList32x32[m];
                    break;
            }
            // scaling_list_pred_mode_flag=1: explicit delta coefficients.
            w.write_bit(1);
            if (size_id > 1) {
                int dc = (size_id == 2) ? iq.ScalingListDC16x16[m]
                                        : iq.ScalingListDC32x32[m];
                if (dc <= 0) {
                    dc = 8;
                }
                w.write_se(dc - 8);
            }
            int last = 8;
            for (int i = 0; i < coef_num; ++i) {
                int v = vals != nullptr ? vals[i] : 0;
                if (v <= 0) {
                    v = last;
                }
                if (v > 255) {
                    v = 255;
                }
                w.write_se(v - last);
                last = v;
            }
        }
    }
}

struct HevcRpsBuilder {
    std::vector<uint32_t> negative_abs;
    std::vector<uint32_t> positive_abs;
};

inline HevcRpsBuilder hevc_collect_rps(const VAPictureParameterBufferHEVC& pp) {
    HevcRpsBuilder rps;
    const int32_t cur_poc = pp.CurrPic.pic_order_cnt;
    std::vector<int64_t> neg;
    std::vector<int64_t> pos;
    for (const VAPictureHEVC& ref : pp.ReferenceFrames) {
        if ((ref.flags & VA_PICTURE_HEVC_INVALID) != 0) {
            continue;
        }
        if (ref.picture_id == VA_INVALID_SURFACE) {
            continue;
        }
        const bool before = (ref.flags & VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE) != 0;
        const bool after = (ref.flags & VA_PICTURE_HEVC_RPS_ST_CURR_AFTER) != 0;
        if (!before && !after) {
            continue;
        }
        int64_t delta = static_cast<int64_t>(ref.pic_order_cnt) -
                        static_cast<int64_t>(cur_poc);
        if (before) {
            if (delta >= 0) {
                delta = (delta == 0) ? -1 : -delta;
            }
            neg.push_back(-delta);
        } else {
            if (delta <= 0) {
                delta = (delta == 0) ? 1 : -delta;
            }
            pos.push_back(delta);
        }
    }
    if (neg.empty() && pos.empty()) {
        // Fallback for callers that do not populate the RPS_*_CURR flags:
        // derive short-term deltas from valid DPB ReferenceFrames POCs.
        for (const VAPictureHEVC& ref : pp.ReferenceFrames) {
            if ((ref.flags & VA_PICTURE_HEVC_INVALID) != 0) {
                continue;
            }
            if (ref.picture_id == VA_INVALID_SURFACE) {
                continue;
            }
            const int64_t delta = static_cast<int64_t>(ref.pic_order_cnt) -
                                  static_cast<int64_t>(cur_poc);
            if (delta < 0) {
                neg.push_back(-delta);
            } else if (delta > 0) {
                pos.push_back(delta);
            }
        }
    }
    std::sort(neg.begin(), neg.end());
    neg.erase(std::unique(neg.begin(), neg.end()), neg.end());
    std::sort(pos.begin(), pos.end());
    pos.erase(std::unique(pos.begin(), pos.end()), pos.end());
    const size_t max_entries = 15;
    for (int64_t v : neg) {
        if (rps.negative_abs.size() >= max_entries) {
            break;
        }
        if (v > 0 && v <= 0xffffff) {
            rps.negative_abs.push_back(static_cast<uint32_t>(v));
        }
    }
    for (int64_t v : pos) {
        if (rps.positive_abs.size() >= max_entries) {
            break;
        }
        if (v > 0 && v <= 0xffffff) {
            rps.positive_abs.push_back(static_cast<uint32_t>(v));
        }
    }
    return rps;
}

inline void hevc_write_short_term_rps(BitWriter& w, bool write_inter_flag,
                                      const HevcRpsBuilder& rps) {
    if (write_inter_flag) {
        w.write_bit(0);  // inter_ref_pic_set_prediction_flag = 0
    }
    w.write_ue(static_cast<uint32_t>(rps.negative_abs.size()));
    w.write_ue(static_cast<uint32_t>(rps.positive_abs.size()));
    uint32_t prev = 0;
    for (uint32_t abs_val : rps.negative_abs) {
        const uint32_t delta_minus1 =
            abs_val > prev + 1u ? abs_val - prev - 1u : 0u;
        w.write_ue(delta_minus1);
        w.write_bit(1);  // used_by_curr_pic_s0_flag
        prev = abs_val;
    }
    prev = 0;
    for (uint32_t abs_val : rps.positive_abs) {
        const uint32_t delta_minus1 =
            abs_val > prev + 1u ? abs_val - prev - 1u : 0u;
        w.write_ue(delta_minus1);
        w.write_bit(1);  // used_by_curr_pic_s1_flag
        prev = abs_val;
    }
}

inline std::vector<uint8_t> hevc_make_nals(uint8_t nal_type,
                                           const std::vector<uint8_t>& rbsp) {
    std::vector<uint8_t> out;
    out.reserve(2 + rbsp.size() + rbsp.size() / 64u + 4u);
    BitWriter hdr;
    hevc_write_nal_header(hdr, nal_type);
    const std::vector<uint8_t> hdr_bytes = hdr.finish();
    out.insert(out.end(), hdr_bytes.begin(), hdr_bytes.end());
    const std::vector<uint8_t> ebsp = escape_rbsp(rbsp);
    out.insert(out.end(), ebsp.begin(), ebsp.end());
    return out;
}

inline std::vector<uint8_t> hevc_make_vps_rbsp(
    const VAPictureParameterBufferHEVC& pp) {
    BitWriter w;
    const uint32_t max_dec =
        std::min<uint32_t>(pp.sps_max_dec_pic_buffering_minus1 & 0x1fu, 15u);
    // VA-API is decode-order; force max_num_reorder_pics=0 so stateful VPU
    // decoders emit each frame immediately instead of stalling vaSyncSurface().
    const uint32_t max_reorder = 0u;

    w.write_bits(0, 4);   // vps_video_parameter_set_id
    w.write_bit(1);       // vps_base_layer_internal_flag
    w.write_bit(1);       // vps_base_layer_available_flag
    w.write_bits(0, 6);   // vps_max_layers_minus1
    w.write_bits(0, 3);   // vps_max_sub_layers_minus1
    w.write_bit(1);       // vps_temporal_id_nesting_flag
    w.write_bits(0xffffu, 16);  // vps_reserved_0xffff_16bits
    hevc_write_profile_tier_level(
        w, hevc_level_idc_for_dims(pp.pic_width_in_luma_samples,
                                   pp.pic_height_in_luma_samples),
        hevc_profile_idc_for_pp(pp));
    w.write_bit(0);  // vps_sub_layer_ordering_info_present_flag
    w.write_ue(max_dec);      // vps_max_dec_pic_buffering_minus1[0]
    w.write_ue(max_reorder);  // vps_max_num_reorder_pics[0]
    w.write_ue(0);            // vps_max_latency_increase_plus1[0]
    w.write_bits(0, 6);  // vps_max_layer_id
    w.write_ue(0);       // vps_num_layer_sets_minus1
    w.write_bit(0);      // vps_timing_info_present_flag
    w.write_bit(0);      // vps_extension_flag
    w.rbsp_trailing_bits();
    return w.finish();
}

inline std::vector<uint8_t> hevc_make_sps_rbsp(
    const VAPictureParameterBufferHEVC& pp, const VAIQMatrixBufferHEVC* iq) {
    BitWriter w;
    const uint32_t max_dec =
        std::min<uint32_t>(pp.sps_max_dec_pic_buffering_minus1 & 0x1fu, 15u);
    // VA-API is decode-order; force max_num_reorder_pics=0 so stateful VPU
    // decoders emit each frame immediately instead of stalling vaSyncSurface().
    const uint32_t max_reorder = 0u;
    const uint32_t chroma = [&]() {
        uint32_t c = pp.pic_fields.bits.chroma_format_idc;
        return c == 0 ? 1u : std::min<uint32_t>(c, 3u);
    }();

    w.write_bits(0, 4);  // sps_video_parameter_set_id
    w.write_bits(0, 3);  // sps_max_sub_layers_minus1
    w.write_bit(1);      // sps_temporal_id_nesting_flag
    hevc_write_profile_tier_level(
        w, hevc_level_idc_for_dims(pp.pic_width_in_luma_samples,
                                   pp.pic_height_in_luma_samples),
        hevc_profile_idc_for_pp(pp));
    w.write_ue(0);  // sps_seq_parameter_set_id
    w.write_ue(chroma);
    if (chroma == 3) {
        w.write_bit(pp.pic_fields.bits.separate_colour_plane_flag & 1u);
    }
    w.write_ue(pp.pic_width_in_luma_samples);
    w.write_ue(pp.pic_height_in_luma_samples);
    w.write_bit(0);  // conformance_window_flag
    w.write_ue(pp.bit_depth_luma_minus8 & 0xfu);
    w.write_ue(pp.bit_depth_chroma_minus8 & 0xfu);
    w.write_ue(pp.log2_max_pic_order_cnt_lsb_minus4 & 0xfu);

    w.write_bit(0);  // sps_sub_layer_ordering_info_present_flag
    w.write_ue(max_dec);      // sps_max_dec_pic_buffering_minus1[0]
    w.write_ue(max_reorder);  // sps_max_num_reorder_pics[0]
    w.write_ue(0);            // sps_max_latency_increase_plus1[0]

    w.write_ue(pp.log2_min_luma_coding_block_size_minus3 & 0xfu);
    w.write_ue(pp.log2_diff_max_min_luma_coding_block_size & 0xfu);
    w.write_ue(pp.log2_min_transform_block_size_minus2 & 0xfu);
    w.write_ue(pp.log2_diff_max_min_transform_block_size & 0xfu);
    w.write_ue(pp.max_transform_hierarchy_depth_inter & 0xfu);
    w.write_ue(pp.max_transform_hierarchy_depth_intra & 0xfu);

    const bool scaling_enabled =
        (pp.pic_fields.bits.scaling_list_enabled_flag & 1u) != 0;
    w.write_bit(scaling_enabled ? 1u : 0u);
    if (scaling_enabled) {
        if (iq != nullptr) {
            w.write_bit(1);  // sps_scaling_list_data_present_flag
            hevc_write_scaling_list_data(w, *iq);
        } else {
            w.write_bit(0);  // use default scaling lists
        }
    }

    w.write_bit(pp.pic_fields.bits.amp_enabled_flag & 1u);
    w.write_bit(pp.slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag & 1u);
    const bool pcm_enabled = (pp.pic_fields.bits.pcm_enabled_flag & 1u) != 0;
    w.write_bit(pcm_enabled ? 1u : 0u);
    if (pcm_enabled) {
        w.write_bits(pp.pcm_sample_bit_depth_luma_minus1 & 0xfu, 4);
        w.write_bits(pp.pcm_sample_bit_depth_chroma_minus1 & 0xfu, 4);
        w.write_ue(pp.log2_min_pcm_luma_coding_block_size_minus3 & 0xfu);
        w.write_ue(pp.log2_diff_max_min_pcm_luma_coding_block_size & 0xfu);
        w.write_bit(pp.pic_fields.bits.pcm_loop_filter_disabled_flag & 1u);
    }

    // Always signal num_short_term_ref_pic_sets = 0: the VA buffer does not
    // carry original SPS RPS tables and future delta_pocs are unknown.  Any
    // slice header referencing SPS RPS entries is rewritten to an inline RPS
    // from the current picture's ReferenceFrames before submission.
    w.write_ue(0);  // num_short_term_ref_pic_sets

    const bool long_term_present =
        (pp.slice_parsing_fields.bits.long_term_ref_pics_present_flag & 1u) != 0;
    w.write_bit(long_term_present ? 1u : 0u);
    if (long_term_present) {
        uint32_t num_lt_sps = pp.num_long_term_ref_pic_sps;
        if (num_lt_sps > 32u) {
            num_lt_sps = 32u;
        }
        w.write_ue(num_lt_sps);
        const int poc_bits =
            4 + (pp.log2_max_pic_order_cnt_lsb_minus4 & 0xfu);
        for (uint32_t i = 0; i < num_lt_sps; ++i) {
            w.write_bits(0, std::min(poc_bits, 20));
            w.write_bit(1);  // used_by_curr_pic_lt_sps_flag
        }
    }

    w.write_bit(pp.slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag & 1u);
    w.write_bit(pp.pic_fields.bits.strong_intra_smoothing_enabled_flag & 1u);
    w.write_bit(0);  // vui_parameters_present_flag
    w.write_bit(0);  // sps_extension_present_flag
    w.rbsp_trailing_bits();
    return w.finish();
}

inline std::vector<uint8_t> hevc_make_pps_rbsp(
    const VAPictureParameterBufferHEVC& pp, uint32_t pps_id) {
    BitWriter w;
    w.write_ue(pps_id);
    w.write_ue(0);  // pps_seq_parameter_set_id
    w.write_bit(pp.slice_parsing_fields.bits.dependent_slice_segments_enabled_flag & 1u);
    w.write_bit(pp.slice_parsing_fields.bits.output_flag_present_flag & 1u);
    w.write_bits(pp.num_extra_slice_header_bits & 0x7u, 3);
    w.write_bit(pp.pic_fields.bits.sign_data_hiding_enabled_flag & 1u);
    w.write_bit(pp.slice_parsing_fields.bits.cabac_init_present_flag & 1u);
    w.write_ue(std::min<uint32_t>(pp.num_ref_idx_l0_default_active_minus1 & 0x1fu, 14u));
    w.write_ue(std::min<uint32_t>(pp.num_ref_idx_l1_default_active_minus1 & 0x1fu, 14u));
    w.write_se(pp.init_qp_minus26);
    w.write_bit(pp.pic_fields.bits.constrained_intra_pred_flag & 1u);
    w.write_bit(pp.pic_fields.bits.transform_skip_enabled_flag & 1u);
    const bool cu_qp_delta =
        (pp.pic_fields.bits.cu_qp_delta_enabled_flag & 1u) != 0;
    w.write_bit(cu_qp_delta ? 1u : 0u);
    if (cu_qp_delta) {
        w.write_ue(pp.diff_cu_qp_delta_depth & 0xfu);
    }
    w.write_se(pp.pps_cb_qp_offset);
    w.write_se(pp.pps_cr_qp_offset);
    w.write_bit(pp.slice_parsing_fields.bits.pps_slice_chroma_qp_offsets_present_flag & 1u);
    w.write_bit(pp.pic_fields.bits.weighted_pred_flag & 1u);
    w.write_bit(pp.pic_fields.bits.weighted_bipred_flag & 1u);
    w.write_bit(pp.pic_fields.bits.transquant_bypass_enabled_flag & 1u);

    const bool tiles_enabled = (pp.pic_fields.bits.tiles_enabled_flag & 1u) != 0;
    w.write_bit(tiles_enabled ? 1u : 0u);
    w.write_bit(pp.pic_fields.bits.entropy_coding_sync_enabled_flag & 1u);
    if (tiles_enabled) {
        const uint32_t cols =
            std::min<uint32_t>(pp.num_tile_columns_minus1 & 0xffu, 19u);
        const uint32_t rows =
            std::min<uint32_t>(pp.num_tile_rows_minus1 & 0xffu, 21u);
        w.write_ue(cols);
        w.write_ue(rows);
        // Write explicit tile column/row sizes carried in the VA buffer so
        // hardware finds the same tile boundaries as the original stream.
        w.write_bit(0);  // uniform_spacing_flag = 0
        for (uint32_t i = 0; i < cols; ++i) {
            w.write_ue(pp.column_width_minus1[i]);
        }
        for (uint32_t i = 0; i < rows; ++i) {
            w.write_ue(pp.row_height_minus1[i]);
        }
        w.write_bit(pp.pic_fields.bits.loop_filter_across_tiles_enabled_flag & 1u);
    }
    w.write_bit(pp.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag & 1u);

    // Always signal deblocking_filter_control_present_flag so slice header
    // syntax matches the flags carried in VAPictureParameterBufferHEVC.
    w.write_bit(1);  // deblocking_filter_control_present_flag
    const bool override_enabled =
        (pp.slice_parsing_fields.bits.deblocking_filter_override_enabled_flag & 1u) != 0;
    const bool filter_disabled =
        (pp.slice_parsing_fields.bits.pps_disable_deblocking_filter_flag & 1u) != 0;
    w.write_bit(override_enabled ? 1u : 0u);
    w.write_bit(filter_disabled ? 1u : 0u);
    if (!filter_disabled) {
        w.write_se(pp.pps_beta_offset_div2);
        w.write_se(pp.pps_tc_offset_div2);
    }

    w.write_bit(0);  // pps_scaling_list_data_present_flag (SPS carries lists)
    w.write_bit(pp.slice_parsing_fields.bits.lists_modification_present_flag & 1u);
    w.write_ue(pp.log2_parallel_merge_level_minus2 & 0xfu);
    w.write_bit(pp.slice_parsing_fields.bits.slice_segment_header_extension_present_flag & 1u);
    w.write_bit(0);  // pps_extension_present_flag
    w.rbsp_trailing_bits();
    return w.finish();
}

inline HevcParamSets synthesize_hevc_ps(
    const VAPictureParameterBufferHEVC& pp, const VAIQMatrixBufferHEVC* iq,
    uint32_t pps_id = 0) {
    HevcParamSets ps;
    ps.vps_nal = hevc_make_nals(32, hevc_make_vps_rbsp(pp));
    ps.sps_nal = hevc_make_nals(33, hevc_make_sps_rbsp(pp, iq));
    ps.pps_nal = hevc_make_nals(34, hevc_make_pps_rbsp(pp, pps_id));
    ps.annexb.reserve(12 + ps.vps_nal.size() + ps.sps_nal.size() + ps.pps_nal.size());
    append_annexb_nal(ps.annexb, ps.vps_nal.data(), ps.vps_nal.size());
    append_annexb_nal(ps.annexb, ps.sps_nal.data(), ps.sps_nal.size());
    append_annexb_nal(ps.annexb, ps.pps_nal.data(), ps.pps_nal.size());
    return ps;
}

// ---------------------------------------------------------------------------
// HEVC slice prefix parsing / access unit wrapping
// ---------------------------------------------------------------------------

struct HevcSlicePrefix {
    bool valid = false;
    uint32_t nal_type = 0;
    uint32_t temporal_id_plus1 = 0;
    uint32_t pps_id = 0;
    bool first_slice_segment_in_pic = false;
};

inline HevcSlicePrefix parse_hevc_slice_prefix(const uint8_t* data, size_t len) {
    HevcSlicePrefix info;
    if (data == nullptr || len < 2) {
        return info;
    }
    skip_annexb_start_code(&data, &len);
    if (len < 2) {
        return info;
    }
    const uint8_t b0 = data[0];
    const uint8_t b1 = data[1];
    info.nal_type = (b0 >> 1) & 0x3fu;
    info.temporal_id_plus1 = b1 & 0x7u;
    info.valid = true;

    const std::vector<uint8_t> rbsp = unescape_rbsp(data + 2, len - 2);
    BitReader br(rbsp.data(), rbsp.size());
    uint32_t bit = 0;
    if (br.read_bit(&bit)) {
        info.first_slice_segment_in_pic = (bit != 0);
    }
    if (info.nal_type >= 16u && info.nal_type <= 23u) {
        if (!br.read_bit(&bit)) {
            return info;
        }
    }
    uint32_t pps_id = 0;
    if (br.read_ue(&pps_id)) {
        info.pps_id = pps_id;
    }
    return info;
}

inline bool hevc_nal_type_is_irap(uint32_t nal_type) {
    return nal_type >= 16u && nal_type <= 23u;
}


// ---------------------------------------------------------------------------
// HEVC slice header inline-RPS rewriting
// ---------------------------------------------------------------------------

inline int hevc_ceil_log2_u32(uint32_t value) {
    if (value <= 1u) {
        return 0;
    }
    int bits = 0;
    uint32_t v = value - 1u;
    while (v != 0u) {
        v >>= 1;
        ++bits;
    }
    return bits;
}

inline void hevc_write_bit_range(BitWriter& w, const uint8_t* data,
                                 size_t from_bit, size_t to_bit) {
    for (size_t i = from_bit; i < to_bit; ++i) {
        w.write_bit((data[i >> 3] >> (7u - (i & 7u))) & 1u);
    }
}

inline int hevc_last_one_bit_index(uint8_t byte) {
    for (int i = 7; i >= 0; --i) {
        if ((byte & static_cast<uint8_t>(0x80u >> i)) != 0u) {
            return i;
        }
    }
    return -1;
}

// Unescape just enough EBSP bytes to produce target_rbsp_bytes payload bytes.
// Returns the number of EBSP bytes consumed in *ebsp_used_out.
inline bool hevc_unescape_prefix_to_rbsp(const uint8_t* ebsp, size_t ebsp_len,
                                         size_t target_rbsp_bytes,
                                         std::vector<uint8_t>* out_rbsp,
                                         size_t* ebsp_used_out) {
    if (ebsp == nullptr || out_rbsp == nullptr || ebsp_used_out == nullptr ||
        target_rbsp_bytes == 0) {
        return false;
    }
    out_rbsp->clear();
    out_rbsp->reserve(target_rbsp_bytes);
    size_t zeros = 0;
    size_t used = 0;
    for (size_t i = 0; i < ebsp_len && out_rbsp->size() < target_rbsp_bytes;
         ++i) {
        const uint8_t b = ebsp[i];
        used = i + 1;
        if (zeros >= 2u && b == 0x03u) {
            zeros = 0;
            continue;
        }
        out_rbsp->push_back(b);
        if (b == 0x00u) {
            ++zeros;
        } else {
            zeros = 0;
        }
    }
    *ebsp_used_out = used;
    return out_rbsp->size() == target_rbsp_bytes;
}

enum class HevcSliceRewriteState {
    kError,
    kNoRewrite,
    kRewrite,
};

struct HevcSliceHeaderRewriteInfo {
    size_t pos_flag = 0;
    size_t pos_after_idx = 0;
    size_t content_end_bits = 0;
    size_t align_end_bits = 0;
};

// Parse slice_segment_header() (ITU-T H.265 7.3.6.1) from unescaped slice
// payload RBSP up to and including byte_alignment().  Returns kNoRewrite when
// the slice already carries an inline RPS (flag == 0), is a dependent slice,
// or is an IDR/unsupported type; returns kRewrite with bit offsets when the
// header references an SPS RPS entry (flag == 1).
inline HevcSliceRewriteState hevc_parse_slice_header_for_rewrite(
    const VAPictureParameterBufferHEVC& pp, uint8_t nal_type,
    const uint8_t* rbsp, size_t rbsp_bits,
    HevcSliceHeaderRewriteInfo* out) {
    if (rbsp == nullptr || out == nullptr || rbsp_bits < 8u) {
        return HevcSliceRewriteState::kError;
    }
    BitReader br(rbsp, (rbsp_bits + 7u) / 8u);
    uint32_t bit = 0;
    uint32_t u = 0;
    int32_t sv = 0;
    if (!br.read_bit(&bit)) {
        return HevcSliceRewriteState::kError;
    }
    const bool first_slice = bit != 0u;
    if (nal_type >= 16u && nal_type <= 23u) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
    }
    if (!br.read_ue(&u)) {
        return HevcSliceRewriteState::kError;
    }
    if (!first_slice) {
        if (pp.slice_parsing_fields.bits.dependent_slice_segments_enabled_flag) {
            if (!br.read_bit(&bit)) {
                return HevcSliceRewriteState::kError;
            }
            if (bit != 0u) {
                return HevcSliceRewriteState::kNoRewrite;
            }
        }
        const uint32_t ctb_log2 =
            (pp.log2_min_luma_coding_block_size_minus3 & 0xfu) + 3u +
            (pp.log2_diff_max_min_luma_coding_block_size & 0xfu);
        if (ctb_log2 < 3u || ctb_log2 > 8u ||
            pp.pic_width_in_luma_samples == 0 ||
            pp.pic_height_in_luma_samples == 0) {
            return HevcSliceRewriteState::kError;
        }
        const uint32_t ctb = 1u << ctb_log2;
        const uint32_t ctbs_w =
            (pp.pic_width_in_luma_samples + ctb - 1u) / ctb;
        const uint32_t ctbs_h =
            (pp.pic_height_in_luma_samples + ctb - 1u) / ctb;
        const uint64_t ctb_count =
            static_cast<uint64_t>(ctbs_w) * static_cast<uint64_t>(ctbs_h);
        if (ctb_count == 0 || ctb_count > 0xffffffffull) {
            return HevcSliceRewriteState::kError;
        }
        const int addr_bits =
            hevc_ceil_log2_u32(static_cast<uint32_t>(ctb_count));
        if (addr_bits > 0 &&
            !br.skip_bits(static_cast<size_t>(addr_bits))) {
            return HevcSliceRewriteState::kError;
        }
    }
    const uint32_t extra_bits = pp.num_extra_slice_header_bits & 0x7u;
    for (uint32_t i = 0; i < extra_bits; ++i) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
    }
    if (!br.read_ue(&u)) {
        return HevcSliceRewriteState::kError;
    }
    const uint32_t slice_type = u;
    if (slice_type > 2u) {
        return HevcSliceRewriteState::kNoRewrite;
    }
    if (pp.slice_parsing_fields.bits.output_flag_present_flag) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
    }
    const uint32_t chroma_cfg = pp.pic_fields.bits.chroma_format_idc;
    const uint32_t chroma =
        chroma_cfg == 0 ? 1u : std::min<uint32_t>(chroma_cfg, 3u);
    const bool separate_plane =
        chroma == 3u &&
        ((pp.pic_fields.bits.separate_colour_plane_flag & 1u) != 0);
    if (separate_plane) {
        if (!br.read_bits(2, &bit)) {
            return HevcSliceRewriteState::kError;
        }
    }
    if (nal_type == 19u || nal_type == 20u) {
        return HevcSliceRewriteState::kNoRewrite;
    }
    const uint32_t log2_poc =
        4u + (pp.log2_max_pic_order_cnt_lsb_minus4 & 0xfu);
    if (!br.skip_bits(log2_poc)) {
        return HevcSliceRewriteState::kError;
    }
    out->pos_flag = br.bit_offset();
    if (!br.read_bit(&bit)) {
        return HevcSliceRewriteState::kError;
    }
    if (bit == 0u) {
        return HevcSliceRewriteState::kNoRewrite;
    }
    if (pp.num_short_term_ref_pic_sets > 1u) {
        const uint32_t ns = std::min<uint32_t>(pp.num_short_term_ref_pic_sets, 64u);
        const int idx_bits = hevc_ceil_log2_u32(ns);
        if (idx_bits > 0 && !br.skip_bits(static_cast<size_t>(idx_bits))) {
            return HevcSliceRewriteState::kError;
        }
    }
    out->pos_after_idx = br.bit_offset();

    // Parse the remainder of slice_segment_header() up to byte_alignment().
    const uint32_t chroma_array_type = separate_plane ? 0u : chroma;
    if (pp.slice_parsing_fields.bits.long_term_ref_pics_present_flag) {
        uint32_t num_lt_sps = std::min<uint32_t>(pp.num_long_term_ref_pic_sps, 32u);
        uint32_t num_lt_sent = 0;
        if (num_lt_sps > 0) {
            if (!br.read_ue(&u) || u > 64u) {
                return HevcSliceRewriteState::kError;
            }
            num_lt_sent = u;
        }
        if (!br.read_ue(&u) || u > 64u) {
            return HevcSliceRewriteState::kError;
        }
        const uint32_t num_lt_pics = u;
        const uint64_t total =
            static_cast<uint64_t>(num_lt_sent) + num_lt_pics;
        if (total > 64u) {
            return HevcSliceRewriteState::kError;
        }
        for (uint64_t i = 0; i < total; ++i) {
            if (i < num_lt_sent) {
                if (num_lt_sps > 1u) {
                    const int idx_bits = hevc_ceil_log2_u32(num_lt_sps);
                    if (idx_bits > 0 &&
                        !br.skip_bits(static_cast<size_t>(idx_bits))) {
                        return HevcSliceRewriteState::kError;
                    }
                }
            } else {
                if (!br.skip_bits(log2_poc) || !br.read_bit(&bit)) {
                    return HevcSliceRewriteState::kError;
                }
            }
            if (!br.read_bit(&bit)) {
                return HevcSliceRewriteState::kError;
            }
            if (bit != 0u) {
                if (!br.read_ue(&u) || u > 0xffffu) {
                    return HevcSliceRewriteState::kError;
                }
            }
        }
    }
    bool slice_tmvp = false;
    if (pp.slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
        slice_tmvp = bit != 0u;
    }
    bool sao_luma = false;
    bool sao_chroma = false;
    if (pp.slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
        sao_luma = bit != 0u;
        if (chroma_array_type != 0u) {
            if (!br.read_bit(&bit)) {
                return HevcSliceRewriteState::kError;
            }
            sao_chroma = bit != 0u;
        }
    }
    if (slice_type == 0u || slice_type == 1u) {
        uint32_t l0 =
            std::min<uint32_t>(pp.num_ref_idx_l0_default_active_minus1 & 0x1fu, 14u);
        uint32_t l1 =
            std::min<uint32_t>(pp.num_ref_idx_l1_default_active_minus1 & 0x1fu, 14u);
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
        if (bit != 0u) {
            if (!br.read_ue(&u) || u > 14u) {
                return HevcSliceRewriteState::kError;
            }
            l0 = u;
            if (slice_type == 0u) {
                if (!br.read_ue(&u) || u > 14u) {
                    return HevcSliceRewriteState::kError;
                }
                l1 = u;
            }
        }
        uint32_t num_pic_total_curr = 0;
        for (const VAPictureHEVC& ref : pp.ReferenceFrames) {
            if ((ref.flags & VA_PICTURE_HEVC_INVALID) != 0 ||
                ref.picture_id == VA_INVALID_SURFACE) {
                continue;
            }
            if ((ref.flags &
                 (VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE |
                  VA_PICTURE_HEVC_RPS_ST_CURR_AFTER |
                  VA_PICTURE_HEVC_RPS_LT_CURR)) != 0u) {
                ++num_pic_total_curr;
            }
        }
        if (num_pic_total_curr == 0u) {
            num_pic_total_curr = 1u;
        }
        if (pp.slice_parsing_fields.bits.lists_modification_present_flag &&
            num_pic_total_curr > 1u) {
            const int idx_bits = hevc_ceil_log2_u32(num_pic_total_curr);
            if (!br.read_bit(&bit)) {
                return HevcSliceRewriteState::kError;
            }
            if (bit != 0u) {
                const uint64_t skip =
                    static_cast<uint64_t>(l0 + 1u) *
                    static_cast<uint64_t>(idx_bits);
                if (!br.skip_bits(static_cast<size_t>(skip))) {
                    return HevcSliceRewriteState::kError;
                }
            }
            if (slice_type == 0u) {
                if (!br.read_bit(&bit)) {
                    return HevcSliceRewriteState::kError;
                }
                if (bit != 0u) {
                    const uint64_t skip =
                        static_cast<uint64_t>(l1 + 1u) *
                        static_cast<uint64_t>(idx_bits);
                    if (!br.skip_bits(static_cast<size_t>(skip))) {
                        return HevcSliceRewriteState::kError;
                    }
                }
            }
        }
        if (slice_type == 0u) {
            if (!br.read_bit(&bit)) {
                return HevcSliceRewriteState::kError;
            }
        }
        if (pp.slice_parsing_fields.bits.cabac_init_present_flag) {
            if (!br.read_bit(&bit)) {
                return HevcSliceRewriteState::kError;
            }
        }
        if (slice_tmvp) {
            uint32_t collocated_from_l0 = 1u;
            if (slice_type == 0u) {
                if (!br.read_bit(&bit)) {
                    return HevcSliceRewriteState::kError;
                }
                collocated_from_l0 = bit;
            }
            if ((collocated_from_l0 != 0u && l0 > 0u) ||
                (collocated_from_l0 == 0u && l1 > 0u)) {
                if (!br.read_ue(&u) || u > 15u) {
                    return HevcSliceRewriteState::kError;
                }
            }
        }
        const bool weighted_p =
            (pp.pic_fields.bits.weighted_pred_flag & 1u) != 0 && slice_type == 1u;
        const bool weighted_b =
            (pp.pic_fields.bits.weighted_bipred_flag & 1u) != 0 && slice_type == 0u;
        if (weighted_p || weighted_b) {
            if (!br.read_ue(&u) || u > 7u) {
                return HevcSliceRewriteState::kError;
            }
            if (chroma_array_type != 0u && !br.read_se(&sv)) {
                return HevcSliceRewriteState::kError;
            }
            std::vector<uint8_t> lw(l0 + 1u, 0);
            std::vector<uint8_t> cw(l0 + 1u, 0);
            for (uint32_t i = 0; i <= l0; ++i) {
                if (!br.read_bit(&bit)) {
                    return HevcSliceRewriteState::kError;
                }
                lw[i] = static_cast<uint8_t>(bit);
            }
            if (chroma_array_type != 0u) {
                for (uint32_t i = 0; i <= l0; ++i) {
                    if (!br.read_bit(&bit)) {
                        return HevcSliceRewriteState::kError;
                    }
                    cw[i] = static_cast<uint8_t>(bit);
                }
            }
            for (uint32_t i = 0; i <= l0; ++i) {
                if (lw[i] != 0u && (!br.read_se(&sv) || !br.read_se(&sv))) {
                    return HevcSliceRewriteState::kError;
                }
                if (cw[i] != 0u) {
                    for (int j = 0; j < 2; ++j) {
                        if (!br.read_se(&sv) || !br.read_se(&sv)) {
                            return HevcSliceRewriteState::kError;
                        }
                    }
                }
            }
            if (slice_type == 0u) {
                lw.assign(l1 + 1u, 0);
                cw.assign(l1 + 1u, 0);
                for (uint32_t i = 0; i <= l1; ++i) {
                    if (!br.read_bit(&bit)) {
                        return HevcSliceRewriteState::kError;
                    }
                    lw[i] = static_cast<uint8_t>(bit);
                }
                if (chroma_array_type != 0u) {
                    for (uint32_t i = 0; i <= l1; ++i) {
                        if (!br.read_bit(&bit)) {
                            return HevcSliceRewriteState::kError;
                        }
                        cw[i] = static_cast<uint8_t>(bit);
                    }
                }
                for (uint32_t i = 0; i <= l1; ++i) {
                    if (lw[i] != 0u &&
                        (!br.read_se(&sv) || !br.read_se(&sv))) {
                        return HevcSliceRewriteState::kError;
                    }
                    if (cw[i] != 0u) {
                        for (int j = 0; j < 2; ++j) {
                            if (!br.read_se(&sv) || !br.read_se(&sv)) {
                                return HevcSliceRewriteState::kError;
                            }
                        }
                    }
                }
            }
        }
        if (!br.read_ue(&u) || u > 5u) {
            return HevcSliceRewriteState::kError;
        }
    }
    if (!br.read_se(&sv)) {
        return HevcSliceRewriteState::kError;
    }
    if (pp.slice_parsing_fields.bits.pps_slice_chroma_qp_offsets_present_flag) {
        if (!br.read_se(&sv) || !br.read_se(&sv)) {
            return HevcSliceRewriteState::kError;
        }
    }
    bool deblock_disabled =
        (pp.slice_parsing_fields.bits.pps_disable_deblocking_filter_flag & 1u) != 0;
    if (pp.slice_parsing_fields.bits.deblocking_filter_override_enabled_flag) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
        deblock_disabled = bit != 0u;
        if (!deblock_disabled) {
            if (!br.read_se(&sv) || !br.read_se(&sv)) {
                return HevcSliceRewriteState::kError;
            }
        }
    }
    if (pp.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag &&
        (sao_luma || sao_chroma || !deblock_disabled)) {
        if (!br.read_bit(&bit)) {
            return HevcSliceRewriteState::kError;
        }
    }
    if (pp.pic_fields.bits.tiles_enabled_flag ||
        pp.pic_fields.bits.entropy_coding_sync_enabled_flag) {
        if (!br.read_ue(&u) || u > 1024u) {
            return HevcSliceRewriteState::kError;
        }
        const uint32_t nep = u;
        if (nep > 0u) {
            if (!br.read_ue(&u) || u > 31u) {
                return HevcSliceRewriteState::kError;
            }
            const uint64_t skip =
                static_cast<uint64_t>(nep) * static_cast<uint64_t>(u + 1u);
            if (!br.skip_bits(static_cast<size_t>(skip))) {
                return HevcSliceRewriteState::kError;
            }
        }
    }
    if (pp.slice_parsing_fields.bits.slice_segment_header_extension_present_flag) {
        if (!br.read_ue(&u) || u > 1024u) {
            return HevcSliceRewriteState::kError;
        }
        if (!br.skip_bits(static_cast<size_t>(u) * 8u)) {
            return HevcSliceRewriteState::kError;
        }
    }
    out->content_end_bits = br.bit_offset();
    if (!br.read_bit(&bit) || bit != 1u) {
        return HevcSliceRewriteState::kError;
    }
    while ((br.bit_offset() % 8u) != 0u) {
        if (!br.read_bit(&bit) || bit != 0u) {
            return HevcSliceRewriteState::kError;
        }
    }
    out->align_end_bits = br.bit_offset();
    return HevcSliceRewriteState::kRewrite;
}

// Rewrite an HEVC slice NAL whose header references an SPS RPS entry
// (short_term_ref_pic_set_sps_flag == 1) into an inline-RPS slice
// (flag == 0 + short_term_ref_pic_set built from pp.ReferenceFrames), matching
// an SPS synthesized with num_short_term_ref_pic_sets = 0.  Preserves the
// original slice_segment_data() EBSP bytes verbatim (bit-exact CABAC).
// Returns the original bytes unchanged for IDR/dependent/already-inline slices
// or any parse failure.
inline std::vector<uint8_t> hevc_rewrite_slice_inline_rps(
    const VAPictureParameterBufferHEVC& pp, const uint8_t* slice_nal,
    size_t slice_len, uint32_t slice_data_byte_offset = 0,
    uint32_t slice_data_num_emu_prevn_bytes = 0) {
    if (slice_nal == nullptr || slice_len == 0) {
        return {};
    }
    const std::vector<uint8_t> original(slice_nal, slice_nal + slice_len);
    if (pp.num_short_term_ref_pic_sets == 0) {
        return original;
    }
    const uint8_t* nal = slice_nal;
    size_t nal_len = slice_len;
    size_t sc_len = 0;
    if (nal_len >= 4 && nal[0] == 0 && nal[1] == 0 && nal[2] == 0 &&
        nal[3] == 1) {
        nal += 4;
        nal_len -= 4;
        sc_len = 4;
    } else if (nal_len >= 3 && nal[0] == 0 && nal[1] == 0 && nal[2] == 1) {
        nal += 3;
        nal_len -= 3;
        sc_len = 3;
    }
    if (nal_len < 4) {
        return original;
    }
    const uint8_t nal_type = (nal[0] >> 1) & 0x3fu;
    if (nal_type == 19u || nal_type == 20u || nal_type > 23u) {
        return original;
    }
    const uint8_t* payload = nal + 2;
    const size_t payload_len = nal_len - 2;

    std::vector<uint8_t> header_rbsp;
    size_t ebsp_used = 0;
    HevcSliceHeaderRewriteInfo info;
    bool rewrite = false;

    auto evaluate_candidate = [&](const std::vector<uint8_t>& candidate,
                                  bool require_exact,
                                  std::vector<uint8_t>* exact_out,
                                  size_t* used_out,
                                  HevcSliceHeaderRewriteInfo* info_out) -> int {
        HevcSliceHeaderRewriteInfo cand_info;
        const HevcSliceRewriteState st = hevc_parse_slice_header_for_rewrite(
            pp, nal_type, candidate.data(), candidate.size() * 8u, &cand_info);
        if (st == HevcSliceRewriteState::kNoRewrite) {
            return 0;
        }
        if (st != HevcSliceRewriteState::kRewrite) {
            return -1;
        }
        if (cand_info.align_end_bits == 0 ||
            (cand_info.align_end_bits % 8u) != 0u) {
            return -1;
        }
        const size_t header_bytes = cand_info.align_end_bits / 8u;
        if (header_bytes > candidate.size()) {
            return -1;
        }
        if (require_exact && header_bytes != candidate.size()) {
            return -1;
        }
        if (cand_info.pos_flag > cand_info.pos_after_idx ||
            cand_info.pos_after_idx > cand_info.content_end_bits ||
            cand_info.content_end_bits > header_bytes * 8u) {
            return -1;
        }
        std::vector<uint8_t> exact;
        size_t used = 0;
        if (!hevc_unescape_prefix_to_rbsp(payload, payload_len, header_bytes,
                                          &exact, &used)) {
            return -1;
        }
        if (exact.size() != header_bytes ||
            std::memcmp(exact.data(), candidate.data(), header_bytes) != 0) {
            return -1;
        }
        *exact_out = std::move(exact);
        *used_out = used;
        *info_out = cand_info;
        return 1;
    };

    // Fast path: use VASliceParameterBufferHEVC.slice_data_byte_offset (RBSP
    // bytes including the 2-byte NAL header) to unescape only the slice header
    // and validate it against the full header parser without touching CABAC data.
    if (slice_data_byte_offset > 2u) {
        const size_t target_rbsp =
            static_cast<size_t>(slice_data_byte_offset) - 2u;
        if (target_rbsp <= 65536u) {
            std::vector<uint8_t> candidate;
            size_t scan_used = 0;
            if (hevc_unescape_prefix_to_rbsp(payload, payload_len, target_rbsp,
                                             &candidate, &scan_used)) {
                const bool emu_ok =
                    slice_data_num_emu_prevn_bytes == 0u ||
                    scan_used ==
                        target_rbsp +
                            static_cast<size_t>(slice_data_num_emu_prevn_bytes);
                if (emu_ok) {
                    std::vector<uint8_t> exact;
                    size_t used = 0;
                    HevcSliceHeaderRewriteInfo cand_info;
                    const int r = evaluate_candidate(candidate, true, &exact,
                                                     &used, &cand_info);
                    if (r == 0) {
                        return original;
                    }
                    if (r == 1) {
                        header_rbsp = std::move(exact);
                        ebsp_used = used;
                        info = cand_info;
                        rewrite = true;
                    }
                }
            }
        }
    }

    // Fallback: grow an unescaped EBSP prefix until the complete slice header
    // parses through byte_alignment().
    if (!rewrite) {
        size_t cut = std::min<size_t>(payload_len, 64u);
        if (cut == 0) {
            return original;
        }
        for (;;) {
            const std::vector<uint8_t> candidate =
                unescape_rbsp(payload, cut);
            std::vector<uint8_t> exact;
            size_t used = 0;
            HevcSliceHeaderRewriteInfo cand_info;
            const int r =
                evaluate_candidate(candidate, false, &exact, &used, &cand_info);
            if (r == 0) {
                return original;
            }
            if (r == 1) {
                header_rbsp = std::move(exact);
                ebsp_used = used;
                info = cand_info;
                rewrite = true;
                break;
            }
            if (cut >= payload_len) {
                return original;
            }
            cut = std::min(payload_len, cut * 2u);
        }
    }
    if (!rewrite || header_rbsp.empty() ||
        info.pos_flag > info.pos_after_idx ||
        info.pos_after_idx > info.content_end_bits ||
        info.content_end_bits > header_rbsp.size() * 8u ||
        ebsp_used > payload_len) {
        return original;
    }

    BitWriter w;
    hevc_write_bit_range(w, header_rbsp.data(), 0, info.pos_flag);
    w.write_bit(0);  // short_term_ref_pic_set_sps_flag = 0 (inline RPS next)
    hevc_write_short_term_rps(w, false, hevc_collect_rps(pp));
    hevc_write_bit_range(w, header_rbsp.data(), info.pos_after_idx,
                         info.content_end_bits);
    // Fresh byte_alignment() before the untouched CABAC slice_segment_data().
    w.write_bit(1);
    while ((w.bit_size() % 8u) != 0u) {
        w.write_bit(0);
    }
    const std::vector<uint8_t> new_header_rbsp = w.finish();
    const std::vector<uint8_t> new_header_ebsp = escape_rbsp(new_header_rbsp);

    std::vector<uint8_t> out;
    out.reserve(sc_len + 2 + new_header_ebsp.size() + (payload_len - ebsp_used));
    if (sc_len == 4) {
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        out.push_back(1);
    } else if (sc_len == 3) {
        out.push_back(0);
        out.push_back(0);
        out.push_back(1);
    }
    out.push_back(nal[0]);
    out.push_back(nal[1]);
    out.insert(out.end(), new_header_ebsp.begin(), new_header_ebsp.end());
    const size_t cabac_start = 2u + ebsp_used;
    if (cabac_start <= nal_len) {
        out.insert(out.end(), nal + static_cast<long>(cabac_start),
                   nal + nal_len);
    }
    return out;
}

inline std::vector<uint8_t> hevc_build_access_unit(
    const HevcParamSets& ps, bool include_param_sets,
    const std::vector<std::vector<uint8_t>>& slices) {
    std::vector<uint8_t> out;
    if (include_param_sets) {
        out.insert(out.end(), ps.annexb.begin(), ps.annexb.end());
    }
    for (const auto& slice : slices) {
        append_slice_annexb(out, slice.data(), slice.size());
    }
    return out;
}

}  // namespace u2604

#endif  // U2604_HEVC_BITSTREAM_H
