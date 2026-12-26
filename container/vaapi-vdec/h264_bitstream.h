// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// h264_bitstream.h - Clean-room H.264/AVC Annex-B bitstream synthesis for the
// T74 Phase 2 VA-API driver.
//
// Synthesizes spec-compliant Annex-B SPS (NAL type 7) and PPS (NAL type 8)
// from VAPictureParameterBufferH264 (+ optional VAIQMatrixBufferH264), and
// wraps VASliceDataBufferType slice bytes in Annex-B start codes without
// duplicating an existing start code.

#ifndef U2604_H264_BITSTREAM_H
#define U2604_H264_BITSTREAM_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <va/va.h>

namespace u2604 {

// ---------------------------------------------------------------------------
// Bitwriter / Bitreader
// ---------------------------------------------------------------------------

class BitWriter {
public:
    void write_bit(uint32_t bit) {
        cur_ = static_cast<uint8_t>((cur_ << 1) | (bit & 1u));
        ++nbits_;
        if (nbits_ == 8) {
            bytes_.push_back(cur_);
            cur_ = 0;
            nbits_ = 0;
        }
    }

    void write_bits(uint32_t value, int count) {
        if (count <= 0) {
            return;
        }
        for (int i = count - 1; i >= 0; --i) {
            write_bit((value >> i) & 1u);
        }
    }

    // Exp-Golomb unsigned coding, ue(v).
    void write_ue(uint32_t value) {
        const uint64_t code = static_cast<uint64_t>(value) + 1u;
        int leading_zeros = 0;
        uint64_t tmp = code;
        while (tmp > 1u) {
            tmp >>= 1;
            ++leading_zeros;
        }
        for (int i = 0; i < leading_zeros; ++i) {
            write_bit(0);
        }
        for (int i = leading_zeros; i >= 0; --i) {
            write_bit(static_cast<uint32_t>((code >> i) & 1u));
        }
    }

    // Exp-Golomb signed coding, se(v).
    void write_se(int32_t value) {
        uint32_t mapped;
        if (value <= 0) {
            mapped = static_cast<uint32_t>(-2 * static_cast<int64_t>(value));
        } else {
            mapped = static_cast<uint32_t>(2 * static_cast<int64_t>(value) - 1);
        }
        write_ue(mapped);
    }

    // rbsp_trailing_bits(): stop bit 1 followed by zero alignment bits.
    void rbsp_trailing_bits() {
        write_bit(1);
        while (nbits_ != 0) {
            write_bit(0);
        }
    }

    void write_bytes(const uint8_t* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            write_bits(data[i], 8);
        }
    }

    size_t bit_size() const { return bytes_.size() * 8u + static_cast<size_t>(nbits_); }
    size_t byte_size() const { return bytes_.size() + (nbits_ != 0 ? 1u : 0u); }
    bool aligned() const { return nbits_ == 0; }

    const std::vector<uint8_t>& bytes() const { return bytes_; }

    std::vector<uint8_t> finish() {
        if (nbits_ != 0) {
            cur_ = static_cast<uint8_t>(cur_ << (8 - nbits_));
            bytes_.push_back(cur_);
            cur_ = 0;
            nbits_ = 0;
        }
        return bytes_;
    }

private:
    std::vector<uint8_t> bytes_;
    uint8_t cur_ = 0;
    int nbits_ = 0;
};

class BitReader {
public:
    BitReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool read_bit(uint32_t* out) {
        if (pos_ >= size_ * 8u) {
            return false;
        }
        const uint8_t byte = data_[pos_ >> 3];
        const uint32_t bit = (byte >> (7u - (pos_ & 7u))) & 1u;
        ++pos_;
        *out = bit;
        return true;
    }

    bool read_bits(int count, uint32_t* out) {
        if (count < 0 || count > 32) {
            return false;
        }
        uint32_t value = 0;
        for (int i = 0; i < count; ++i) {
            uint32_t bit = 0;
            if (!read_bit(&bit)) {
                return false;
            }
            value = (value << 1) | bit;
        }
        *out = value;
        return true;
    }

