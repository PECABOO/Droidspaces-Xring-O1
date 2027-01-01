// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// u2604-vencd: T86 zero-copy hardware video encode bridge daemon.
//
// Android build (__ANDROID__):
//   - Uses c2.xring.avc.encoder / c2.xring.hevc.encoder (falling back to
//     AMediaCodec_createEncoderByType) with NV12 input buffers copied from a
//     client-provided DMA-BUF/memfd (or inline NV12 fallback) into the
//     encoder's input format stride/slice-height.
//   - Caches BUFFER_FLAG_CODEC_CONFIG SPS/PPS(/VPS) and prepends it to every
//     IDR/keyframe that does not already carry its parameter sets, so every
//     IDR bitstream message is self-contained for ffmpeg/OBS.
//   - Runs one isolated worker process per client session (default
//     --isolate 1) so MediaCodec/ashmem resources are reclaimed completely
//     on disconnect and the listening parent stays single-threaded with a
//     constant fd count.
//
// Host build (U2604_VENC_MOCK_BACKEND=1):
//   - Identical protocol/socket/auth/worker state machine plus a deterministic
//     synthetic Annex-B H.264/HEVC NALU generator for PC testing.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "u2604_venc_proto.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#ifndef U2604_VENC_MOCK_BACKEND
#ifdef __ANDROID__
#define U2604_VENC_MOCK_BACKEND 0
#else
#define U2604_VENC_MOCK_BACKEND 1
#endif
#endif

#if U2604_VENC_MOCK_BACKEND && defined(__ANDROID__)
#error "U2604_VENC_MOCK_BACKEND is host-only"
#endif

#ifdef __ANDROID__
#include <dlfcn.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#endif

#ifndef VENC_DEFAULT_SOCKET
#ifdef __ANDROID__
#define VENC_DEFAULT_SOCKET "/data/adb/u2604-mali-host/mb-sock/venc.sock"
#else
#define VENC_DEFAULT_SOCKET "/opt/mb-sock/venc.sock"
#endif
#endif

namespace {

// ---------------------------------------------------------------------------
// Logging and small helpers
// ---------------------------------------------------------------------------

std::mutex g_log_mu;

void log_line(bool verbose, const char* fmt, ...)
    __attribute__((format(printf, 2, 3)));

void log_line(bool verbose, const char* fmt, ...) {
    if (!verbose) {
        return;
    }
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lock(g_log_mu);
    std::fprintf(stderr, "u2604-vencd: %s\n", buf);
}

uint32_t align_up_u32(uint32_t value, uint32_t align) {
    if (align == 0) {
        return value;
    }
    return (value + align - 1u) & ~(align - 1u);
}

// DMA-BUF sync ABI.  On memfd and ordinary files the ioctl simply returns
// ENOTTY and is ignored; on real DMA-BUF it orders CPU access.
struct VencDmaBufSync {
    uint64_t flags;
};

constexpr uint64_t kDmaBufSyncRead = 1ull << 0;
constexpr uint64_t kDmaBufSyncStart = 0ull << 2;
constexpr uint64_t kDmaBufSyncEnd = 1ull << 2;

void dma_buf_sync_fd(int fd, uint64_t flags) {
    if (fd < 0) {
        return;
    }
    struct VencDmaBufSync arg;
    arg.flags = flags;
    (void)ioctl(fd, _IOW('b', 0, struct VencDmaBufSync), &arg);
}

// ---------------------------------------------------------------------------
// Annex-B NALU helpers shared by mock and Android backends
// ---------------------------------------------------------------------------

struct NalRange {
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint32_t type = 0;
};

uint32_t nalu_type_for_codec(uint32_t codec, const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0) {
        return 0;
    }
    if (codec == VENC_CODEC_AVC) {
        return data[0] & 0x1fu;
    }
    if (size < 2) {
        return 0;
    }
    return (data[0] >> 1) & 0x3fu;
}

std::vector<NalRange> split_annexb_nals(const uint8_t* data, size_t len,
                                        uint32_t codec) {
    std::vector<NalRange> nals;
    if (data == nullptr || len < 3) {
        return nals;
    }
    struct Sc {
        size_t start;
        size_t nal_start;
    };
    std::vector<Sc> scs;
    for (size_t i = 0; i + 3 <= len; ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            const bool four = (i > 0 && data[i - 1] == 0);
            scs.push_back(Sc{four ? i - 1 : i, i + 3});
            i += 2;
        }
    }
    for (size_t k = 0; k < scs.size(); ++k) {
        const size_t nal_start = scs[k].nal_start;
        const size_t nal_end = (k + 1 < scs.size()) ? scs[k + 1].start : len;
        if (nal_end <= nal_start) {
            continue;
        }
        NalRange nr;
        nr.data = data + nal_start;
        nr.size = nal_end - nal_start;
        nr.type = nalu_type_for_codec(codec, nr.data, nr.size);
        nals.push_back(nr);
    }
    return nals;
}

void append_start_code(std::vector<uint8_t>& out) {
    out.push_back(0);
    out.push_back(0);
    out.push_back(0);
    out.push_back(1);
}

void append_nal(std::vector<uint8_t>& out, const uint8_t* data, size_t len) {
    append_start_code(out);
    out.insert(out.end(), data, data + len);
}

std::vector<uint8_t> normalize_annexb_nals(const uint8_t* data, size_t len,
                                           uint32_t codec) {
    std::vector<uint8_t> out;
    const std::vector<NalRange> nals = split_annexb_nals(data, len, codec);
    for (const NalRange& nr : nals) {
        append_nal(out, nr.data, nr.size);
    }
    return out;
}

bool nalu_type_is_ps(uint32_t codec, uint32_t type) {
    if (codec == VENC_CODEC_AVC) {
        return type == 7 || type == 8;
    }
    return type == 32 || type == 33 || type == 34;
}

bool nalu_type_is_vcl(uint32_t codec, uint32_t type) {
    if (codec == VENC_CODEC_AVC) {
        return type >= 1 && type <= 5;
    }
    return type <= 31;
}

bool nalu_type_is_keyframe_slice(uint32_t codec, uint32_t type) {
    if (codec == VENC_CODEC_AVC) {
        return type == 5;
    }
    return type >= 16 && type <= 21;
}

bool nals_contain_required_ps(uint32_t codec,
                              const std::vector<NalRange>& nals) {
    bool have_sps = false;
    bool have_pps = false;
    bool have_vps = false;
    for (const NalRange& nr : nals) {
        if (codec == VENC_CODEC_AVC) {
            if (nr.type == 7) {
                have_sps = true;
            } else if (nr.type == 8) {
                have_pps = true;
            }
        } else {
            if (nr.type == 32) {
                have_vps = true;
            } else if (nr.type == 33) {
                have_sps = true;
            } else if (nr.type == 34) {
                have_pps = true;
            }
        }
    }
    if (codec == VENC_CODEC_AVC) {
        return have_sps && have_pps;
    }
    return have_vps && have_sps && have_pps;
}

std::vector<uint8_t> build_ps_blob_from_nals(uint32_t codec,
                                             const std::vector<NalRange>& nals) {
    std::vector<uint8_t> out;
    for (const NalRange& nr : nals) {
        if (nalu_type_is_ps(codec, nr.type)) {
            append_nal(out, nr.data, nr.size);
        }
    }
    return out;
}

#if U2604_VENC_MOCK_BACKEND

// ---------------------------------------------------------------------------
// Host mock backend: deterministic synthetic Annex-B H.264/HEVC NALUs
// ---------------------------------------------------------------------------

class BitWriter {
public:
    void bit(uint32_t value) {
        cur_ = (cur_ << 1) | (value & 1u);
        ++bits_;
        if (bits_ == 8) {
            bytes_.push_back(static_cast<uint8_t>(cur_));
            cur_ = 0;
            bits_ = 0;
        }
    }

    void u(uint32_t value, int count) {
        for (int i = count - 1; i >= 0; --i) {
            bit((value >> i) & 1u);
        }
    }

    void ue(uint32_t value) {
        const uint32_t code = value + 1u;
        int len = 0;
        for (uint32_t t = code; t > 0; t >>= 1) {
            ++len;
        }
        for (int i = 1; i < len; ++i) {
            bit(0);
        }
        u(code, len);
    }

    void se(int32_t value) {
        if (value <= 0) {
            ue(static_cast<uint32_t>(-2 * value));
        } else {
            ue(static_cast<uint32_t>(2 * value - 1));
        }
    }

    void align_zero() {
        while (bits_ != 0) {
            bit(0);
        }
    }

    void rbsp_trailing_bits() {
        bit(1);
        align_zero();
    }

    std::vector<uint8_t> take() {
        align_zero();
        return bytes_;
    }

private:
    std::vector<uint8_t> bytes_;
    uint32_t cur_ = 0;
    int bits_ = 0;
};

std::vector<uint8_t> escape_rbsp(const std::vector<uint8_t>& rbsp) {
    std::vector<uint8_t> out;
    out.reserve(rbsp.size() + rbsp.size() / 16 + 8);
    int zeros = 0;
    for (uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(b);
        if (b == 0) {
            ++zeros;
        } else {
            zeros = 0;
        }
    }
    return out;
}

std::vector<uint8_t> make_h264_nal(uint8_t header,
                                   const std::vector<uint8_t>& rbsp) {
    std::vector<uint8_t> nal;
    nal.push_back(header);
    const std::vector<uint8_t> escaped = escape_rbsp(rbsp);
    nal.insert(nal.end(), escaped.begin(), escaped.end());
    return nal;
}

std::vector<uint8_t> build_mock_h264_sps(uint32_t width, uint32_t height,
                                         uint32_t profile, uint32_t level) {
    const uint32_t prof =
        (profile == 66 || profile == 77 || profile == 100 || profile == 110 ||
         profile == 122 || profile == 244)
            ? profile
            : 100u;
    const uint32_t lvl = (level >= 10 && level <= 62) ? level : 41u;
    BitWriter bw;
    bw.u(prof, 8);
    bw.u(0, 8);  // constraint flags + reserved
    bw.u(lvl, 8);
    bw.ue(0);  // seq_parameter_set_id
    if (prof == 100 || prof == 110 || prof == 122 || prof == 244) {
        bw.ue(1);  // chroma_format_idc = 4:2:0
        bw.ue(0);  // bit_depth_luma_minus8
        bw.ue(0);  // bit_depth_chroma_minus8
        bw.bit(0); // qpprime_y_zero_transform_bypass_flag
        bw.bit(0); // seq_scaling_matrix_present_flag
    }
    bw.ue(0);  // log2_max_frame_num_minus4
    bw.ue(0);  // pic_order_cnt_type
    bw.ue(0);  // log2_max_pic_order_cnt_lsb_minus4
    bw.ue(1);  // max_num_ref_frames
    bw.bit(0); // gaps_in_frame_num_value_allowed_flag
    const uint32_t mbs_w = std::max<uint32_t>(1, (width + 15u) / 16u);
    const uint32_t mbs_h = std::max<uint32_t>(1, (height + 15u) / 16u);
    bw.ue(mbs_w - 1u);
    bw.ue(mbs_h - 1u);
    bw.bit(1); // frame_mbs_only_flag
    bw.bit(1); // direct_8x8_inference_flag
    const uint32_t crop_r = (mbs_w * 16u - width) / 2u;
    const uint32_t crop_b = (mbs_h * 16u - height) / 2u;
    if (crop_r != 0 || crop_b != 0) {
        bw.bit(1);
        bw.ue(0);
        bw.ue(crop_r);
        bw.ue(0);
        bw.ue(crop_b);
    } else {
        bw.bit(0);
    }
    bw.bit(0); // vui_parameters_present_flag
    bw.rbsp_trailing_bits();
    return make_h264_nal(0x67, bw.take());
}

