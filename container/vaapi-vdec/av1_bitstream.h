// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// av1_bitstream.h - Clean-room AV1 OBU inspection and Sequence Header OBU
// synthesis for the T74 Phase 2 VA-API driver.
//
// If a first/key-frame OBU buffer does not already contain a Sequence Header
// OBU (obu_type == 1), a minimal spec-compliant Sequence Header OBU is
// synthesized from VADecPictureParameterBufferAV1 and prepended.

#ifndef U2604_AV1_BITSTREAM_H
#define U2604_AV1_BITSTREAM_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "h264_bitstream.h"

namespace u2604 {

// ---------------------------------------------------------------------------
// OBU framing helpers
// ---------------------------------------------------------------------------

inline std::vector<uint8_t> av1_leb128_encode(uint64_t value) {
    std::vector<uint8_t> out;
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7fu);
        value >>= 7;
        if (value != 0) {
            byte |= 0x80u;
        }
        out.push_back(byte);
    } while (value != 0);
    return out;
}

inline std::vector<uint8_t> av1_make_obu(uint8_t obu_type,
                                         const std::vector<uint8_t>& payload,
                                         bool has_size_field = true) {
    std::vector<uint8_t> out;
    uint8_t header = static_cast<uint8_t>((obu_type & 0x0fu) << 3);
    if (has_size_field) {
        header |= 0x02u;  // obu_has_size_field
    }
    out.push_back(header);
    if (has_size_field) {
        const std::vector<uint8_t> leb = av1_leb128_encode(payload.size());
        out.insert(out.end(), leb.begin(), leb.end());
    }
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

struct Av1ObuScan {
    bool valid = true;
    bool has_sequence_header = false;
    bool has_temporal_delimiter = false;
    size_t obu_count = 0;
};

inline Av1ObuScan av1_scan_obus(const uint8_t* data, size_t len) {
    Av1ObuScan res;
    if (data == nullptr) {
        res.valid = (len == 0);
        return res;
    }
    size_t pos = 0;
    while (pos < len) {
        const uint8_t hdr = data[pos++];
        if ((hdr & 0x80u) != 0) {  // obu_forbidden_bit
            res.valid = false;
            break;
        }
        const uint8_t type = (hdr >> 3) & 0x0fu;
        const bool ext = (hdr & 0x04u) != 0;
        const bool has_size = (hdr & 0x02u) != 0;
        if (ext) {
            if (pos >= len) {
                res.valid = false;
                break;
            }
            ++pos;  // obu_extension_header
        }
        size_t payload_size = 0;
        if (has_size) {
            uint64_t size = 0;
            bool complete = false;
            int shift = 0;
            while (pos < len && shift <= 49) {
                const uint8_t b = data[pos++];
                size |= static_cast<uint64_t>(b & 0x7fu) << shift;
                if ((b & 0x80u) == 0) {
                    complete = true;
                    break;
                }
                shift += 7;
            }
            if (!complete || size > static_cast<uint64_t>(len - pos)) {
                res.valid = false;
                break;
            }
            payload_size = static_cast<size_t>(size);
        } else {
            payload_size = len - pos;
        }
        if (type == 1) {
            res.has_sequence_header = true;
        } else if (type == 2) {
            res.has_temporal_delimiter = true;
        }
        ++res.obu_count;
        pos += payload_size;
        if (!has_size) {
            break;  // an OBU without size field consumes the rest
        }
    }
    return res;
}

inline Av1ObuScan av1_scan_obus(const std::vector<uint8_t>& obus) {
    return av1_scan_obus(obus.data(), obus.size());
}

// ---------------------------------------------------------------------------
// Sequence Header OBU synthesis
// ---------------------------------------------------------------------------

inline int av1_bit_width(uint32_t value) {
    int bits = 1;
    while (bits < 32 && (value >> bits) != 0u) {
        ++bits;
    }
    return bits;
}

// AV1 Annex A.3 level table check (MaxPicSize, MaxHSize, MaxVSize).
inline uint32_t av1_seq_level_for_dims(uint32_t width, uint32_t height) {
    const uint64_t area = static_cast<uint64_t>(width) * height;
    if (area <= 147456ull && width <= 2048u && height <= 1152u) {
        return 0u;   // level 2.0
    }
    if (area <= 278784ull && width <= 2816u && height <= 1584u) {
        return 1u;   // level 2.1
    }
    if (area <= 665856ull && width <= 4352u && height <= 2448u) {
        return 4u;   // level 3.0
    }
    if (area <= 1065024ull && width <= 5504u && height <= 3096u) {
        return 5u;   // level 3.1 (fits 1280x720 = 921600)
    }
    if (area <= 2359296ull && width <= 6144u && height <= 3456u) {
        return 8u;   // level 4.0 (fits 1920x1080 = 2073600)
    }
    if (area <= 8912896ull && width <= 8192u && height <= 4352u) {
        return 13u;  // level 5.1 (fits 3840x2160 / 4096x2160 @ 60fps)
    }
    if (area <= 35651584ull && width <= 16384u && height <= 8704u) {
        return 17u;  // level 6.1 (fits 7680x4320 @ 60fps)
    }
    return 31u;      // max parameters (unspecified level)
}

inline void av1_write_color_config(BitWriter& w,
                                   const VADecPictureParameterBufferAV1& pp) {
    const uint32_t profile = pp.profile & 0x7u;
    const uint32_t bit_depth_idx = pp.bit_depth_idx;
    const bool high_bitdepth = bit_depth_idx >= 1u;
    const bool twelve_bit = (profile == 2u) && (bit_depth_idx >= 2u);

    w.write_bit(high_bitdepth ? 1u : 0u);
    if (profile == 2u && high_bitdepth) {
        w.write_bit(twelve_bit ? 1u : 0u);
    }

    bool mono_chrome = false;
    if (profile == 1u) {
        mono_chrome = false;  // inferred 0
    } else {
        mono_chrome = (pp.seq_info_fields.fields.mono_chrome & 1u) != 0;
        w.write_bit(mono_chrome ? 1u : 0u);
    }

    // Emit color_description_present_flag = 1 only when matrix_coefficients
    // is explicitly specified (not MC_UNSPECIFIED = 2), matching real encoders.
    const bool has_color_desc = (pp.matrix_coefficients != 2u);
    w.write_bit(has_color_desc ? 1u : 0u);
    if (has_color_desc) {
        w.write_bits(2, 8);  // color_primaries = CP_UNSPECIFIED
        w.write_bits(2, 8);  // transfer_characteristics = TC_UNSPECIFIED
        w.write_bits(pp.matrix_coefficients & 0xffu, 8);
    }

    if (mono_chrome) {
        w.write_bit(pp.seq_info_fields.fields.color_range ? 1u : 0u);
        // subsampling_x/y inferred 1/1, chroma_sample_position unknown,
        // separate_uv_delta_q inferred 0; color_config() returns here.
        return;
    }

    w.write_bit(pp.seq_info_fields.fields.color_range ? 1u : 0u);

    bool subsampling_x = true;
    bool subsampling_y = true;
    if (profile == 0u) {
        subsampling_x = true;
        subsampling_y = true;
    } else if (profile == 1u) {
        subsampling_x = false;
        subsampling_y = false;
    } else {
        if (bit_depth_idx >= 2u) {
            subsampling_x =
                (pp.seq_info_fields.fields.subsampling_x & 1u) != 0;
            w.write_bit(subsampling_x ? 1u : 0u);
            if (subsampling_x) {
                subsampling_y =
                    (pp.seq_info_fields.fields.subsampling_y & 1u) != 0;
                w.write_bit(subsampling_y ? 1u : 0u);
            } else {
                subsampling_y = false;
            }
        } else {
            subsampling_x = true;
            subsampling_y = false;
        }
    }

    if (subsampling_x && subsampling_y) {
        w.write_bits(0, 2);  // chroma_sample_position = CSP_UNKNOWN
    }
    w.write_bit(0);  // separate_uv_delta_q = 0
}

inline std::vector<uint8_t> av1_make_sequence_header_obu(
    const VADecPictureParameterBufferAV1& pp) {
    BitWriter w;
    const uint32_t profile = pp.profile & 0x7u;
    const bool still_picture =
        (pp.seq_info_fields.fields.still_picture & 1u) != 0;

    w.write_bits(profile, 3);              // seq_profile
    w.write_bit(still_picture ? 1u : 0u);  // still_picture
    w.write_bit(0);  // reduced_still_picture_header = 0 (full header)

    // Full (non-reduced) sequence header syntax.
    w.write_bit(0);  // timing_info_present_flag
    w.write_bit(0);  // initial_display_delay_present_flag
    w.write_bits(0, 5);  // operating_points_cnt_minus_1 = 0
    w.write_bits(0, 12);  // operating_point_idc[0]

    const uint32_t max_w = pp.frame_width_minus1;
    const uint32_t max_h = pp.frame_height_minus1;
    const uint32_t level =
        av1_seq_level_for_dims(max_w + 1u, max_h + 1u);
    w.write_bits(level, 5);  // seq_level_idx[0]
    if (level > 7u) {
        w.write_bit(0);  // seq_tier[0] = 0 (Main tier)
    }

    const int wb = av1_bit_width(max_w);
    const int hb = av1_bit_width(max_h);
    w.write_bits(static_cast<uint32_t>(wb - 1), 4);  // frame_width_bits_minus_1
    w.write_bits(static_cast<uint32_t>(hb - 1), 4);  // frame_height_bits_minus_1
    w.write_bits(max_w, wb);  // max_frame_width_minus_1
    w.write_bits(max_h, hb);  // max_frame_height_minus_1

    w.write_bit(0);  // frame_id_numbers_present_flag

    w.write_bit(pp.seq_info_fields.fields.use_128x128_superblock ? 1u : 0u);
    w.write_bit(pp.seq_info_fields.fields.enable_filter_intra ? 1u : 0u);
    w.write_bit(pp.seq_info_fields.fields.enable_intra_edge_filter ? 1u : 0u);
    w.write_bit(pp.seq_info_fields.fields.enable_interintra_compound ? 1u : 0u);
    w.write_bit(pp.seq_info_fields.fields.enable_masked_compound ? 1u : 0u);
    // seq enable_warped_motion is gated by per-frame allow_warped_motion.
    w.write_bit(pp.pic_info_fields.bits.allow_warped_motion ? 1u : 0u);
    w.write_bit(pp.seq_info_fields.fields.enable_dual_filter ? 1u : 0u);

    const bool enable_order_hint =
        (pp.seq_info_fields.fields.enable_order_hint & 1u) != 0;
    w.write_bit(enable_order_hint ? 1u : 0u);
    if (enable_order_hint) {
        w.write_bit(pp.seq_info_fields.fields.enable_jnt_comp ? 1u : 0u);
        // enable_ref_frame_mvs follows use_ref_frame_mvs.
        w.write_bit(pp.pic_info_fields.bits.use_ref_frame_mvs ? 1u : 0u);
    }

    // seq_choose_screen_content_tools=1 => seq_force_screen_content_tools=2
    // seq_choose_integer_mv=1 => seq_force_integer_mv=SELECT_INTEGER_MV(2)
    w.write_bit(1);
    w.write_bit(1);
    if (enable_order_hint) {
        w.write_bits(pp.order_hint_bits_minus_1 & 0x7u, 3);
    }

    w.write_bit(pp.pic_info_fields.bits.use_superres ? 1u : 0u);
    w.write_bit(pp.seq_info_fields.fields.enable_cdef ? 1u : 0u);
    const bool enable_restoration =
        (pp.loop_restoration_fields.bits.yframe_restoration_type != 0u) ||
        (pp.loop_restoration_fields.bits.cbframe_restoration_type != 0u) ||
        (pp.loop_restoration_fields.bits.crframe_restoration_type != 0u) ||
        (pp.loop_restoration_fields.bits.lr_unit_shift != 0u) ||
        (pp.loop_restoration_fields.bits.lr_uv_shift != 0u);
    w.write_bit(enable_restoration ? 1u : 0u);

    av1_write_color_config(w, pp);

    w.write_bit(
        pp.seq_info_fields.fields.film_grain_params_present ? 1u : 0u);
    w.rbsp_trailing_bits();  // trailing_bits
    const std::vector<uint8_t> payload = w.finish();
    return av1_make_obu(1, payload, true);
}

// Return `obus`, prepending a synthesized Sequence Header OBU when this is the
// first or a key frame and no Sequence Header OBU (obu_type == 1) is present.
inline std::vector<uint8_t> av1_prepare_packet(
    const VADecPictureParameterBufferAV1& pp,
    const std::vector<uint8_t>& obus, bool first_or_key_frame) {
    const Av1ObuScan scan = av1_scan_obus(obus.data(), obus.size());
    if (!first_or_key_frame || scan.has_sequence_header) {
        return obus;
    }
    const std::vector<uint8_t> seq = av1_make_sequence_header_obu(pp);
    std::vector<uint8_t> out;
    out.reserve(seq.size() + obus.size());
    out.insert(out.end(), seq.begin(), seq.end());
    out.insert(out.end(), obus.begin(), obus.end());
    return out;
}

inline bool av1_is_key_frame(const VADecPictureParameterBufferAV1& pp) {
    return (pp.pic_info_fields.bits.frame_type & 0x3u) == 0u;
}

}  // namespace u2604

#endif  // U2604_AV1_BITSTREAM_H