    bool read_ue(uint32_t* out) {
        int zeros = 0;
        uint32_t bit = 0;
        while (true) {
            if (!read_bit(&bit)) {
                return false;
            }
            if (bit != 0) {
                break;
            }
            ++zeros;
            if (zeros > 31) {
                return false;
            }
        }
        uint32_t suffix = 0;
        if (zeros > 0 && !read_bits(zeros, &suffix)) {
            return false;
        }
        const uint64_t value = ((1ull << zeros) - 1ull) + suffix;
        if (value > 0xffffffffull) {
            return false;
        }
        *out = static_cast<uint32_t>(value);
        return true;
    }

    bool read_se(int32_t* out) {
        uint32_t mapped = 0;
        if (!read_ue(&mapped)) {
            return false;
        }
        if ((mapped & 1u) != 0) {
            *out = static_cast<int32_t>((mapped + 1u) / 2u);
        } else {
            *out = -static_cast<int32_t>(mapped / 2u);
        }
        return true;
    }

    size_t bits_left() const {
        const size_t total = size_ * 8u;
        return pos_ <= total ? total - pos_ : 0;
    }

    size_t bit_offset() const { return pos_; }

    bool skip_bits(size_t count) {
        if (count > bits_left()) {
            return false;
        }
        pos_ += count;
        return true;
    }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;
};

// ---------------------------------------------------------------------------
// RBSP / Annex-B helpers
// ---------------------------------------------------------------------------

// Insert emulation_prevention_three_byte (0x03) before any byte <= 0x03 that
// follows two consecutive zero bytes.
inline std::vector<uint8_t> escape_rbsp(const uint8_t* rbsp, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(len + len / 64u + 4u);
    size_t zeros = 0;
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = rbsp[i];
        if (zeros >= 2u && b <= 0x03u) {
            out.push_back(0x03u);
            zeros = 0;
        }
        out.push_back(b);
        if (b == 0x00u) {
            ++zeros;
        } else {
            zeros = 0;
        }
    }
    return out;
}

inline std::vector<uint8_t> escape_rbsp(const std::vector<uint8_t>& rbsp) {
    return escape_rbsp(rbsp.data(), rbsp.size());
}

// Remove emulation_prevention_three_byte (0x03) following two zero bytes.
inline std::vector<uint8_t> unescape_rbsp(const uint8_t* ebsp, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(len);
    size_t zeros = 0;
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = ebsp[i];
        if (zeros >= 2u && b == 0x03u) {
            zeros = 0;
            continue;
        }
        out.push_back(b);
        if (b == 0x00u) {
            ++zeros;
        } else {
            zeros = 0;
        }
    }
    return out;
}

inline bool has_annexb_start_code(const uint8_t* data, size_t len) {
    if (data == nullptr || len < 3) {
        return false;
    }
    if (data[0] == 0x00u && data[1] == 0x00u && data[2] == 0x01u) {
        return true;
    }
    if (len >= 4 && data[0] == 0x00u && data[1] == 0x00u && data[2] == 0x00u &&
        data[3] == 0x01u) {
        return true;
    }
    return false;
}

// Advance past a leading Annex-B start code if present.
inline void skip_annexb_start_code(const uint8_t** data, size_t* len) {
    if (data == nullptr || *data == nullptr || len == nullptr) {
        return;
    }
    if (*len >= 4 && (*data)[0] == 0x00u && (*data)[1] == 0x00u &&
        (*data)[2] == 0x00u && (*data)[3] == 0x01u) {
        *data += 4;
        *len -= 4;
    } else if (*len >= 3 && (*data)[0] == 0x00u && (*data)[1] == 0x00u &&
               (*data)[2] == 0x01u) {
        *data += 3;
        *len -= 3;
    }
}