std::vector<uint8_t> build_mock_h264_pps(uint32_t qp) {
    BitWriter bw;
    bw.ue(0);  // pic_parameter_set_id
    bw.ue(0);  // seq_parameter_set_id
    bw.bit(0); // entropy_coding_mode_flag (CAVLC)
    bw.bit(0); // bottom_field_pic_order_in_frame_present_flag
    bw.ue(0);  // num_slice_groups_minus1
    bw.ue(0);  // num_ref_idx_l0_default_active_minus1
    bw.ue(0);  // num_ref_idx_l1_default_active_minus1
    bw.bit(0); // weighted_pred_flag
    bw.u(0, 2); // weighted_bipred_idc
    const int32_t q = static_cast<int32_t>(qp <= 51u ? qp : 26u);
    bw.se(q - 26);
    bw.se(0);  // pic_init_qs_minus26
    bw.se(0);  // chroma_qp_index_offset
    bw.bit(1); // deblocking_filter_control_present_flag
    bw.bit(0); // constrained_intra_pred_flag
    bw.bit(0); // redundant_pic_cnt_present_flag
    bw.rbsp_trailing_bits();
    return make_h264_nal(0x68, bw.take());
}

std::vector<uint8_t> build_mock_h264_slice(bool key, uint32_t frame_index,
                                           uint64_t pts_us, uint32_t hash) {
    BitWriter bw;
    bw.ue(0);                 // first_mb_in_slice
    bw.ue(key ? 2u : 0u);     // slice_type I / P
    bw.ue(0);                 // pic_parameter_set_id
    bw.u(frame_index & 0xfu, 4);  // frame_num
    bw.u((frame_index * 2u) & 0xfu, 4);  // pic_order_cnt_lsb
    if (key) {
        bw.ue(0);  // idr_pic_id
        bw.bit(0); // no_output_of_prior_pics_flag
        bw.bit(0); // long_term_reference_flag
    } else {
        bw.bit(0); // num_ref_idx_active_override_flag
        bw.bit(0); // ref_pic_list_modification_flag_l0
        bw.bit(0); // adaptive_ref_pic_marking_mode_flag
    }
    bw.se(0);   // slice_qp_delta
    bw.ue(1);   // disable_deblocking_filter_idc = 1

    std::vector<uint8_t> rbsp = bw.take();
    // Deterministic synthetic slice payload.  Bytes stay in 0x20..0x7f so no
    // accidental Annex-B start code is introduced; emulation prevention is
    // applied anyway by make_h264_nal().
    for (int i = 0; i < 24; ++i) {
        uint32_t v = hash ^ (frame_index * 2654435761u) ^
                     static_cast<uint32_t>(pts_us * 40503ull) ^
                     static_cast<uint32_t>(i * 97);
        rbsp.push_back(static_cast<uint8_t>(0x20u + (v % 0x5fu)));
    }
    rbsp.push_back(0x80);  // rbsp stop bit byte
    return make_h264_nal(key ? 0x65 : 0x41, rbsp);
}

std::vector<uint8_t> make_hevc_nal(uint8_t type, uint32_t layer_id,
                                   const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> nal;
    const uint16_t hdr =
        static_cast<uint16_t>(((type & 0x3fu) << 9) | ((layer_id & 0x3fu) << 3) | 1u);
    nal.push_back(static_cast<uint8_t>((hdr >> 8) & 0xffu));
    nal.push_back(static_cast<uint8_t>(hdr & 0xffu));
    const std::vector<uint8_t> escaped = escape_rbsp(payload);
    nal.insert(nal.end(), escaped.begin(), escaped.end());
    return nal;
}

std::vector<uint8_t> build_mock_hevc_config() {
    // Structurally valid Annex-B VPS/SPS/PPS NALU framing with deterministic
    // payload bytes is sufficient for protocol/VAAPI-end-to-end testing.
    std::vector<uint8_t> out;
    std::vector<uint8_t> vps = make_hevc_nal(
        32, 0, {0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x00, 0x00,
                0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x99, 0xac,
                0x09});
    std::vector<uint8_t> sps = make_hevc_nal(
        33, 0, {0x01, 0x01, 0x60, 0x00, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x99, 0xa0, 0x01, 0x40, 0x20,
                0x05, 0xa1, 0x81, 0x3f, 0x80});
    std::vector<uint8_t> pps = make_hevc_nal(
        34, 0, {0xc1, 0x62, 0x08, 0x8b, 0x24, 0x40});
    append_nal(out, vps.data(), vps.size());
    append_nal(out, sps.data(), sps.size());
    append_nal(out, pps.data(), pps.size());
    return out;
}

std::vector<uint8_t> build_mock_hevc_slice(bool key, uint32_t frame_index,
                                           uint64_t pts_us, uint32_t hash) {
    std::vector<uint8_t> payload;
    payload.push_back(0x80);  // NAL header extension-ish payload
    for (int i = 0; i < 8; ++i) {
        payload.push_back(static_cast<uint8_t>((frame_index >> (i * 4)) & 0x7f));
    }
    for (int i = 0; i < 8; ++i) {
        payload.push_back(static_cast<uint8_t>((pts_us >> (i * 8)) & 0x7f));
    }
    for (int i = 0; i < 24; ++i) {
        uint32_t v = hash ^ (frame_index * 2654435761u) ^
                     static_cast<uint32_t>(pts_us * 40503ull) ^
                     static_cast<uint32_t>(i * 131);
        payload.push_back(static_cast<uint8_t>(0x20u + (v % 0x5fu)));
    }
    payload.push_back(0x80);
    return make_hevc_nal(key ? 19 : 1, 0, payload);
}

uint32_t mock_frame_hash(const uint8_t* data,
                         const struct u2604_venc_encode_frame_payload& fp) {
    if (data == nullptr) {
        return 0;
    }
    uint32_t hash = 2166136261u;
    const uint32_t rows = fp.height;
    for (uint32_t r = 0; r < rows; r += (rows > 64 ? rows / 32u : 1u)) {
        const uint64_t off = static_cast<uint64_t>(r) * fp.y_stride;
        for (uint32_t c = 0; c < fp.width; c += (fp.width > 64 ? fp.width / 32u : 1u)) {
            hash ^= data[off + c];
            hash *= 16777619u;
        }
    }
    const uint64_t uv_off = fp.uv_offset;
    const uint32_t uv_rows = (fp.height + 1u) / 2u;
    for (uint32_t r = 0; r < uv_rows; r += (uv_rows > 16 ? uv_rows / 8u : 1u)) {
        const uint64_t off = uv_off + static_cast<uint64_t>(r) * fp.uv_stride;
        for (uint32_t c = 0; c < fp.width; c += (fp.width > 32 ? fp.width / 16u : 1u)) {
            hash ^= data[off + c];
            hash *= 16777619u;
        }
    }
    return hash;
}

#endif  // U2604_VENC_MOCK_BACKEND

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

class VencSession {
public:
    VencSession(int fd, uid_t uid, bool verbose);
    ~VencSession();

    int fd() const { return fd_; }
    void request_stop();
    void run();

private:
    using OutputCallback = std::function<void(uint64_t, bool, bool, const uint8_t*,
                                              size_t)>;

    int fd_ = -1;
    uid_t uid_ = 0;
    bool verbose_ = false;

    std::atomic<bool> stop_ {false};
    std::atomic<bool> failed_ {false};
    std::mutex send_mu_;
    bool open_ = false;
    bool eos_sent_ = false;
    bool error_sent_ = false;
    struct u2604_venc_open_payload open_params_ {};

    std::vector<uint8_t> config_cache_;

    void send_error_and_fail(uint32_t code, const std::string& message);
    bool send_error_payload(uint32_t code, const std::string& message);
    bool send_ok(uint32_t ack_type, uint64_t pts_us,
                 const struct u2604_venc_ok_payload* open_ok);
    bool send_bitstream(uint64_t pts_us, uint32_t flags, const uint8_t* data,
                        size_t len);
    bool send_eos();
    void handle_encoder_output(uint64_t pts_us, bool is_config, bool is_keyframe,
                               const uint8_t* data, size_t len);
    bool handle_open(const uint8_t* payload, uint32_t plen);
    bool handle_encode_frame(const uint8_t* payload, uint32_t plen, int fd);
    bool handle_flush();

#if U2604_VENC_MOCK_BACKEND
    bool mock_open(struct u2604_venc_ok_payload* ok, std::string* err);
    bool mock_submit(const struct u2604_venc_encode_frame_payload& fp,
                     const uint8_t* data, size_t size, std::string* err);
    bool mock_flush(std::string* err);
    void mock_close();

    uint32_t mock_width_ = 0;
    uint32_t mock_height_ = 0;
    uint32_t mock_stride_ = 0;
    uint32_t mock_slice_h_ = 0;
    uint32_t mock_gop_ = 60;
    uint32_t mock_frame_index_ = 0;
    bool mock_config_emitted_ = false;
    std::vector<uint8_t> mock_config_;
#else
    bool android_open(struct u2604_venc_ok_payload* ok, std::string* err);
    bool android_submit(const struct u2604_venc_encode_frame_payload& fp,
                        const uint8_t* data, size_t size, std::string* err);
    bool android_flush(std::string* err);
    void android_close();
    void android_output_thread();
    bool android_configure_codec(std::string* err);
    bool android_copy_input(uint8_t* dst, size_t cap,
                            const struct u2604_venc_encode_frame_payload& fp,
                            const uint8_t* src, size_t src_size,
                            size_t* out_size, std::string* err);

    AMediaCodec* codec_ = nullptr;
    std::thread output_thread_;
    std::atomic<bool> out_stop_ {false};
    std::atomic<bool> output_failed_ {false};
    bool eos_queued_ = false;
    bool eos_seen_ = false;
    bool codec_started_ = false;
    std::string output_error_;
    uint32_t enc_stride_ = 0;
    uint32_t enc_slice_h_ = 0;
    std::mutex pts_mu_;
    std::deque<uint64_t> pts_fifo_;
    std::mutex eos_mu_;
    std::condition_variable eos_cv_;
#endif
};

// ---------------------------------------------------------------------------
// Shared session implementation
// ---------------------------------------------------------------------------

VencSession::VencSession(int fd, uid_t uid, bool verbose)
    : fd_(fd), uid_(uid), verbose_(verbose) {}

VencSession::~VencSession() {
    stop_.store(true, std::memory_order_release);
    if (fd_ >= 0) {
        (void)shutdown(fd_, SHUT_RDWR);
    }
#if U2604_VENC_MOCK_BACKEND
    mock_close();
#else
    android_close();
#endif
    if (fd_ >= 0) {
        (void)close(fd_);
        fd_ = -1;
    }
}