inline void append_annexb_start_code(std::vector<uint8_t>& out) {
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(0x01u);
}

// Append a NAL unit (which must not include a start code) with a 4-byte
// Annex-B start code.
inline void append_annexb_nal(std::vector<uint8_t>& out, const uint8_t* nal,
                              size_t len) {
    if (nal == nullptr || len == 0) {
        return;
    }
    append_annexb_start_code(out);
    out.insert(out.end(), nal, nal + len);
}

// Append raw slice bytes, adding a 4-byte start code unless the bytes already
// begin with 00 00 01 or 00 00 00 01.
inline void append_slice_annexb(std::vector<uint8_t>& out, const uint8_t* data,
                                size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    if (!has_annexb_start_code(data, len)) {
        append_annexb_start_code(out);
    }
    out.insert(out.end(), data, data + len);
}

// ---------------------------------------------------------------------------
// H.264 parameter set synthesis
// ---------------------------------------------------------------------------

struct H264ParamSets {
    std::vector<uint8_t> sps_nal;  // NAL header + EBSP, no start code
    std::vector<uint8_t> pps_nal;  // NAL header + EBSP, no start code
    std::vector<uint8_t> annexb;   // 00 00 00 01 SPS 00 00 00 01 PPS
};

inline bool h264_is_high_profile(int profile_idc) {
    return profile_idc == 100 || profile_idc == 110 || profile_idc == 122 ||
           profile_idc == 244 || profile_idc == 44 || profile_idc == 83 ||
           profile_idc == 86 || profile_idc == 118 || profile_idc == 128 ||
           profile_idc == 138 || profile_idc == 139 || profile_idc == 134 ||
           profile_idc == 135;
}

inline int h264_profile_idc_for_va(VAProfile profile) {
    switch (profile) {
        case VAProfileH264ConstrainedBaseline:
            return 66;
        case VAProfileH264Main:
            return 77;
        case VAProfileH264High:
            return 100;
        default:
            return 100;
    }
}

inline uint8_t h264_constraint_flags_for_va(VAProfile profile) {
    switch (profile) {
        case VAProfileH264ConstrainedBaseline:
            // constraint_set0_flag (Baseline) + constraint_set1_flag (Main)
            return 0xC0u;
        case VAProfileH264Main:
            return 0x40u;
        case VAProfileH264High:
        default:
            return 0x00u;
    }
}

// Zig-zag scan order for 4x4 and 8x8 scaling lists (H.264 spec).
static const int kH264Zigzag4[16] = {
    0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
static const int kH264Zigzag8[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// VA buffers store scaling lists in raster scan order; H.264 transmits them
// in zig-zag scan order as delta values.
inline void h264_write_scaling_list(BitWriter& w, const uint8_t* raster,
                                    size_t raster_size, const int* scan,
                                    size_t count) {
    int last = 8;
    for (size_t j = 0; j < count; ++j) {
        int raw = last;
        if (raster != nullptr && static_cast<size_t>(scan[j]) < raster_size) {
            raw = raster[scan[j]];
        }
        if (raw <= 0) {
            raw = last;  // keep previous scale; encodes delta 0
        }
        if (raw > 255) {
            raw = 255;
        }
        const int delta = raw - last;
        w.write_se(delta);
        last = raw;
    }
}

inline std::vector<uint8_t> h264_make_sps_nal(
    VAProfile profile, const VAPictureParameterBufferH264& pp,
    const VAIQMatrixBufferH264* iq, uint32_t display_width = 0,
    uint32_t display_height = 0) {
    BitWriter w;

    const int profile_idc = h264_profile_idc_for_va(profile);
    const uint8_t constraints = h264_constraint_flags_for_va(profile);

    w.write_bits(static_cast<uint32_t>(profile_idc), 8);
    w.write_bits(constraints, 8);
    w.write_bits(51, 8);  // level_idc = 5.1
    w.write_ue(0);        // seq_parameter_set_id

    if (h264_is_high_profile(profile_idc)) {
        w.write_ue(1);  // chroma_format_idc = 1 (4:2:0)
        w.write_ue(pp.bit_depth_luma_minus8 & 0x7u);
        w.write_ue(pp.bit_depth_chroma_minus8 & 0x7u);
        w.write_bit(0);  // qpprime_y_zero_transform_bypass_flag
        if (iq != nullptr) {
            w.write_bit(1);  // seq_scaling_matrix_present_flag
            for (int i = 0; i < 6; ++i) {
                w.write_bit(1);  // seq_scaling_list_present_flag[i]
                h264_write_scaling_list(w, iq->ScalingList4x4[i], 16,
                                        kH264Zigzag4, 16);
            }
            for (int i = 0; i < 2; ++i) {
                w.write_bit(1);  // seq_scaling_list_present_flag[6 + i]
                h264_write_scaling_list(w, iq->ScalingList8x8[i], 64,
                                        kH264Zigzag8, 64);
            }
        } else {
            w.write_bit(0);  // seq_scaling_matrix_present_flag
        }
    }

    w.write_ue(pp.seq_fields.bits.log2_max_frame_num_minus4 & 0xfu);
    const uint32_t poc_type = pp.seq_fields.bits.pic_order_cnt_type & 0x3u;
    w.write_ue(poc_type);
    if (poc_type == 0) {
        w.write_ue(pp.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 & 0xfu);
    } else if (poc_type == 1) {
        w.write_bit(pp.seq_fields.bits.delta_pic_order_always_zero_flag & 1u);
        w.write_se(0);  // offset_for_non_ref_pic
        w.write_se(0);  // offset_for_top_to_bottom_field
        w.write_ue(0);  // num_ref_frames_in_pic_order_cnt_cycle
    }

    uint32_t max_num_ref_frames = pp.num_ref_frames;
    if (max_num_ref_frames > 16u) {
        max_num_ref_frames = 16u;
    }
    w.write_ue(max_num_ref_frames);
    w.write_bit(pp.seq_fields.bits.gaps_in_frame_num_value_allowed_flag & 1u);

    w.write_ue(pp.picture_width_in_mbs_minus1);
    const uint32_t frame_mbs_only =
        pp.seq_fields.bits.frame_mbs_only_flag != 0 ? 1u : 0u;
    uint32_t map_units_minus1 = pp.picture_height_in_mbs_minus1;
    if (frame_mbs_only == 0) {
        const uint32_t h_mbs = static_cast<uint32_t>(pp.picture_height_in_mbs_minus1) + 1u;
        map_units_minus1 = (h_mbs / 2u > 0u) ? (h_mbs / 2u - 1u) : 0u;
        if (map_units_minus1 > 0xffffu) {
            map_units_minus1 = 0xffffu;
        }
    }
    w.write_ue(map_units_minus1);

    w.write_bit(frame_mbs_only);
    if (frame_mbs_only == 0) {
        w.write_bit(pp.seq_fields.bits.mb_adaptive_frame_field_flag & 1u);
    }
    w.write_bit(pp.seq_fields.bits.direct_8x8_inference_flag & 1u);
    const uint32_t coded_width =
        (static_cast<uint32_t>(pp.picture_width_in_mbs_minus1) + 1u) * 16u;
    const uint32_t coded_height =
        (static_cast<uint32_t>(pp.picture_height_in_mbs_minus1) + 1u) * 16u;
    uint32_t crop_left = 0;
    uint32_t crop_right = 0;
    uint32_t crop_top = 0;
    uint32_t crop_bottom = 0;
    const uint32_t crop_unit_x = 2u;  // 4:2:0 SubWidthC
    const uint32_t crop_unit_y =
        frame_mbs_only ? 2u : 4u;  // SubHeightC * (2 - frame_mbs_only_flag)
    if (display_width > 0 && display_width <= coded_width &&
        ((coded_width - display_width) % crop_unit_x) == 0) {
        crop_right = (coded_width - display_width) / crop_unit_x;
    }
    if (display_height > 0 && display_height <= coded_height &&
        ((coded_height - display_height) % crop_unit_y) == 0) {
        crop_bottom = (coded_height - display_height) / crop_unit_y;
    }
    const bool frame_cropping =
        crop_left != 0 || crop_right != 0 || crop_top != 0 || crop_bottom != 0;
    w.write_bit(frame_cropping ? 1u : 0u);  // frame_cropping_flag
    if (frame_cropping) {
        w.write_ue(crop_left);
        w.write_ue(crop_right);
        w.write_ue(crop_top);
        w.write_ue(crop_bottom);
    }
    // Emit minimal VUI with bitstream_restriction_flag=1 and
    // max_num_reorder_frames=0 so stateful hardware decoders (e.g.
    // c2.xring.avc.decoder) emit frames immediately in decode order as
    // required by VA-API vaSyncSurface().
    w.write_bit(1);  // vui_parameters_present_flag
    w.write_bit(0);  // aspect_ratio_info_present_flag
    w.write_bit(0);  // overscan_info_present_flag
    w.write_bit(0);  // video_signal_type_present_flag
    w.write_bit(0);  // chroma_loc_info_present_flag
    w.write_bit(0);  // timing_info_present_flag
    w.write_bit(0);  // nal_hrd_parameters_present_flag
    w.write_bit(0);  // vcl_hrd_parameters_present_flag
    w.write_bit(0);  // pic_struct_present_flag
    w.write_bit(1);  // bitstream_restriction_flag
    w.write_bit(1);  // motion_vectors_over_pic_boundaries_flag
    w.write_ue(0);   // max_bytes_per_pic_denom
    w.write_ue(0);   // max_bits_per_mb_denom
    w.write_ue(16);  // log2_max_mv_length_horizontal
    w.write_ue(16);  // log2_max_mv_length_vertical
    w.write_ue(0);   // max_num_reorder_frames (0 for VA-API decode-order sync)
    w.write_ue(std::max<uint32_t>(1u, max_num_ref_frames));  // max_dec_frame_buffering
    w.rbsp_trailing_bits();

    std::vector<uint8_t> rbsp = w.finish();
    std::vector<uint8_t> nal;
    nal.reserve(1 + rbsp.size() + rbsp.size() / 64u + 4u);
    nal.push_back(0x67u);  // nal_ref_idc=3, nal_unit_type=7 (SPS)
    const std::vector<uint8_t> ebsp = escape_rbsp(rbsp);
    nal.insert(nal.end(), ebsp.begin(), ebsp.end());
    return nal;
}

inline std::vector<uint8_t> h264_make_pps_nal(
    VAProfile profile, const VAPictureParameterBufferH264& pp,
    uint32_t pps_id, uint8_t default_num_ref_l0_minus1,
    uint8_t default_num_ref_l1_minus1) {
    BitWriter w;

    const int profile_idc = h264_profile_idc_for_va(profile);
    const uint32_t l0 = default_num_ref_l0_minus1 > 31u ? 31u : default_num_ref_l0_minus1;
    const uint32_t l1 = default_num_ref_l1_minus1 > 31u ? 31u : default_num_ref_l1_minus1;

    w.write_ue(pps_id);
    w.write_ue(0);  // seq_parameter_set_id
    w.write_bit(pp.pic_fields.bits.entropy_coding_mode_flag & 1u);
    w.write_bit(pp.pic_fields.bits.pic_order_present_flag & 1u);
    w.write_ue(0);  // num_slice_groups_minus1 (FMO unsupported)
    w.write_ue(l0);
    w.write_ue(l1);
    w.write_bit(pp.pic_fields.bits.weighted_pred_flag & 1u);
    w.write_bits(pp.pic_fields.bits.weighted_bipred_idc & 0x3u, 2);
    w.write_se(pp.pic_init_qp_minus26);
    w.write_se(pp.pic_init_qs_minus26);
    w.write_se(pp.chroma_qp_index_offset);
    w.write_bit(pp.pic_fields.bits.deblocking_filter_control_present_flag & 1u);
    w.write_bit(pp.pic_fields.bits.constrained_intra_pred_flag & 1u);
    w.write_bit(pp.pic_fields.bits.redundant_pic_cnt_present_flag & 1u);

    if (h264_is_high_profile(profile_idc)) {
        w.write_bit(pp.pic_fields.bits.transform_8x8_mode_flag & 1u);
        w.write_bit(0);  // pic_scaling_matrix_present_flag (SPS carries lists)
        w.write_se(pp.second_chroma_qp_index_offset);
    }
    w.rbsp_trailing_bits();

    std::vector<uint8_t> rbsp = w.finish();
    std::vector<uint8_t> nal;
    nal.reserve(1 + rbsp.size() + rbsp.size() / 64u + 4u);
    nal.push_back(0x68u);  // nal_ref_idc=3, nal_unit_type=8 (PPS)
    const std::vector<uint8_t> ebsp = escape_rbsp(rbsp);
    nal.insert(nal.end(), ebsp.begin(), ebsp.end());
    return nal;
}

inline H264ParamSets synthesize_h264_ps(
    VAProfile profile, const VAPictureParameterBufferH264& pp,
    const VAIQMatrixBufferH264* iq, uint32_t pps_id = 0,
    uint8_t default_num_ref_l0_minus1 = 0,
    uint8_t default_num_ref_l1_minus1 = 0, uint32_t display_width = 0,
    uint32_t display_height = 0) {
    H264ParamSets ps;
    ps.sps_nal = h264_make_sps_nal(profile, pp, iq, display_width,
                                   display_height);
    ps.pps_nal = h264_make_pps_nal(profile, pp, pps_id, default_num_ref_l0_minus1,
                                   default_num_ref_l1_minus1);
    ps.annexb.reserve(8 + ps.sps_nal.size() + ps.pps_nal.size());
    append_annexb_nal(ps.annexb, ps.sps_nal.data(), ps.sps_nal.size());
    append_annexb_nal(ps.annexb, ps.pps_nal.data(), ps.pps_nal.size());
    return ps;
}

// ---------------------------------------------------------------------------
// H.264 slice prefix parsing / access unit wrapping
// ---------------------------------------------------------------------------

struct H264SlicePrefix {
    bool valid = false;
    uint32_t nal_unit_type = 0;
    uint32_t nal_ref_idc = 0;
    uint32_t first_mb_in_slice = 0;
    uint32_t slice_type = 0;
    uint32_t pps_id = 0;
};

inline H264SlicePrefix parse_h264_slice_prefix(const uint8_t* data, size_t len) {
    H264SlicePrefix info;
    if (data == nullptr || len == 0) {
        return info;
    }
    skip_annexb_start_code(&data, &len);
    if (len < 1) {
        return info;
    }
    const uint8_t header = data[0];
    info.nal_unit_type = header & 0x1fu;
    info.nal_ref_idc = (header >> 5) & 0x3u;
    info.valid = true;

    const std::vector<uint8_t> rbsp = unescape_rbsp(data + 1, len - 1);
    BitReader br(rbsp.data(), rbsp.size());
    uint32_t v = 0;
    if (br.read_ue(&v)) {
        info.first_mb_in_slice = v;
    }
    if (br.read_ue(&v)) {
        info.slice_type = v;
    }
    if (br.read_ue(&v)) {
        info.pps_id = v;
    }
    return info;
}

inline bool h264_slice_is_intra_type(uint32_t slice_type) {
    return (slice_type % 5u) == 2u;
}

inline std::vector<uint8_t> h264_build_access_unit(
    const H264ParamSets& ps, bool include_param_sets,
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

#endif  // U2604_H264_BITSTREAM_H