void VencSession::request_stop() {
    stop_.store(true, std::memory_order_release);
    if (fd_ >= 0) {
        (void)shutdown(fd_, SHUT_RDWR);
    }
}

bool VencSession::send_error_payload(uint32_t code,
                                     const std::string& message) {
    struct u2604_venc_error_payload ep;
    memset(&ep, 0, sizeof(ep));
    ep.err_code = code;
    const size_t n = message.size() < sizeof(ep.message) - 1
                         ? message.size()
                         : sizeof(ep.message) - 1;
    if (n > 0) {
        memcpy(ep.message, message.data(), n);
    }
    ep.message[n] = '\0';
    char errbuf[128] = {0};
    std::lock_guard<std::mutex> lock(send_mu_);
    const int rc = venc_send_msg(fd_, VENC_MSG_ERROR, &ep,
                                 static_cast<uint32_t>(sizeof(ep)), -1, 0,
                                 errbuf, sizeof(errbuf));
    return rc == 0;
}

void VencSession::send_error_and_fail(uint32_t code, const std::string& message) {
    failed_.store(true, std::memory_order_release);
    bool expected = false;
    if (!error_sent_ && !send_error_payload(code, message)) {
        (void)expected;
    }
    error_sent_ = true;
    log_line(verbose_, "fd=%d session error code=%u msg=%s", fd_, code,
             message.c_str());
}

bool VencSession::send_ok(uint32_t ack_type, uint64_t pts_us,
                          const struct u2604_venc_ok_payload* open_ok) {
    struct u2604_venc_ok_payload ok;
    memset(&ok, 0, sizeof(ok));
    ok.ack_type = ack_type;
    if (ack_type == VENC_OK_FRAME) {
        ok.pts_us = pts_us;
    } else if (ack_type == VENC_OK_OPEN && open_ok != nullptr) {
        ok = *open_ok;
        ok.ack_type = ack_type;
    }
    char errbuf[128] = {0};
    std::lock_guard<std::mutex> lock(send_mu_);
    const int rc = venc_send_msg(fd_, VENC_MSG_OK, &ok,
                                 static_cast<uint32_t>(sizeof(ok)), -1, 0,
                                 errbuf, sizeof(errbuf));
    if (rc != 0) {
        log_line(verbose_, "fd=%d failed to send OK(%u): %s", fd_, ack_type,
                 errbuf);
        return false;
    }
    return true;
}

bool VencSession::send_bitstream(uint64_t pts_us, uint32_t flags,
                                 const uint8_t* data, size_t len) {
    if (len == 0 || data == nullptr) {
        return true;
    }
    if (len > VENC_MAX_BITSTREAM_BYTES) {
        log_line(verbose_, "fd=%d bitstream too large: %zu", fd_, len);
        return false;
    }
    std::vector<uint8_t> payload(sizeof(struct u2604_venc_bitstream_payload) + len);
    struct u2604_venc_bitstream_payload bp;
    memset(&bp, 0, sizeof(bp));
    bp.pts_us = pts_us;
    bp.flags = flags;
    memcpy(payload.data(), &bp, sizeof(bp));
    memcpy(payload.data() + sizeof(bp), data, len);
    char errbuf[128] = {0};
    std::lock_guard<std::mutex> lock(send_mu_);
    const int rc = venc_send_msg(fd_, VENC_MSG_BITSTREAM, payload.data(),
                                 static_cast<uint32_t>(payload.size()), -1, 0,
                                 errbuf, sizeof(errbuf));
    if (rc != 0) {
        log_line(verbose_, "fd=%d failed to send BITSTREAM: %s", fd_, errbuf);
        return false;
    }
    return true;
}

bool VencSession::send_eos() {
    char errbuf[128] = {0};
    std::lock_guard<std::mutex> lock(send_mu_);
    const int rc = venc_send_msg(fd_, VENC_MSG_EOS, nullptr, 0, -1, 0, errbuf,
                                 sizeof(errbuf));
    return rc == 0;
}

void VencSession::handle_encoder_output(uint64_t pts_us, bool is_config,
                                        bool is_keyframe, const uint8_t* data,
                                        size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    const uint32_t codec = open_params_.codec;
    const std::vector<NalRange> nals = split_annexb_nals(data, len, codec);
    bool has_vcl = false;
    bool has_key_slice = false;
    for (const NalRange& nr : nals) {
        if (nalu_type_is_vcl(codec, nr.type)) {
            has_vcl = true;
        }
        if (nalu_type_is_keyframe_slice(codec, nr.type)) {
            has_key_slice = true;
        }
    }

    const std::vector<uint8_t> normalized = normalize_annexb_nals(data, len, codec);
    if (normalized.empty()) {
        return;
    }

    if (is_config && !has_vcl) {
        config_cache_ = normalized;
        log_line(verbose_, "cached codec config: %zu bytes", config_cache_.size());
        return;
    }

    const bool has_ps = nals_contain_required_ps(codec, nals);
    if (has_ps) {
        const std::vector<uint8_t> ps =
            build_ps_blob_from_nals(codec, nals);
        if (!ps.empty()) {
            config_cache_ = ps;
        }
    }
    const bool key = is_config || is_keyframe || has_key_slice;

    std::vector<uint8_t> out;
    uint32_t out_flags = 0;
    bool prepended = false;
    if (key && !has_ps && !config_cache_.empty()) {
        out.insert(out.end(), config_cache_.begin(), config_cache_.end());
        prepended = true;
    }
    out.insert(out.end(), normalized.begin(), normalized.end());
    if (key) {
        out_flags |= VENC_BS_FLAG_KEYFRAME;
    }
    if (has_ps || prepended) {
        out_flags |= VENC_BS_FLAG_CONFIG;
    }
    if (!send_bitstream(pts_us, out_flags, out.data(), out.size())) {
        failed_.store(true, std::memory_order_release);
        if (fd_ >= 0) {
            (void)shutdown(fd_, SHUT_RDWR);
        }
    }
}

bool VencSession::handle_open(const uint8_t* payload, uint32_t plen) {
    if (plen < sizeof(struct u2604_venc_open_payload)) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "OPEN payload too short");
        return false;
    }
    struct u2604_venc_open_payload op;
    memset(&op, 0, sizeof(op));
    memcpy(&op, payload, sizeof(op));
    if (open_) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST,
                            "OPEN received on already-open session");
        return false;
    }
    if (op.codec != VENC_CODEC_AVC && op.codec != VENC_CODEC_HEVC) {
        send_error_and_fail(VENC_ERR_UNSUPPORTED, "unsupported codec");
        return false;
    }
#if U2604_VENC_MOCK_BACKEND
    constexpr uint32_t kMinDim = 16u;
#else
    constexpr uint32_t kMinDim = 144u;
#endif
    if (op.width < kMinDim || op.height < kMinDim ||
        op.width > VENC_MAX_WIDTH || op.height > VENC_MAX_HEIGHT) {
        send_error_and_fail(VENC_ERR_UNSUPPORTED,
                            "dimensions outside encoder range");
        return false;
    }
    if ((op.width % VENC_ALIGN) != 0 || (op.height % VENC_ALIGN) != 0) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST,
                            "dimensions must be 2x2 aligned");
        return false;
    }
    if (op.fps_num == 0 || op.fps_den == 0 || op.fps_num > 1000000u ||
        op.fps_den > 1000000u) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "invalid frame rate");
        return false;
    }
    if (op.bitrate_bps == 0 || op.bitrate_bps > VENC_MAX_BITRATE_BPS) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "invalid bitrate");
        return false;
    }
    if (op.rc_mode < VENC_RC_CQP || op.rc_mode > VENC_RC_VBR) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "invalid rate control mode");
        return false;
    }
    if (op.qp > VENC_MAX_QP) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "qp out of range");
        return false;
    }
    if (op.gop_size > VENC_MAX_GOP_SIZE) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "gop_size out of range");
        return false;
    }
    if (op.gop_size == 0) {
        op.gop_size = 60;
    }
    open_params_ = op;
    config_cache_.clear();

    struct u2604_venc_ok_payload ok;
    memset(&ok, 0, sizeof(ok));
    std::string err;
    bool opened = false;
#if U2604_VENC_MOCK_BACKEND
    opened = mock_open(&ok, &err);
#else
    opened = android_open(&ok, &err);
#endif
    if (!opened) {
        send_error_and_fail(VENC_ERR_CODEC,
                            err.empty() ? "failed to open encoder" : err);
        return false;
    }
    open_ = true;
    if (!send_ok(VENC_OK_OPEN, 0, &ok)) {
        failed_.store(true, std::memory_order_release);
        return false;
    }
    log_line(verbose_,
             "fd=%d OPEN ok codec=%u %ux%u fps=%u/%u bitrate=%u rc=%u qp=%u "
             "gop=%u profile=%u level=%u stride=%u slice_h=%u",
             fd_, op.codec, op.width, op.height, op.fps_num, op.fps_den,
             op.bitrate_bps, op.rc_mode, op.qp, op.gop_size, op.profile,
             op.level, ok.stride, ok.slice_height);
    return true;
}

bool VencSession::handle_encode_frame(const uint8_t* payload, uint32_t plen,
                                      int rfd) {
    if (!open_ || eos_sent_) {
        send_error_and_fail(VENC_ERR_NOT_OPEN,
                            eos_sent_ ? "session already flushed" : "ENCODE_FRAME before OPEN");
        return false;
    }
    if (plen < sizeof(struct u2604_venc_encode_frame_payload)) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST,
                            "ENCODE_FRAME payload too short");
        return false;
    }
    struct u2604_venc_encode_frame_payload fp;
    memset(&fp, 0, sizeof(fp));
    memcpy(&fp, payload, sizeof(fp));
    if (fp.width != open_params_.width || fp.height != open_params_.height) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST,
                            "ENCODE_FRAME dimensions differ from OPEN");
        return false;
    }
    if ((fp.width % VENC_ALIGN) != 0 || (fp.height % VENC_ALIGN) != 0) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST,
                            "frame dimensions not aligned");
        return false;
    }
    if (fp.y_stride < fp.width || fp.uv_stride < fp.width) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "invalid stride");
        return false;
    }
    const uint64_t y_bytes = static_cast<uint64_t>(fp.y_stride) * fp.height;
    const uint32_t uv_rows = (fp.height + 1u) / 2u;
    const uint64_t uv_end =
        static_cast<uint64_t>(fp.uv_offset) +
        static_cast<uint64_t>(fp.uv_stride) * uv_rows;
    if (fp.uv_offset < y_bytes) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "uv_offset overlaps luma");
        return false;
    }
    if (uv_end > VENC_MAX_FRAME_BYTES) {
        send_error_and_fail(VENC_ERR_TOO_LARGE, "frame layout exceeds cap");
        return false;
    }
    if ((fp.flags & ~VENC_FRAME_FLAG_FORCE_IDR) != 0) {
        send_error_and_fail(VENC_ERR_BAD_REQUEST, "unknown frame flags");
        return false;
    }

    const uint8_t* frame_data = nullptr;
    size_t frame_size = 0;
    int mapped_fd = -1;
    void* map_addr = nullptr;
    size_t map_len = 0;
    std::string err;
    bool ok = false;

    if (rfd >= 0) {
        if (fp.inline_size != 0 || plen != sizeof(fp)) {
            send_error_and_fail(VENC_ERR_PROTOCOL,
                                "fd frame must not carry inline bytes");
            return false;
        }
        uint64_t fd_size = fp.fd_size;
        if (fd_size == 0) {
            struct stat st;
            if (fstat(rfd, &st) == 0 && st.st_size > 0) {
                fd_size = static_cast<uint64_t>(st.st_size);
            }
        }
        if (fd_size == 0 || fd_size > VENC_MAX_FRAME_BYTES) {
            send_error_and_fail(VENC_ERR_TOO_LARGE, "invalid fd frame size");
            return false;
        }
        if (fd_size < uv_end) {
            send_error_and_fail(VENC_ERR_BAD_REQUEST,
                                "fd smaller than frame layout");
            return false;
        }
        dma_buf_sync_fd(rfd, kDmaBufSyncStart | kDmaBufSyncRead);
        void* p = mmap(nullptr, static_cast<size_t>(fd_size), PROT_READ,
                       MAP_SHARED, rfd, 0);
        if (p == MAP_FAILED) {
            send_error_and_fail(VENC_ERR_INTERNAL, "mmap of frame fd failed");
            dma_buf_sync_fd(rfd, kDmaBufSyncEnd | kDmaBufSyncRead);
            return false;
        }
        map_addr = p;
        map_len = static_cast<size_t>(fd_size);
        mapped_fd = rfd;
        frame_data = static_cast<const uint8_t*>(p);
        frame_size = map_len;
#if U2604_VENC_MOCK_BACKEND
        ok = mock_submit(fp, frame_data, frame_size, &err);
#else
        ok = android_submit(fp, frame_data, frame_size, &err);
#endif
        dma_buf_sync_fd(mapped_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        munmap(map_addr, map_len);
        mapped_fd = -1;
    } else {
        if (fp.fd_size != 0) {
            send_error_and_fail(VENC_ERR_BAD_REQUEST,
                                "inline frame must not set fd_size");
            return false;
        }
        if (fp.inline_size == 0 ||
            plen != sizeof(fp) + fp.inline_size) {
            send_error_and_fail(VENC_ERR_BAD_REQUEST,
                                "invalid inline frame size");
            return false;
        }
        if (fp.inline_size < uv_end || fp.inline_size > VENC_MAX_FRAME_BYTES) {
            send_error_and_fail(VENC_ERR_BAD_REQUEST,
                                "inline frame smaller than layout");
            return false;
        }
        frame_data = payload + sizeof(fp);
        frame_size = fp.inline_size;
#if U2604_VENC_MOCK_BACKEND
        ok = mock_submit(fp, frame_data, frame_size, &err);
#else
        ok = android_submit(fp, frame_data, frame_size, &err);
#endif
    }

    if (!ok) {
        if (!failed_.load(std::memory_order_acquire)) {
            send_error_and_fail(VENC_ERR_CODEC,
                                err.empty() ? "encode failed" : err);
        }
        return false;
    }
    if (failed_.load(std::memory_order_acquire)) {
        return false;
    }
    if (!send_ok(VENC_OK_FRAME, fp.pts_us, nullptr)) {
        failed_.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

bool VencSession::handle_flush() {
    if (!open_) {
        send_error_and_fail(VENC_ERR_NOT_OPEN, "FLUSH before OPEN");
        return false;
    }
    if (!eos_sent_) {
        std::string err;
        bool ok = false;
#if U2604_VENC_MOCK_BACKEND
        ok = mock_flush(&err);
#else
        ok = android_flush(&err);
#endif
        if (!ok) {
            send_error_and_fail(VENC_ERR_CODEC,
                                err.empty() ? "flush failed" : err);
            return false;
        }
        eos_sent_ = true;
    }
    if (failed_.load(std::memory_order_acquire)) {
        return false;
    }
    if (!send_ok(VENC_OK_FLUSH, 0, nullptr)) {
        failed_.store(true, std::memory_order_release);
        return false;
    }
    if (!send_eos()) {
        failed_.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

void VencSession::run() {
    log_line(verbose_, "fd=%d session start uid=%u", fd_,
             static_cast<unsigned>(uid_));
    for (;;) {
        if (stop_.load(std::memory_order_acquire)) {
            break;
        }
        struct u2604_venc_msg_hdr hdr;
        memset(&hdr, 0, sizeof(hdr));
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        char errbuf[128] = {0};
        const int rc = venc_recv_msg_alloc(fd_, &hdr, &payload, &plen, &rfd,
                                           errbuf, sizeof(errbuf));
        if (rc != 0) {
            if (rc == -EMSGSIZE) {
                send_error_and_fail(VENC_ERR_TOO_LARGE, errbuf);
            } else if (rc == -EPROTO) {
                send_error_and_fail(VENC_ERR_PROTOCOL, errbuf);
            } else if (rc != -ECONNRESET) {
                log_line(verbose_, "fd=%d recv failed: %s", fd_, errbuf);
            }
            venc_free_msg(payload);
            venc_close_fd(&rfd);
            break;
        }

        bool keep_going = true;
        switch (hdr.type) {
            case VENC_MSG_OPEN: {
                if (rfd >= 0) {
                    send_error_and_fail(VENC_ERR_PROTOCOL,
                                        "unexpected fd on OPEN");
                    keep_going = false;
                } else {
                    keep_going = handle_open(
                        static_cast<const uint8_t*>(payload), plen);
                }
                break;
            }
            case VENC_MSG_ENCODE_FRAME: {
                keep_going = handle_encode_frame(
                    static_cast<const uint8_t*>(payload), plen, rfd);
                break;
            }
            case VENC_MSG_FLUSH: {
                if (rfd >= 0) {
                    send_error_and_fail(VENC_ERR_PROTOCOL,
                                        "unexpected fd on FLUSH");
                    keep_going = false;
                } else if (plen != 0) {
                    send_error_and_fail(VENC_ERR_BAD_REQUEST,
                                        "FLUSH payload must be empty");
                    keep_going = false;
                } else {
                    keep_going = handle_flush();
                }
                break;
            }
            case VENC_MSG_CLOSE: {
                if (rfd >= 0) {
                    send_error_and_fail(VENC_ERR_PROTOCOL,
                                        "unexpected fd on CLOSE");
                    keep_going = false;
                } else if (plen != 0) {
                    send_error_and_fail(VENC_ERR_BAD_REQUEST,
                                        "CLOSE payload must be empty");
                    keep_going = false;
                } else {
                    (void)send_ok(VENC_OK_CLOSE, 0, nullptr);
                    keep_going = false;
                }
                break;
            }
            default: {
                send_error_and_fail(VENC_ERR_PROTOCOL,
                                    "unknown message type");
                keep_going = false;
                break;
            }
        }
        venc_free_msg(payload);
        venc_close_fd(&rfd);
        if (!keep_going || failed_.load(std::memory_order_acquire)) {
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Host mock backend implementation
// ---------------------------------------------------------------------------

#if U2604_VENC_MOCK_BACKEND

bool VencSession::mock_open(struct u2604_venc_ok_payload* ok, std::string* err) {
    (void)err;
    mock_width_ = open_params_.width;
    mock_height_ = open_params_.height;
    mock_stride_ = align_up_u32(mock_width_, 64u);
    mock_slice_h_ = align_up_u32(mock_height_, 16u);
    mock_gop_ = open_params_.gop_size != 0 ? open_params_.gop_size : 60u;
    mock_frame_index_ = 0;
    mock_config_emitted_ = false;
    mock_config_.clear();
    if (open_params_.codec == VENC_CODEC_AVC) {
        const std::vector<uint8_t> sps = build_mock_h264_sps(
            mock_width_, mock_height_, open_params_.profile,
            open_params_.level);
        const std::vector<uint8_t> pps =
            build_mock_h264_pps(open_params_.qp);
        append_nal(mock_config_, sps.data(), sps.size());
        append_nal(mock_config_, pps.data(), pps.size());
    } else {
        mock_config_ = build_mock_hevc_config();
    }
    if (ok != nullptr) {
        memset(ok, 0, sizeof(*ok));
        ok->width = mock_width_;
        ok->height = mock_height_;
        ok->stride = mock_stride_;
        ok->slice_height = mock_slice_h_;
        ok->fourcc = VENC_FOURCC_NV12;
    }
    return true;
}

bool VencSession::mock_submit(
    const struct u2604_venc_encode_frame_payload& fp, const uint8_t* data,
    size_t size, std::string* err) {
    const uint64_t uv_end =
        static_cast<uint64_t>(fp.uv_offset) +
        static_cast<uint64_t>(fp.uv_stride) * ((fp.height + 1u) / 2u);
    if (data == nullptr || size < uv_end) {
        *err = "frame data smaller than layout";
        return false;
    }
    if (!mock_config_emitted_) {
        mock_config_emitted_ = true;
        handle_encoder_output(0, true, false, mock_config_.data(),
                              mock_config_.size());
    }
    const uint32_t hash = mock_frame_hash(data, fp);
    const bool key = mock_frame_index_ == 0 ||
                     (fp.flags & VENC_FRAME_FLAG_FORCE_IDR) != 0 ||
                     (mock_gop_ != 0 && (mock_frame_index_ % mock_gop_) == 0);
    std::vector<uint8_t> slice;
    if (open_params_.codec == VENC_CODEC_AVC) {
        slice = build_mock_h264_slice(key, mock_frame_index_, fp.pts_us, hash);
    } else {
        slice = build_mock_hevc_slice(key, mock_frame_index_, fp.pts_us, hash);
    }
    ++mock_frame_index_;
    std::vector<uint8_t> framed;
    append_nal(framed, slice.data(), slice.size());
    handle_encoder_output(fp.pts_us, false, key, framed.data(), framed.size());
    return !failed_.load(std::memory_order_acquire);
}

bool VencSession::mock_flush(std::string* err) {
    (void)err;
    return !failed_.load(std::memory_order_acquire);
}

void VencSession::mock_close() {
    mock_config_.clear();
}

#endif  // U2604_VENC_MOCK_BACKEND

// ---------------------------------------------------------------------------
// Android API 35 MediaCodec backend implementation
// ---------------------------------------------------------------------------

#if !U2604_VENC_MOCK_BACKEND

#ifndef AMEDIAFORMAT_KEY_REQUEST_SYNC_FRAME
#define AMEDIAFORMAT_KEY_REQUEST_SYNC_FRAME "request-sync"
#endif

#ifndef COLOR_FormatYUV420SemiPlanar
#define COLOR_FormatYUV420SemiPlanar 21
#endif
#ifndef COLOR_FormatYUV420Flexible
#define COLOR_FormatYUV420Flexible 0x7f420888
#endif
/* NDK r27c declares AMEDIAFORMAT_KEY_VIDEO_QP_AVERAGE (API 33) but does not
 * export the symbol from its libmediandk.so stub, so use the AOSP key string. */
#ifndef VENC_KEY_VIDEO_QP_AVERAGE
#define VENC_KEY_VIDEO_QP_AVERAGE "video-qp-average"
#endif
/* XRING O1 c2.xring.{avc,hevc}.encoder rejects BITRATE_MODE_CQ configure with
 * media_status=-10000 unless the vendor "quality" parameter (0..100, default
 * 80) is present; see vendor XML <Limit name="quality" range="0-100"
 * default="80"/> and algo.quality in libcodec2_x_venc.so, plus CCodec's
 * "quality is missing, which is required for video encoders in CQ.".
 * Live probes on Android 17 also show CCodec maps "video-qp-average" to the
 * output param coded.average-qp and ignores video-qp-* on input (no c2
 * equivalents), while the vendor CQ encoder maps quality q (0..100) to
 * QP = 51 - floor(q / 2) (measured q=0..99 on H.264; q=100 yields QP 0).
 * Convert the requested VA-API QP into that vendor quality scale. */
#ifndef VENC_KEY_QUALITY
#define VENC_KEY_QUALITY "quality"
#endif
int32_t qp_to_vendor_quality(uint32_t qp) {
    if (qp > VENC_MAX_QP) {
        qp = VENC_MAX_QP;
    }
    int32_t quality = static_cast<int32_t>(2u * (VENC_MAX_QP - qp));
    if (quality < 0) {
        quality = 0;
    }
    if (quality > 100) {
        quality = 100;
    }
    return quality;
}

// AOSP MediaCodecInfo.CodecProfileLevel constants (not exported by the NDK
// headers as symbols).
constexpr int32_t kAvcProfileBaseline = 1;
constexpr int32_t kAvcProfileMain = 2;
constexpr int32_t kAvcProfileHigh = 8;
constexpr int32_t kHevcProfileMain = 1;

int32_t map_avc_profile(uint32_t profile_idc) {
    switch (profile_idc) {
        case 66:
            return kAvcProfileBaseline;
        case 77:
            return kAvcProfileMain;
        case 100:
            return kAvcProfileHigh;
        default:
            return 0;
    }
}

int32_t map_hevc_profile(uint32_t profile_idc) {
    switch (profile_idc) {
        case 1:
            return kHevcProfileMain;
        default:
            return 0;
    }
}

int32_t map_avc_level(uint32_t level_idc) {
    switch (level_idc) {
        case 10:
            return 0x01;  // Level 1
        case 11:
            return 0x04;  // Level 1.1
        case 12:
            return 0x08;  // Level 1.2
        case 13:
            return 0x10;  // Level 1.3
        case 20:
            return 0x20;  // Level 2
        case 21:
            return 0x40;  // Level 2.1
        case 22:
            return 0x80;  // Level 2.2
        case 30:
            return 0x100;  // Level 3
        case 31:
            return 0x200;  // Level 3.1
        case 32:
            return 0x400;  // Level 3.2
        case 40:
            return 0x800;  // Level 4
        case 41:
            return 0x1000;  // Level 4.1
        case 42:
            return 0x2000;  // Level 4.2
        case 50:
            return 0x4000;  // Level 5
        case 51:
            return 0x8000;  // Level 5.1
        case 52:
            return 0x10000;  // Level 5.2
        default:
            return 0;
    }
}

int32_t map_hevc_level(uint32_t level_idc) {
    switch (level_idc) {
        case 30:
            return 0x01;  // Level 1
        case 60:
            return 0x04;  // Level 2
        case 63:
            return 0x08;  // Level 2.1
        case 90:
            return 0x10;  // Level 3
        case 93:
            return 0x20;  // Level 3.1
        case 120:
            return 0x40;  // Level 4
        case 123:
            return 0x80;  // Level 4.1
        case 150:
            return 0x100;  // Level 5
        case 153:
            return 0x200;  // Level 5.1
        case 156:
            return 0x400;  // Level 5.2
        case 180:
            return 0x800;  // Level 6
        case 183:
            return 0x1000;  // Level 6.1
        case 186:
            return 0x2000;  // Level 6.2
        default:
            return 0;
    }
}

std::string media_status_str(media_status_t st) {
    char buf[64];
    (void)snprintf(buf, sizeof(buf), "media_status=%d", static_cast<int>(st));
    return buf;
}

bool VencSession::android_configure_codec(std::string* err) {
    const bool is_avc = open_params_.codec == VENC_CODEC_AVC;
    const char* mime = is_avc ? "video/avc" : "video/hevc";
    const char* c2_name =
        is_avc ? "c2.xring.avc.encoder" : "c2.xring.hevc.encoder";
    const uint32_t fps =
        std::max<uint32_t>(1u, (open_params_.fps_num + open_params_.fps_den / 2u) /
                                   open_params_.fps_den);
    const uint32_t gop = open_params_.gop_size != 0 ? open_params_.gop_size : 60u;
    const uint32_t iframe_interval_sec =
        std::max<uint32_t>(1u, (gop + fps - 1u) / fps);
    const int32_t bitrate_mode =
        open_params_.rc_mode == VENC_RC_CQP
            ? 0
            : (open_params_.rc_mode == VENC_RC_CBR ? 2 : 1);
    const int32_t cqp_quality =
        open_params_.rc_mode == VENC_RC_CQP
            ? qp_to_vendor_quality(open_params_.qp)
            : -1;
    const uint32_t cfg_stride = align_up_u32(open_params_.width, 16u);
    const uint32_t cfg_slice_h = align_up_u32(open_params_.height, 16u);
    const int32_t profile =
        is_avc ? map_avc_profile(open_params_.profile)
               : map_hevc_profile(open_params_.profile);
    const int32_t level = is_avc ? map_avc_level(open_params_.level)
                                 : map_hevc_level(open_params_.level);

    const int32_t color_candidates[2] = {
        COLOR_FormatYUV420SemiPlanar,
        COLOR_FormatYUV420Flexible,
    };
    const char* color_names[2] = {"semiplanar-nv12", "flexible"};
    media_status_t last_st = AMEDIA_ERROR_UNKNOWN;
    for (int attempt = 0; attempt < 2; ++attempt) {
        AMediaCodec* c = AMediaCodec_createCodecByName(c2_name);
        if (c == nullptr) {
            c = AMediaCodec_createEncoderByType(mime);
        }
        if (c == nullptr) {
            *err = std::string("no encoder available for ") + mime;
            return false;
        }
        AMediaFormat* fmt = AMediaFormat_new();
        if (fmt == nullptr) {
            AMediaCodec_delete(c);
            *err = "AMediaFormat_new failed";
            return false;
        }
        AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH,
                              static_cast<int32_t>(open_params_.width));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT,
                              static_cast<int32_t>(open_params_.height));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT,
                              color_candidates[attempt]);
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_BIT_RATE,
                              static_cast<int32_t>(std::min<uint32_t>(
                                  open_params_.bitrate_bps,
                                  static_cast<uint32_t>(INT32_MAX))));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_FRAME_RATE,
                              static_cast<int32_t>(
                                  std::min<uint32_t>(fps, 1000u)));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL,
                              static_cast<int32_t>(iframe_interval_sec));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_BITRATE_MODE,
                              bitrate_mode);
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_STRIDE,
                              static_cast<int32_t>(cfg_stride));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_SLICE_HEIGHT,
                              static_cast<int32_t>(cfg_slice_h));
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_B_FRAMES, 0);
        if (open_params_.rc_mode == VENC_RC_CQP) {
            AMediaFormat_setInt32(fmt, VENC_KEY_QUALITY, cqp_quality);
            /* Kept for platforms that map the key to an input QP; Android 17
             * CCodec treats it as the coded.average-qp output key. */
            AMediaFormat_setInt32(
                fmt, VENC_KEY_VIDEO_QP_AVERAGE,
                static_cast<int32_t>(
                    std::min<uint32_t>(open_params_.qp, VENC_MAX_QP)));
        }
        if (profile != 0) {
            AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_PROFILE, profile);
        }
        if (level != 0) {
            AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_LEVEL, level);
        }
        // AMEDIACODEC_CONFIGURE_FLAG_ENCODE (1) is mandatory on Android 17
        // Codec2: flags=0 makes AMediaCodec_configure fail with -10000
        // (UNKNOWN_ERROR) for every encoder including c2.xring.* and
        // c2.android.*.
        last_st = AMediaCodec_configure(c, fmt, nullptr, nullptr,
                                        AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        AMediaFormat_delete(fmt);
        if (last_st == AMEDIA_OK) {
            codec_ = c;
            log_line(verbose_,
                     "configured %s color-format=%d(0x%x %s) %ux%u fps=%u "
                     "bitrate=%u mode=%d quality=%d gop=%u profile=%d level=%d",
                     c2_name, color_candidates[attempt],
                     static_cast<unsigned>(color_candidates[attempt]),
                     color_names[attempt], open_params_.width,
                     open_params_.height, fps, open_params_.bitrate_bps,
                     bitrate_mode, cqp_quality, gop, profile, level);
            break;
        }
        AMediaCodec_delete(c);
        log_line(verbose_,
                 "configure color-format=%d failed: %s",
                 color_candidates[attempt],
                 media_status_str(last_st).c_str());
    }
    if (codec_ == nullptr) {
        *err = "AMediaCodec_configure failed: " + media_status_str(last_st);
        return false;
    }
    return true;
}

bool VencSession::android_open(struct u2604_venc_ok_payload* ok,
                               std::string* err) {
    if (!android_configure_codec(err)) {
        return false;
    }
    const media_status_t st = AMediaCodec_start(codec_);
    if (st != AMEDIA_OK) {
        *err = "AMediaCodec_start failed: " + media_status_str(st);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
        return false;
    }
    codec_started_ = true;
    enc_stride_ = align_up_u32(open_params_.width, 16u);
    enc_slice_h_ = align_up_u32(open_params_.height, 16u);
    AMediaFormat* infmt = AMediaCodec_getInputFormat(codec_);
    if (infmt != nullptr) {
        int32_t stride = 0;
        int32_t slice_h = 0;
        int32_t color_format = 0;
        if (AMediaFormat_getInt32(infmt, AMEDIAFORMAT_KEY_STRIDE, &stride) &&
            stride > 0) {
            enc_stride_ = static_cast<uint32_t>(stride);
        }
        if (AMediaFormat_getInt32(infmt, AMEDIAFORMAT_KEY_SLICE_HEIGHT,
                                  &slice_h) &&
            slice_h > 0) {
            enc_slice_h_ = static_cast<uint32_t>(slice_h);
        }
        (void)AMediaFormat_getInt32(infmt, AMEDIAFORMAT_KEY_COLOR_FORMAT,
                                    &color_format);
        AMediaFormat_delete(infmt);
        log_line(verbose_, "input format stride=%u slice_height=%u color=0x%x",
                 enc_stride_, enc_slice_h_, static_cast<unsigned>(color_format));
    }
    if (enc_stride_ < open_params_.width) {
        enc_stride_ = open_params_.width;
    }
    if (enc_slice_h_ < open_params_.height) {
        enc_slice_h_ = open_params_.height;
    }
    if (ok != nullptr) {
        memset(ok, 0, sizeof(*ok));
        ok->width = open_params_.width;
        ok->height = open_params_.height;
        ok->stride = enc_stride_;
        ok->slice_height = enc_slice_h_;
        ok->fourcc = VENC_FOURCC_NV12;
    }
    out_stop_.store(false, std::memory_order_release);
    output_failed_.store(false, std::memory_order_release);
    try {
        output_thread_ = std::thread([this] { android_output_thread(); });
    } catch (...) {
        *err = "failed to start encoder output thread";
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
        codec_started_ = false;
        return false;
    }
    return true;
}

bool VencSession::android_copy_input(
    uint8_t* dst, size_t cap, const struct u2604_venc_encode_frame_payload& fp,
    const uint8_t* src, size_t src_size, size_t* out_size, std::string* err) {
    const uint32_t width = fp.width;
    const uint32_t height = fp.height;
    const uint32_t uv_rows = (height + 1u) / 2u;
    const uint32_t dst_stride = enc_stride_;
    const uint32_t dst_slice_h = enc_slice_h_;
    const uint32_t dst_uv_rows_max = (dst_slice_h + 1u) / 2u;
    const uint64_t dst_uv_off =
        static_cast<uint64_t>(dst_stride) * dst_slice_h;
    const uint64_t dst_total =
        dst_uv_off + static_cast<uint64_t>(dst_stride) * dst_uv_rows_max;
    const uint64_t src_need =
        static_cast<uint64_t>(fp.uv_offset) +
        static_cast<uint64_t>(fp.uv_stride) * uv_rows;
    if (src == nullptr || src_size < src_need) {
        *err = "source NV12 buffer smaller than frame layout";
        return false;
    }
    if (dst == nullptr || cap < dst_total || dst_total > SIZE_MAX) {
        *err = "codec input buffer too small for stride/slice-height";
        return false;
    }
    for (uint32_t row = 0; row < height; ++row) {
        uint8_t* d = dst + static_cast<uint64_t>(row) * dst_stride;
        const uint8_t* s = src + static_cast<uint64_t>(row) * fp.y_stride;
        memcpy(d, s, width);
        if (dst_stride > width) {
            memset(d + width, 0, dst_stride - width);
        }
    }
    if (dst_slice_h > height) {
        memset(dst + static_cast<uint64_t>(height) * dst_stride, 0,
               static_cast<size_t>(dst_slice_h - height) * dst_stride);
    }
    for (uint32_t row = 0; row < uv_rows; ++row) {
        uint8_t* d = dst + dst_uv_off +
                     static_cast<uint64_t>(row) * dst_stride;
        const uint8_t* s =
            src + fp.uv_offset + static_cast<uint64_t>(row) * fp.uv_stride;
        memcpy(d, s, width);
        if (dst_stride > width) {
            memset(d + width, 0, dst_stride - width);
        }
    }
    if (dst_uv_rows_max > uv_rows) {
        memset(dst + dst_uv_off + static_cast<uint64_t>(uv_rows) * dst_stride,
               0, static_cast<size_t>(dst_uv_rows_max - uv_rows) * dst_stride);
    }
    *out_size = static_cast<size_t>(dst_total);
    return true;
}

bool VencSession::android_submit(
    const struct u2604_venc_encode_frame_payload& fp, const uint8_t* data,
    size_t size, std::string* err) {
    if (codec_ == nullptr || !codec_started_) {
        *err = "encoder not started";
        return false;
    }
    if (output_failed_.load(std::memory_order_acquire)) {
        *err = output_error_.empty() ? "encoder output failed" : output_error_;
        return false;
    }
    ssize_t idx = -1;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(2000);
    while (std::chrono::steady_clock::now() < deadline &&
           !out_stop_.load(std::memory_order_acquire) &&
           !stop_.load(std::memory_order_acquire)) {
        idx = AMediaCodec_dequeueInputBuffer(codec_, 5000);
        if (idx >= 0) {
            break;
        }
        if (idx != AMEDIACODEC_INFO_TRY_AGAIN_LATER &&
            idx != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
            idx != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            break;
        }
    }
    if (idx < 0) {
        *err = "AMediaCodec_dequeueInputBuffer timed out";
        return false;
    }
    size_t cap = 0;
    uint8_t* dst = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(idx),
                                              &cap);
    size_t queued_size = 0;
    if (!android_copy_input(dst, cap, fp, data, size, &queued_size, err)) {
        (void)AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(idx), 0,
                                           0, fp.pts_us,
                                           AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
        return false;
    }
    if ((fp.flags & VENC_FRAME_FLAG_FORCE_IDR) != 0) {
        AMediaFormat* params = AMediaFormat_new();
        if (params != nullptr) {
            AMediaFormat_setInt32(params, AMEDIAFORMAT_KEY_REQUEST_SYNC_FRAME, 1);
            const media_status_t pst =
                AMediaCodec_setParameters(codec_, params);
            if (pst != AMEDIA_OK) {
                log_line(verbose_, "setParameters(request-sync) failed: %s",
                         media_status_str(pst).c_str());
            }
            AMediaFormat_delete(params);
        }
    }
    {
        std::lock_guard<std::mutex> lk(pts_mu_);
        pts_fifo_.push_back(fp.pts_us);
    }
    const media_status_t qst = AMediaCodec_queueInputBuffer(
        codec_, static_cast<size_t>(idx), 0, queued_size, fp.pts_us, 0);
    if (qst != AMEDIA_OK) {
        {
            std::lock_guard<std::mutex> lk(pts_mu_);
            if (!pts_fifo_.empty()) {
                pts_fifo_.pop_back();
            }
        }
        *err = "AMediaCodec_queueInputBuffer failed: " + media_status_str(qst);
        return false;
    }
    return true;
}

void VencSession::android_output_thread() {
    for (;;) {
        if (out_stop_.load(std::memory_order_acquire)) {
            break;
        }
        if (output_failed_.load(std::memory_order_acquire)) {
            break;
        }
        AMediaCodecBufferInfo info;
        memset(&info, 0, sizeof(info));
        const ssize_t idx =
            AMediaCodec_dequeueOutputBuffer(codec_, &info, 10000);
        if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER ||
            idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
            idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            continue;
        }
        if (idx < 0) {
            output_error_ = "AMediaCodec_dequeueOutputBuffer error";
            output_failed_.store(true, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lk(eos_mu_);
                eos_seen_ = true;
            }
            eos_cv_.notify_all();
            break;
        }
        size_t out_size = 0;
        const uint8_t* buf = AMediaCodec_getOutputBuffer(
            codec_, static_cast<size_t>(idx), &out_size);
        const uint32_t flags = info.flags;
        const bool is_eos =
            (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        const bool is_config_flag =
            (flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0;
        const bool is_key = (flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) != 0;
        const size_t offset =
            info.offset >= 0 ? static_cast<size_t>(info.offset) : 0;
        const size_t size = info.size > 0 ? static_cast<size_t>(info.size) : 0;
        if (!is_eos && buf != nullptr && size > 0 &&
            offset + size <= out_size) {
            const uint8_t* data = buf + offset;
            const std::vector<NalRange> nals =
                split_annexb_nals(data, size, open_params_.codec);
            bool has_vcl = false;
            for (const NalRange& nr : nals) {
                if (nalu_type_is_vcl(open_params_.codec, nr.type)) {
                    has_vcl = true;
                    break;
                }
            }
            const bool config_only = is_config_flag && !has_vcl && !is_key;
            uint64_t pts = 0;
            if (!config_only) {
                std::lock_guard<std::mutex> lk(pts_mu_);
                if (!pts_fifo_.empty()) {
                    pts = pts_fifo_.front();
                    pts_fifo_.pop_front();
                }
                if (info.presentationTimeUs > 0) {
                    pts = static_cast<uint64_t>(info.presentationTimeUs);
                }
            }
            handle_encoder_output(pts, is_config_flag, is_key, data, size);
        }
        (void)AMediaCodec_releaseOutputBuffer(codec_,
                                              static_cast<size_t>(idx), false);
        if (is_eos) {
            {
                std::lock_guard<std::mutex> lk(eos_mu_);
                eos_seen_ = true;
            }
            eos_cv_.notify_all();
            break;
        }
    }
}

bool VencSession::android_flush(std::string* err) {
    if (codec_ == nullptr || !codec_started_) {
        *err = "encoder not started";
        return false;
    }
    if (output_failed_.load(std::memory_order_acquire)) {
        *err = output_error_.empty() ? "encoder output failed" : output_error_;
        return false;
    }
    if (!eos_queued_) {
        ssize_t idx = -1;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(2000);
        while (std::chrono::steady_clock::now() < deadline) {
            idx = AMediaCodec_dequeueInputBuffer(codec_, 10000);
            if (idx >= 0) {
                break;
            }
            if (idx != AMEDIACODEC_INFO_TRY_AGAIN_LATER &&
                idx != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
                idx != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                break;
            }
            if (output_failed_.load(std::memory_order_acquire)) {
                break;
            }
        }
        if (idx < 0) {
            *err = "no input buffer available for EOS";
            return false;
        }
        const media_status_t qst = AMediaCodec_queueInputBuffer(
            codec_, static_cast<size_t>(idx), 0, 0, 0,
            AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
        if (qst != AMEDIA_OK) {
            *err = "queueInputBuffer(EOS) failed: " + media_status_str(qst);
            return false;
        }
        eos_queued_ = true;
    }
    std::unique_lock<std::mutex> lk(eos_mu_);
    (void)eos_cv_.wait_for(lk, std::chrono::milliseconds(5000),
                           [this] { return eos_seen_ || out_stop_.load(); });
    if (output_failed_.load(std::memory_order_acquire)) {
        *err = output_error_.empty() ? "encoder output failed" : output_error_;
        return false;
    }
    if (!eos_seen_) {
        *err = "encoder flush timed out waiting for EOS output";
        return false;
    }
    return true;
}

void VencSession::android_close() {
    out_stop_.store(true, std::memory_order_release);
    if (output_thread_.joinable()) {
        output_thread_.join();
    }
    if (codec_ != nullptr) {
        if (codec_started_) {
            (void)AMediaCodec_stop(codec_);
            codec_started_ = false;
        }
        (void)AMediaCodec_delete(codec_);
        codec_ = nullptr;
    }
}

#endif  // !U2604_VENC_MOCK_BACKEND

// ---------------------------------------------------------------------------
// Daemon options / worker isolation / main
// ---------------------------------------------------------------------------

struct DaemonOptions {
    std::string socket_path;
    std::string pidfile_path;
    std::vector<uid_t> allowed_uids;
    size_t max_sessions = 16;
    mode_t socket_mode = 0666;
    bool verbose = false;
    bool mock_backend = (U2604_VENC_MOCK_BACKEND != 0);
    bool isolate = true;
    bool have_worker_fd = false;
    int worker_fd = -1;
    bool have_socket = false;
    bool have_pidfile = false;
};

std::string g_argv0;
volatile sig_atomic_t g_terminate_requested = 0;

void print_usage(FILE* out) {
    std::fprintf(
        out,
        "u2604-vencd - T86 hardware video encode bridge daemon\n"
        "Usage:\n"
        "  u2604-vencd [--socket PATH|--sock PATH] [--max-sessions N]\n"
        "              [--allow-uid UID[,UID...]] [--pidfile PATH]\n"
        "              [--socket-mode OCTAL] [--world-rw] [--mock-backend]\n"
        "              [--isolate 0|1] [--worker-fd FD] [--verbose]\n"
        "Defaults:\n"
        "  --socket $U2604_VENC_SOCK or " VENC_DEFAULT_SOCKET "\n"
        "  --max-sessions 16\n"
        "  --allow-uid 0,1000\n"
        "  --socket-mode 0666\n"
        "  --isolate 1\n");
}

bool parse_u64(const std::string& text, uint64_t max_value, uint64_t* out) {
    if (text.empty() || out == nullptr) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = strtoull(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0' ||
        value > max_value) {
        return false;
    }
    *out = static_cast<uint64_t>(value);
    return true;
}

bool parse_uid_list(const std::string& text, std::vector<uid_t>* out) {
    if (out == nullptr || text.empty()) {
        return false;
    }
    out->clear();
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        const std::string token =
            comma == std::string::npos ? text.substr(start)
                                       : text.substr(start, comma - start);
        if (token.empty()) {
            return false;
        }
        uint64_t value = 0;
        if (!parse_u64(token, static_cast<uint64_t>(UINT32_MAX), &value)) {
            return false;
        }
        out->push_back(static_cast<uid_t>(value));
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return !out->empty();
}

bool parse_octal_mode(const std::string& text, mode_t* out) {
    if (text.empty() || out == nullptr) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long value = strtoul(text.c_str(), &end, 8);
    if (errno != 0 || end == text.c_str() || *end != '\0' || value > 0777ul) {
        return false;
    }
    *out = static_cast<mode_t>(value);
    return true;
}

bool parse_cli(int argc, char* argv[], DaemonOptions* opts,
               std::string* error) {
    opts->allowed_uids = {0, 1000};
    opts->isolate = true;
    opts->have_worker_fd = false;
    opts->worker_fd = -1;
    const char* env_sock = std::getenv("U2604_VENC_SOCK");
    if (env_sock != nullptr && env_sock[0] != '\0') {
        opts->socket_path = env_sock;
        opts->have_socket = true;
    } else {
        opts->socket_path = VENC_DEFAULT_SOCKET;
        opts->have_socket = true;
    }
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_value = [&](std::string* value) -> bool {
            if (i + 1 >= argc) {
                *error = "missing value for " + arg;
                return false;
            }
            *value = argv[++i];
            return true;
        };
        if (arg == "--help" || arg == "-h") {
            print_usage(stdout);
            std::exit(0);
        } else if (arg == "--socket" || arg == "--sock") {
            if (!need_value(&opts->socket_path)) {
                return false;
            }
            opts->have_socket = true;
        } else if (arg == "--pidfile") {
            if (!need_value(&opts->pidfile_path)) {
                return false;
            }
            opts->have_pidfile = true;
        } else if (arg == "--max-sessions") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 1024, &parsed) || parsed == 0) {
                *error = "invalid --max-sessions value";
                return false;
            }
            opts->max_sessions = static_cast<size_t>(parsed);
        } else if (arg == "--allow-uid") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            if (!parse_uid_list(value, &opts->allowed_uids)) {
                *error = "invalid --allow-uid list";
                return false;
            }
        } else if (arg == "--socket-mode") {
            std::string value;
            if (!need_value(&value) ||
                !parse_octal_mode(value, &opts->socket_mode)) {
                *error = "invalid --socket-mode octal value";
                return false;
            }
        } else if (arg == "--world-rw") {
            opts->socket_mode = 0666;
        } else if (arg == "--isolate") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            if (value == "0") {
                opts->isolate = false;
            } else if (value == "1") {
                opts->isolate = true;
            } else {
                *error = "invalid --isolate value (expected 0 or 1)";
                return false;
            }
        } else if (arg == "--worker-fd") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, static_cast<uint64_t>(INT_MAX), &parsed)) {
                *error = "invalid --worker-fd value";
                return false;
            }
            opts->worker_fd = static_cast<int>(parsed);
            opts->have_worker_fd = true;
        } else if (arg == "--mock-backend") {
#if U2604_VENC_MOCK_BACKEND
            opts->mock_backend = true;
#else
            *error = "--mock-backend is not compiled into this build";
            return false;
#endif
        } else if (arg == "--verbose") {
            opts->verbose = true;
        } else {
            *error = "unknown option: " + arg;
            return false;
        }
    }
    if (!opts->have_worker_fd && (!opts->have_socket ||
                                  opts->socket_path.empty())) {
        *error = "--socket PATH is required";
        return false;
    }
    return true;
}

int g_sig_pipe[2] = {-1, -1};

void handle_signal(int sig) {
    if (sig == SIGTERM || sig == SIGINT) {
        g_terminate_requested = 1;
    }
    if (g_sig_pipe[1] >= 0) {
        const char byte = 'x';
        const ssize_t ignored = write(g_sig_pipe[1], &byte, 1);
        (void)ignored;
    }
}

volatile sig_atomic_t g_worker_stop = 0;
volatile sig_atomic_t g_worker_cfd = -1;

void worker_signal_handler(int sig) {
    (void)sig;
    g_worker_stop = 1;
    const int fd = static_cast<int>(g_worker_cfd);
    if (fd >= 0) {
        (void)shutdown(fd, SHUT_RDWR);
    }
}

bool write_pidfile(const std::string& path, pid_t pid, std::string* err) {
    const int fd = open(path.c_str(),
                        O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        *err = "open pidfile failed: " + std::string(std::strerror(errno));
        return false;
    }
    char buf[64];
    const int n = snprintf(buf, sizeof(buf), "%ld\n", static_cast<long>(pid));
    if (n <= 0) {
        close(fd);
        *err = "pidfile formatting failed";
        return false;
    }
    size_t written = 0;
    while (written < static_cast<size_t>(n)) {
        const ssize_t w = write(fd, buf + written,
                                static_cast<size_t>(n) - written);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            *err = "write pidfile failed: " + std::string(std::strerror(errno));
            close(fd);
            return false;
        }
        written += static_cast<size_t>(w);
    }
    close(fd);
    return true;
}

void ensure_android_binder_thread_pool(bool verbose) {
#ifdef __ANDROID__
    void* bh = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (bh == nullptr) {
        log_line(verbose, "warning: dlopen(libbinder_ndk.so) failed");
        return;
    }
    auto set_max = reinterpret_cast<bool (*)(uint32_t)>(
        dlsym(bh, "ABinderProcess_setThreadPoolMaxThreadCount"));
    auto start_tp =
        reinterpret_cast<void (*)()>(dlsym(bh, "ABinderProcess_startThreadPool"));
    if (set_max != nullptr) {
        (void)set_max(4);
    }
    if (start_tp != nullptr) {
        start_tp();
    }
#else
    (void)verbose;
#endif
}

struct DaemonState {
    std::mutex clients_mu;
    std::condition_variable clients_cv;
    std::unordered_map<int, std::shared_ptr<VencSession>> active;
    bool stopping = false;
};

void send_reject_and_close(int cfd, uint32_t code, const char* message) {
    struct u2604_venc_error_payload ep;
    memset(&ep, 0, sizeof(ep));
    ep.err_code = code;
    if (message != nullptr) {
        (void)snprintf(ep.message, sizeof(ep.message), "%s", message);
    }
    char errbuf[128] = {0};
    (void)venc_send_msg(cfd, VENC_MSG_ERROR, &ep,
                        static_cast<uint32_t>(sizeof(ep)), -1, 0, errbuf,
                        sizeof(errbuf));
    close(cfd);
}

bool uid_allowed(const std::vector<uid_t>& allowed, uid_t uid) {
    return std::find(allowed.begin(), allowed.end(), uid) != allowed.end();
}

void remove_worker_pid(std::vector<pid_t>* workers, pid_t pid) {
    if (workers == nullptr) {
        return;
    }
    const auto it = std::find(workers->begin(), workers->end(), pid);
    if (it != workers->end()) {
        workers->erase(it);
    }
}

void log_worker_exit(pid_t pid, int status, bool verbose) {
    if (!verbose) {
        return;
    }
    if (WIFEXITED(status)) {
        log_line(true, "reaped worker pid=%d exit=%d", static_cast<int>(pid),
                 WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        log_line(true, "reaped worker pid=%d signal=%d", static_cast<int>(pid),
                 WTERMSIG(status));
    } else {
        log_line(true, "reaped worker pid=%d status=0x%x", static_cast<int>(pid),
                 static_cast<unsigned>(status));
    }
}

void reap_workers(std::vector<pid_t>* workers, bool verbose) {
    if (workers == nullptr) {
        return;
    }
    for (;;) {
        int status = 0;
        const pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid > 0) {
            remove_worker_pid(workers, pid);
            log_worker_exit(pid, status, verbose);
            continue;
        }
        if (pid == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        break;
    }
}

pid_t spawn_isolated_worker(int cfd, const DaemonOptions& opts) {
    constexpr int kWorkerClientFd = 3;
    std::vector<std::string> args;
    args.push_back(g_argv0.empty() ? std::string("u2604-vencd") : g_argv0);
    args.push_back("--worker-fd");
    args.push_back(std::to_string(kWorkerClientFd));
    if (opts.mock_backend) {
        args.push_back("--mock-backend");
    }
    if (opts.verbose) {
        args.push_back("--verbose");
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (std::string& s : args) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0) {
        log_line(opts.verbose, "fork failed: %s", std::strerror(errno));
        return -1;
    }
    if (pid == 0) {
        if (cfd != kWorkerClientFd) {
            if (dup2(cfd, kWorkerClientFd) != kWorkerClientFd) {
                _exit(127);
            }
        }
        if (fcntl(kWorkerClientFd, F_SETFD, 0) != 0) {
            _exit(127);
        }
        long cr_rc = -1;
#ifdef SYS_close_range
        cr_rc = syscall(SYS_close_range,
                        static_cast<unsigned int>(kWorkerClientFd + 1), ~0U,
                        0U);
#endif
        if (cr_rc != 0) {
            long max_fd = sysconf(_SC_OPEN_MAX);
            if (max_fd < 256 || max_fd > 65536) {
                max_fd = 4096;
            }
            for (int fd = kWorkerClientFd + 1; fd < static_cast<int>(max_fd);
                 ++fd) {
                (void)close(fd);
            }
        }
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGCHLD, SIG_DFL);
        (void)execv("/proc/self/exe", argv.data());
        const char* fallback =
            g_argv0.empty() ? "u2604-vencd" : g_argv0.c_str();
        (void)execvp(fallback, argv.data());
        _exit(127);
    }
    return pid;
}

void handle_accept_isolated(int listen_fd, const DaemonOptions& opts,
                            std::vector<pid_t>* workers) {
    for (;;) {
        const int cfd = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            log_line(opts.verbose, "accept4 failed: %s", std::strerror(errno));
            break;
        }
        struct ucred cred;
        memset(&cred, 0, sizeof(cred));
        socklen_t cred_len = sizeof(cred);
        if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0) {
            log_line(opts.verbose, "SO_PEERCRED failed: %s",
                     std::strerror(errno));
            close(cfd);
            continue;
        }
        if (!uid_allowed(opts.allowed_uids, cred.uid)) {
            log_line(opts.verbose,
                     "rejecting peer uid=%u pid=%d (not in allowlist)",
                     static_cast<unsigned>(cred.uid), static_cast<int>(cred.pid));
            send_reject_and_close(cfd, VENC_ERR_UNAUTHORIZED,
                                  "peer uid is not allowed");
            continue;
        }
        reap_workers(workers, opts.verbose);
        if (workers->size() >= opts.max_sessions) {
            log_line(opts.verbose,
                     "rejecting peer uid=%u: max sessions (%zu) reached",
                     static_cast<unsigned>(cred.uid), opts.max_sessions);
            send_reject_and_close(cfd, VENC_ERR_BUSY, "max sessions reached");
            continue;
        }
        const pid_t pid = spawn_isolated_worker(cfd, opts);
        if (pid < 0) {
            send_reject_and_close(cfd, VENC_ERR_INTERNAL,
                                  "failed to start worker process");
            continue;
        }
        close(cfd);
        workers->push_back(pid);
        log_line(opts.verbose, "spawned worker pid=%d uid=%u active=%zu",
                 static_cast<int>(pid), static_cast<unsigned>(cred.uid),
                 workers->size());
    }
}

void reap_pid_blocking(pid_t pid, bool verbose) {
    int status = 0;
    for (;;) {
        const pid_t r = waitpid(pid, &status, 0);
        if (r == pid) {
            log_worker_exit(pid, status, verbose);
            return;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return;
    }
}

void shutdown_isolated_workers(std::vector<pid_t>* workers, bool verbose) {
    if (workers == nullptr) {
        return;
    }
    for (const pid_t pid : *workers) {
        (void)kill(pid, SIGTERM);
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(500);
    while (!workers->empty() &&
           std::chrono::steady_clock::now() < deadline) {
        reap_workers(workers, verbose);
        if (workers->empty()) {
            break;
        }
        usleep(10000);
    }
    if (!workers->empty()) {
        log_line(verbose, "SIGKILL %zu remaining worker(s)", workers->size());
        for (const pid_t pid : *workers) {
            (void)kill(pid, SIGKILL);
        }
        while (!workers->empty()) {
            const pid_t pid = workers->front();
            reap_pid_blocking(pid, verbose);
            remove_worker_pid(workers, pid);
        }
    }
}

int run_worker(const DaemonOptions& opts) {
    const int cfd = opts.worker_fd;
    if (cfd < 0 || fcntl(cfd, F_GETFD) < 0) {
        std::fprintf(stderr, "error: invalid --worker-fd %d: %s\n", cfd,
                     std::strerror(errno));
        return 1;
    }
    g_worker_stop = 0;
    g_worker_cfd = static_cast<sig_atomic_t>(cfd);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = worker_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, nullptr);
    (void)sigaction(SIGTERM, &sa, nullptr);
    (void)signal(SIGPIPE, SIG_IGN);

    ensure_android_binder_thread_pool(opts.verbose);

    uid_t uid = 0;
    struct ucred cred;
    memset(&cred, 0, sizeof(cred));
    socklen_t cred_len = sizeof(cred);
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0) {
        uid = cred.uid;
    }
    log_line(opts.verbose, "worker start fd=%d uid=%u", cfd,
             static_cast<unsigned>(uid));
    {
        VencSession session(cfd, uid, opts.verbose);
        session.run();
    }
    log_line(opts.verbose, "worker exit fd=%d stop=%d", cfd,
             static_cast<int>(g_worker_stop));
    return 0;
}

void handle_accept(int listen_fd, const DaemonOptions& opts,
                   DaemonState* state) {
    for (;;) {
        const int cfd = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            log_line(opts.verbose, "accept4 failed: %s", std::strerror(errno));
            break;
        }
        struct ucred cred;
        memset(&cred, 0, sizeof(cred));
        socklen_t cred_len = sizeof(cred);
        if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0) {
            log_line(opts.verbose, "SO_PEERCRED failed: %s",
                     std::strerror(errno));
            close(cfd);
            continue;
        }
        if (!uid_allowed(opts.allowed_uids, cred.uid)) {
            log_line(opts.verbose,
                     "rejecting peer uid=%u pid=%d (not in allowlist)",
                     static_cast<unsigned>(cred.uid), static_cast<int>(cred.pid));
            send_reject_and_close(cfd, VENC_ERR_UNAUTHORIZED,
                                  "peer uid is not allowed");
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(state->clients_mu);
            if (state->stopping ||
                state->active.size() >= opts.max_sessions) {
                log_line(opts.verbose,
                         "rejecting peer uid=%u: max sessions (%zu) reached",
                         static_cast<unsigned>(cred.uid), opts.max_sessions);
                send_reject_and_close(cfd, VENC_ERR_BUSY, "max sessions reached");
                continue;
            }
            std::shared_ptr<VencSession> session =
                std::make_shared<VencSession>(cfd, cred.uid, opts.verbose);
            state->active.emplace(cfd, session);
            try {
                std::thread([state, session]() {
                    session->run();
                    {
                        std::lock_guard<std::mutex> lock(state->clients_mu);
                        state->active.erase(session->fd());
                        state->clients_cv.notify_all();
                    }
                }).detach();
            } catch (const std::exception& e) {
                state->active.erase(cfd);
                log_line(opts.verbose, "failed to spawn session thread: %s",
                         e.what());
                send_reject_and_close(cfd, VENC_ERR_INTERNAL,
                                      "failed to start session thread");
            }
        }
    }
}

int run_daemon(const DaemonOptions& opts) {
    if (!opts.isolate) {
        ensure_android_binder_thread_pool(opts.verbose);
    }
    g_terminate_requested = 0;

    if (pipe2(g_sig_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        std::fprintf(stderr, "error: pipe2 failed: %s\n",
                     std::strerror(errno));
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, nullptr);
    (void)sigaction(SIGTERM, &sa, nullptr);
    if (opts.isolate) {
        (void)sigaction(SIGCHLD, &sa, nullptr);
    }
    (void)signal(SIGPIPE, SIG_IGN);

    struct stat st;
    if (lstat(opts.socket_path.c_str(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            std::fprintf(stderr,
                         "error: socket path exists and is not a socket: %s\n",
                         opts.socket_path.c_str());
            return 1;
        }
        if (unlink(opts.socket_path.c_str()) != 0) {
            std::fprintf(stderr, "error: cannot remove stale socket: %s\n",
                         std::strerror(errno));
            return 1;
        }
    } else if (errno != ENOENT) {
        std::fprintf(stderr, "error: lstat socket path failed: %s\n",
                     std::strerror(errno));
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (opts.socket_path.size() >= sizeof(addr.sun_path)) {
        std::fprintf(stderr, "error: socket path too long\n");
        return 1;
    }
    memcpy(addr.sun_path, opts.socket_path.c_str(),
           opts.socket_path.size() + 1);

    const int listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) {
        std::fprintf(stderr, "error: socket() failed: %s\n",
                     std::strerror(errno));
        return 1;
    }
    if (bind(listen_fd, reinterpret_cast<struct sockaddr*>(&addr),
             sizeof(addr)) != 0) {
        std::fprintf(stderr, "error: bind(%s) failed: %s\n",
                     opts.socket_path.c_str(), std::strerror(errno));
        close(listen_fd);
        return 1;
    }
    if (chmod(opts.socket_path.c_str(), opts.socket_mode) != 0) {
        std::fprintf(stderr, "error: chmod socket failed: %s\n",
                     std::strerror(errno));
        close(listen_fd);
        unlink(opts.socket_path.c_str());
        return 1;
    }
    if (listen(listen_fd, 16) != 0) {
        std::fprintf(stderr, "error: listen() failed: %s\n",
                     std::strerror(errno));
        close(listen_fd);
        unlink(opts.socket_path.c_str());
        return 1;
    }
    const int flags = fcntl(listen_fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(listen_fd, F_SETFL, flags | O_NONBLOCK);
    }

    bool pidfile_written = false;
    if (opts.have_pidfile) {
        std::string pid_err;
        if (!write_pidfile(opts.pidfile_path, getpid(), &pid_err)) {
            std::fprintf(stderr, "error: %s\n", pid_err.c_str());
            close(listen_fd);
            unlink(opts.socket_path.c_str());
            return 1;
        }
        pidfile_written = true;
    }

    log_line(opts.verbose,
             "listening socket=%s mode=%04o max_sessions=%zu mock=%d isolate=%d",
             opts.socket_path.c_str(), static_cast<unsigned>(opts.socket_mode),
             opts.max_sessions, opts.mock_backend ? 1 : 0,
             opts.isolate ? 1 : 0);

    DaemonState state;
    std::vector<pid_t> workers;
    int exit_code = 0;
    for (;;) {
        struct pollfd pfds[2];
        memset(pfds, 0, sizeof(pfds));
        pfds[0].fd = listen_fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = g_sig_pipe[0];
        pfds[1].events = POLLIN;
        const int pr = poll(pfds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            log_line(opts.verbose, "poll failed: %s", std::strerror(errno));
            exit_code = 1;
            break;
        }
        if ((pfds[1].revents & POLLIN) != 0) {
            char drain[64];
            while (read(g_sig_pipe[0], drain, sizeof(drain)) > 0) {
            }
            if (g_terminate_requested) {
                log_line(opts.verbose, "shutdown signal received");
                break;
            }
            if (opts.isolate) {
                reap_workers(&workers, opts.verbose);
            }
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            if (opts.isolate) {
                handle_accept_isolated(listen_fd, opts, &workers);
            } else {
                handle_accept(listen_fd, opts, &state);
            }
        }
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            log_line(opts.verbose, "listening socket error/hangup");
            exit_code = 1;
            break;
        }
    }

    close(listen_fd);
    if (opts.isolate) {
        shutdown_isolated_workers(&workers, opts.verbose);
    } else {
        std::vector<std::shared_ptr<VencSession>> sessions;
        {
            std::lock_guard<std::mutex> lock(state.clients_mu);
            state.stopping = true;
            for (const auto& kv : state.active) {
                sessions.push_back(kv.second);
            }
        }
        for (const auto& session : sessions) {
            session->request_stop();
        }
        {
            std::unique_lock<std::mutex> lock(state.clients_mu);
            state.clients_cv.wait(lock,
                                  [&state] { return state.active.empty(); });
        }
    }
    unlink(opts.socket_path.c_str());
    if (pidfile_written) {
        unlink(opts.pidfile_path.c_str());
    }
    close(g_sig_pipe[0]);
    close(g_sig_pipe[1]);
    g_sig_pipe[0] = -1;
    g_sig_pipe[1] = -1;
    log_line(opts.verbose, "daemon exit code=%d", exit_code);
    return exit_code;
}

}  // namespace

int main(int argc, char* argv[]) {
    g_argv0 = (argc > 0 && argv[0] != nullptr) ? argv[0] : "u2604-vencd";
    DaemonOptions opts;
    std::string error;
    if (!parse_cli(argc, argv, &opts, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        print_usage(stderr);
        return 2;
    }
    if (opts.have_worker_fd) {
        return run_worker(opts);
    }
    return run_daemon(opts);
}
