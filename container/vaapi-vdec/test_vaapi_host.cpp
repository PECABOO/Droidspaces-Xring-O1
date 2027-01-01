// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// test_vaapi_host.cpp - Unit and real-libva integration tests for the T74
// Phase 2 u2604 VA-API driver.  Loads the real system libva.so.2 and
// libva-drm.so.2 via dlopen and exercises the driver with
// LIBVA_DRIVERS_PATH / LIBVA_DRIVER_NAME=u2604.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <va/va.h>
#include <va/va_drmcommon.h>
#include <va/va_enc_h264.h>
#include <va/va_enc_hevc.h>

#include <libdrm/drm_fourcc.h>

#include "av1_bitstream.h"
#include "h264_bitstream.h"
#include "hevc_bitstream.h"
#include "nv12_copy.h"
#include "u2604_vdec_proto.h"
#include "u2604_venc_proto.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <thread>
#include <utility>
#include <unistd.h>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const std::string& label) {
    if (cond) {
        ++g_pass;
        std::printf("PASS: %s\n", label.c_str());
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", label.c_str());
    }
}

struct VaApi {
    void* libva = nullptr;
    void* libva_drm = nullptr;

    VAStatus (*Initialize)(VADisplay, int*, int*) = nullptr;
    VAStatus (*Terminate)(VADisplay) = nullptr;
    const char* (*QueryVendorString)(VADisplay) = nullptr;
    int (*MaxNumProfiles)(VADisplay) = nullptr;
    VAStatus (*QueryConfigProfiles)(VADisplay, VAProfile*, int*) = nullptr;
    int (*MaxNumEntrypoints)(VADisplay) = nullptr;
    VAStatus (*QueryConfigEntrypoints)(VADisplay, VAProfile, VAEntrypoint*, int*) = nullptr;
    int (*MaxNumConfigAttributes)(VADisplay) = nullptr;
    VAStatus (*GetConfigAttributes)(VADisplay, VAProfile, VAEntrypoint,
                                    VAConfigAttrib*, int) = nullptr;
    VAStatus (*CreateConfig)(VADisplay, VAProfile, VAEntrypoint,
                             VAConfigAttrib*, int, VAConfigID*) = nullptr;
    VAStatus (*DestroyConfig)(VADisplay, VAConfigID) = nullptr;
    VAStatus (*QueryConfigAttributes)(VADisplay, VAConfigID, VAProfile*,
                                      VAEntrypoint*, VAConfigAttrib*, int*) = nullptr;
    int (*MaxNumImageFormats)(VADisplay) = nullptr;
    VAStatus (*QueryImageFormats)(VADisplay, VAImageFormat*, int*) = nullptr;
    VAStatus (*CreateSurfaces)(VADisplay, unsigned int, unsigned int,
                               unsigned int, VASurfaceID*, unsigned int,
                               VASurfaceAttrib*, unsigned int) = nullptr;
    VAStatus (*DestroySurfaces)(VADisplay, VASurfaceID*, int) = nullptr;
    VAStatus (*CreateContext)(VADisplay, VAConfigID, int, int, int,
                              VASurfaceID*, int, VAContextID*) = nullptr;
    VAStatus (*DestroyContext)(VADisplay, VAContextID) = nullptr;
    VAStatus (*CreateBuffer)(VADisplay, VAContextID, VABufferType, unsigned int,
                             unsigned int, void*, VABufferID*) = nullptr;
    VAStatus (*DestroyBuffer)(VADisplay, VABufferID) = nullptr;
    VAStatus (*MapBuffer)(VADisplay, VABufferID, void**) = nullptr;
    VAStatus (*UnmapBuffer)(VADisplay, VABufferID) = nullptr;
    VAStatus (*BeginPicture)(VADisplay, VAContextID, VASurfaceID) = nullptr;
    VAStatus (*RenderPicture)(VADisplay, VAContextID, VABufferID*, int) = nullptr;
    VAStatus (*EndPicture)(VADisplay, VAContextID) = nullptr;
    VAStatus (*SyncSurface)(VADisplay, VASurfaceID) = nullptr;
    VAStatus (*QuerySurfaceStatus)(VADisplay, VASurfaceID, VASurfaceStatus*) = nullptr;
    VAStatus (*QuerySurfaceAttributes)(VADisplay, VAConfigID, VASurfaceAttrib*,
                                       unsigned int*) = nullptr;
    VAStatus (*CreateImage)(VADisplay, VAImageFormat*, int, int, VAImage*) = nullptr;
    VAStatus (*DeriveImage)(VADisplay, VASurfaceID, VAImage*) = nullptr;
    VAStatus (*DestroyImage)(VADisplay, VAImageID) = nullptr;
    VAStatus (*GetImage)(VADisplay, VASurfaceID, int, int, unsigned int,
                         unsigned int, VAImageID) = nullptr;
    VAStatus (*PutImage)(VADisplay, VASurfaceID, VAImageID, int, int,
                         unsigned int, unsigned int, int, int, unsigned int,
                         unsigned int) = nullptr;
    VAStatus (*SyncBuffer)(VADisplay, VABufferID, uint64_t) = nullptr;
    VAStatus (*ExportSurfaceHandle)(VADisplay, VASurfaceID, uint32_t, uint32_t,
                                    void*) = nullptr;
    VADisplay (*GetDisplayDRM)(int) = nullptr;
};

template <typename T>
bool load_sym(void* handle, const char* name, T* out) {
    void* p = dlsym(handle, name);
    if (p == nullptr) {
        std::fprintf(stderr, "error: missing symbol %s: %s\n", name, dlerror());
        return false;
    }
    std::memcpy(out, &p, sizeof(p));
    return true;
}

bool load_va(VaApi* va) {
    va->libva = dlopen("libva.so.2", RTLD_NOW | RTLD_LOCAL);
    if (va->libva == nullptr) {
        std::fprintf(stderr, "error: dlopen(libva.so.2): %s\n", dlerror());
        return false;
    }
    va->libva_drm = dlopen("libva-drm.so.2", RTLD_NOW | RTLD_LOCAL);
    if (va->libva_drm == nullptr) {
        std::fprintf(stderr, "error: dlopen(libva-drm.so.2): %s\n", dlerror());
        return false;
    }
    bool ok = true;
    ok &= load_sym(va->libva, "vaInitialize", &va->Initialize);
    ok &= load_sym(va->libva, "vaTerminate", &va->Terminate);
    ok &= load_sym(va->libva, "vaQueryVendorString", &va->QueryVendorString);
    ok &= load_sym(va->libva, "vaMaxNumProfiles", &va->MaxNumProfiles);
    ok &= load_sym(va->libva, "vaQueryConfigProfiles", &va->QueryConfigProfiles);
    ok &= load_sym(va->libva, "vaMaxNumEntrypoints", &va->MaxNumEntrypoints);
    ok &= load_sym(va->libva, "vaQueryConfigEntrypoints", &va->QueryConfigEntrypoints);
    ok &= load_sym(va->libva, "vaMaxNumConfigAttributes", &va->MaxNumConfigAttributes);
    ok &= load_sym(va->libva, "vaGetConfigAttributes", &va->GetConfigAttributes);
    ok &= load_sym(va->libva, "vaCreateConfig", &va->CreateConfig);
    ok &= load_sym(va->libva, "vaDestroyConfig", &va->DestroyConfig);
    ok &= load_sym(va->libva, "vaQueryConfigAttributes", &va->QueryConfigAttributes);
    ok &= load_sym(va->libva, "vaMaxNumImageFormats", &va->MaxNumImageFormats);
    ok &= load_sym(va->libva, "vaQueryImageFormats", &va->QueryImageFormats);
    ok &= load_sym(va->libva, "vaCreateSurfaces", &va->CreateSurfaces);
    ok &= load_sym(va->libva, "vaDestroySurfaces", &va->DestroySurfaces);
    ok &= load_sym(va->libva, "vaCreateContext", &va->CreateContext);
    ok &= load_sym(va->libva, "vaDestroyContext", &va->DestroyContext);
    ok &= load_sym(va->libva, "vaCreateBuffer", &va->CreateBuffer);
    ok &= load_sym(va->libva, "vaDestroyBuffer", &va->DestroyBuffer);
    ok &= load_sym(va->libva, "vaMapBuffer", &va->MapBuffer);
    ok &= load_sym(va->libva, "vaUnmapBuffer", &va->UnmapBuffer);
    ok &= load_sym(va->libva, "vaBeginPicture", &va->BeginPicture);
    ok &= load_sym(va->libva, "vaRenderPicture", &va->RenderPicture);
    ok &= load_sym(va->libva, "vaEndPicture", &va->EndPicture);
    ok &= load_sym(va->libva, "vaSyncSurface", &va->SyncSurface);
    ok &= load_sym(va->libva, "vaQuerySurfaceStatus", &va->QuerySurfaceStatus);
    ok &= load_sym(va->libva, "vaQuerySurfaceAttributes", &va->QuerySurfaceAttributes);
    ok &= load_sym(va->libva, "vaCreateImage", &va->CreateImage);
    ok &= load_sym(va->libva, "vaDeriveImage", &va->DeriveImage);
    ok &= load_sym(va->libva, "vaDestroyImage", &va->DestroyImage);
    ok &= load_sym(va->libva, "vaGetImage", &va->GetImage);
    ok &= load_sym(va->libva, "vaPutImage", &va->PutImage);
    ok &= load_sym(va->libva, "vaSyncBuffer", &va->SyncBuffer);
    ok &= load_sym(va->libva, "vaExportSurfaceHandle", &va->ExportSurfaceHandle);
    ok &= load_sym(va->libva_drm, "vaGetDisplayDRM", &va->GetDisplayDRM);
    return ok;
}

// ---------------------------------------------------------------------------
// Probe mode for the LD_PRELOAD DRM render shim
// ---------------------------------------------------------------------------

int run_shim_probe() {
    const char* node = "/dev/dri/renderD128";
    int fd = open(node, O_RDONLY);
    std::printf("open_fd=%d\n", fd);
    if (fd >= 0) {
        struct stat fst;
        std::memset(&fst, 0, sizeof(fst));
        if (fstat(fd, &fst) == 0) {
            std::printf("fstat_isreg=%d\n", S_ISREG(fst.st_mode) ? 1 : 0);
            std::printf("fstat_size=%lld\n", static_cast<long long>(fst.st_size));
        }
        if (S_ISREG(fst.st_mode)) {
            char buf[128];
            std::memset(buf, 0, sizeof(buf));
            const ssize_t n = read(fd, buf, sizeof(buf) - 1);
            if (n >= 0) {
                buf[n] = '\0';
                std::printf("content=%s\n", buf);
            }
        }
        close(fd);
    }
    struct stat st;
    std::memset(&st, 0, sizeof(st));
    int rc = stat(node, &st);
    std::printf("stat_rc=%d\n", rc);
    if (rc == 0) {
        std::printf("stat_isreg=%d\n", S_ISREG(st.st_mode) ? 1 : 0);
        std::printf("stat_size=%lld\n", static_cast<long long>(st.st_size));
    }
    std::memset(&st, 0, sizeof(st));
    rc = lstat(node, &st);
    std::printf("lstat_rc=%d\n", rc);
    if (rc == 0) {
        std::printf("lstat_isreg=%d\n", S_ISREG(st.st_mode) ? 1 : 0);
    }
    rc = access(node, F_OK);
    std::printf("access_rc=%d\n", rc);
    const char* other = std::getenv("U2604_PROBE_OTHER");
    if (other != nullptr) {
        const int ofd = open(other, O_RDONLY);
        std::printf("other_fd=%d\n", ofd);
        if (ofd >= 0) {
            char buf[128];
            std::memset(buf, 0, sizeof(buf));
            const ssize_t n = read(ofd, buf, sizeof(buf) - 1);
            if (n >= 0) {
                buf[n] = '\0';
                std::printf("other_content=%s\n", buf);
            }
            close(ofd);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Bitstream unit tests
// ---------------------------------------------------------------------------

bool parse_h264_scaling_list(u2604::BitReader& br, size_t size,
                             const int* scan, std::vector<uint8_t>* raster) {
    int last = 8;
    int next = 8;
    raster->assign(64, 0);
    for (size_t j = 0; j < size; ++j) {
        if (next != 0) {
            int32_t delta = 0;
            if (!br.read_se(&delta)) {
                return false;
            }
            next = (last + delta + 256) % 256;
        }
        const int val = (next == 0) ? last : next;
        last = val;
        (*raster)[static_cast<size_t>(scan[j])] = static_cast<uint8_t>(val);
    }
    return true;
}

void unit_test_bitwriter_rbsp() {
    using namespace u2604;
    BitWriter w;
    w.write_ue(0);
    w.write_ue(1);
    w.write_ue(2);
    w.write_se(0);
    w.write_se(1);
    w.write_se(-1);
    w.rbsp_trailing_bits();
    const std::vector<uint8_t> bytes = w.finish();
    BitReader br(bytes.data(), bytes.size());
    uint32_t u = 0;
    int32_t s = 0;
    bool ok = br.read_ue(&u) && u == 0;
    ok = ok && br.read_ue(&u) && u == 1;
    ok = ok && br.read_ue(&u) && u == 2;
    ok = ok && br.read_se(&s) && s == 0;
    ok = ok && br.read_se(&s) && s == 1;
    ok = ok && br.read_se(&s) && s == -1;
    check(ok, "unit: bitwriter ue/se round-trip");

    const std::vector<uint8_t> raw = {0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
                                      0x00, 0x00, 0x02, 0x00, 0x00, 0x03,
                                      0x00, 0x00, 0x04, 0x12, 0x34};
    const std::vector<uint8_t> ebsp = escape_rbsp(raw);
    bool bad_pattern = false;
    size_t zeros = 0;
    for (size_t i = 0; i < ebsp.size(); ++i) {
        const uint8_t b = ebsp[i];
        if (zeros >= 2 && b < 0x03) {
            bad_pattern = true;
        }
        if (b == 0x00) {
            ++zeros;
        } else {
            zeros = 0;
        }
    }
    const std::vector<uint8_t> round = unescape_rbsp(ebsp.data(), ebsp.size());
    check(!bad_pattern && ebsp.size() == raw.size() + 4 && round == raw,
          "unit: RBSP emulation prevention escape/unescape");
}

void unit_test_h264() {
    using namespace u2604;
    VAPictureParameterBufferH264 pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.picture_width_in_mbs_minus1 = 7;   // 128
    pp.picture_height_in_mbs_minus1 = 5;  // 96
    pp.num_ref_frames = 2;
    pp.seq_fields.bits.chroma_format_idc = 1;
    pp.seq_fields.bits.frame_mbs_only_flag = 1;
    pp.seq_fields.bits.direct_8x8_inference_flag = 1;
    pp.seq_fields.bits.log2_max_frame_num_minus4 = 0;
    pp.seq_fields.bits.pic_order_cnt_type = 0;
    pp.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 0;
    pp.pic_init_qp_minus26 = -2;
    pp.pic_init_qs_minus26 = 0;
    pp.chroma_qp_index_offset = 1;
    pp.second_chroma_qp_index_offset = -1;
    pp.pic_fields.bits.entropy_coding_mode_flag = 1;
    pp.pic_fields.bits.transform_8x8_mode_flag = 1;
    pp.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    pp.pic_fields.bits.reference_pic_flag = 1;

    VAIQMatrixBufferH264 iq;
    std::memset(&iq, 0, sizeof(iq));
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 16; ++j) {
            iq.ScalingList4x4[i][j] = static_cast<uint8_t>(16 + (j % 4));
        }
    }
    for (int i = 0; i < 2; ++i) {
        for (int j = 0; j < 64; ++j) {
            iq.ScalingList8x8[i][j] = static_cast<uint8_t>(8 + ((j * 3) % 40));
        }
    }

    const H264ParamSets ps =
        synthesize_h264_ps(VAProfileH264High, pp, &iq, 0, 1, 0);
    bool hdr_ok = ps.sps_nal.size() > 2 && ps.sps_nal[0] == 0x67 &&
                  ps.pps_nal.size() > 2 && ps.pps_nal[0] == 0x68;
    hdr_ok = hdr_ok && ps.annexb.size() >= 12 &&
             ps.annexb[0] == 0 && ps.annexb[1] == 0 &&
             ps.annexb[2] == 0 && ps.annexb[3] == 1 &&
             ps.annexb[4] == 0x67;
    const size_t pps_pos = 4 + ps.sps_nal.size();
    hdr_ok = hdr_ok && pps_pos + 5 <= ps.annexb.size() &&
             ps.annexb[pps_pos] == 0 && ps.annexb[pps_pos + 1] == 0 &&
             ps.annexb[pps_pos + 2] == 0 && ps.annexb[pps_pos + 3] == 1 &&
             ps.annexb[pps_pos + 4] == 0x68;
    check(hdr_ok, "unit: H264 Annex-B SPS(7)+PPS(8) framing");

    bool ebsp_ok = true;
    auto check_ebsp = [&](const std::vector<uint8_t>& nal) {
        size_t zeros = 0;
        for (size_t i = 1; i < nal.size(); ++i) {
            const uint8_t b = nal[i];
            if (zeros >= 2 && b < 0x03) {
                ebsp_ok = false;
            }
            if (b == 0x00) {
                ++zeros;
            } else {
                zeros = 0;
            }
        }
    };
    check_ebsp(ps.sps_nal);
    check_ebsp(ps.pps_nal);
    check(ebsp_ok, "unit: H264 SPS/PPS no forbidden start-code emulation");

    const std::vector<uint8_t> sps_rbsp =
        unescape_rbsp(ps.sps_nal.data() + 1, ps.sps_nal.size() - 1);
    BitReader sr(sps_rbsp.data(), sps_rbsp.size());
    uint32_t v = 0;
    int32_t sv = 0;
    bool sps_ok = sr.read_bits(8, &v) && v == 100;
    sps_ok = sps_ok && sr.read_bits(8, &v) && v == 0x00;
    sps_ok = sps_ok && sr.read_bits(8, &v) && v == 51;
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;
    sps_ok = sps_ok && sr.read_ue(&v) && v == 1;  // chroma_format_idc
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // bit_depth_luma_minus8
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // bit_depth_chroma_minus8
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // qpprime
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // scaling matrix present
    for (int i = 0; i < 6 && sps_ok; ++i) {
        uint32_t present = 0;
        sps_ok = sr.read_bits(1, &present) && present == 1;
        std::vector<uint8_t> raster;
        sps_ok = sps_ok &&
                 parse_h264_scaling_list(sr, 16, kH264Zigzag4, &raster);
        for (int j = 0; j < 16 && sps_ok; ++j) {
            sps_ok = raster[static_cast<size_t>(j)] == iq.ScalingList4x4[i][j];
        }
    }
    for (int i = 0; i < 2 && sps_ok; ++i) {
        uint32_t present = 0;
        sps_ok = sr.read_bits(1, &present) && present == 1;
        std::vector<uint8_t> raster;
        sps_ok = sps_ok &&
                 parse_h264_scaling_list(sr, 64, kH264Zigzag8, &raster);
        for (int j = 0; j < 64 && sps_ok; ++j) {
            sps_ok = raster[static_cast<size_t>(j)] == iq.ScalingList8x8[i][j];
        }
    }
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // log2_max_frame_num_minus4
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // pic_order_cnt_type
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // log2_max_poc_lsb_minus4
    sps_ok = sps_ok && sr.read_ue(&v) && v == 2;  // max_num_ref_frames
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // gaps flag
    sps_ok = sps_ok && sr.read_ue(&v) && v == 7;  // width_mbs_minus1
    sps_ok = sps_ok && sr.read_ue(&v) && v == 5;  // height_map_units_minus1
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // frame_mbs_only
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // direct_8x8
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // cropping
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // vui present
    for (int i = 0; i < 8; ++i) {
        sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;
    }
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // bitstream_restriction_flag
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // mv_over_pic_boundaries
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;       // max_bytes_per_pic_denom
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;       // max_bits_per_mb_denom
    sps_ok = sps_ok && sr.read_ue(&v) && v == 16;      // log2_max_mv_length_h
    sps_ok = sps_ok && sr.read_ue(&v) && v == 16;      // log2_max_mv_length_v
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;       // max_num_reorder_frames
    sps_ok = sps_ok && sr.read_ue(&v) && v == 2;       // max_dec_frame_buffering
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // rbsp stop bit
    check(sps_ok, "unit: H264 High SPS fields + scaling matrices");

    const std::vector<uint8_t> pps_rbsp =
        unescape_rbsp(ps.pps_nal.data() + 1, ps.pps_nal.size() - 1);
    BitReader pr(pps_rbsp.data(), pps_rbsp.size());
    bool pps_ok = pr.read_ue(&v) && v == 0;
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 1;  // entropy
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // pic_order_present
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;  // num_slice_groups
    pps_ok = pps_ok && pr.read_ue(&v) && v == 1;  // l0 default
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;  // l1 default
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // weighted_pred
    pps_ok = pps_ok && pr.read_bits(2, &v) && v == 0;  // weighted_bipred_idc
    pps_ok = pps_ok && pr.read_se(&sv) && sv == -2;  // init_qp_minus26
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 0;  // init_qs_minus26
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 1;  // chroma_qp_index_offset
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 1;  // deblocking present
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // constrained intra
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // redundant pic cnt
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 1;  // transform_8x8_mode
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // pic_scaling_matrix
    pps_ok = pps_ok && pr.read_se(&sv) && sv == -1;  // second_chroma_qp
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 1;  // rbsp stop bit
    check(pps_ok, "unit: H264 High PPS fields");

    const H264ParamSets main_ps =
        synthesize_h264_ps(VAProfileH264Main, pp, nullptr, 0, 0, 0);
    const std::vector<uint8_t> main_rbsp =
        unescape_rbsp(main_ps.sps_nal.data() + 1, main_ps.sps_nal.size() - 1);
    BitReader mr(main_rbsp.data(), main_rbsp.size());
    bool main_ok = mr.read_bits(8, &v) && v == 77;
    main_ok = main_ok && mr.read_bits(8, &v) && v == 0x40;
    main_ok = main_ok && mr.read_bits(8, &v) && v == 51;
    check(main_ok, "unit: H264 Main SPS profile/constraints/level 51");

    // H.264 frame cropping: 1920x1080 display inside 1920x1088 macroblocks.
    VAPictureParameterBufferH264 crop_pp;
    std::memset(&crop_pp, 0, sizeof(crop_pp));
    crop_pp.picture_width_in_mbs_minus1 = 119;   // 120 * 16 = 1920
    crop_pp.picture_height_in_mbs_minus1 = 67;   // 68 * 16 = 1088
    crop_pp.seq_fields.bits.frame_mbs_only_flag = 1;
    crop_pp.pic_fields.bits.entropy_coding_mode_flag = 1;
    crop_pp.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    const H264ParamSets crop_ps = synthesize_h264_ps(
        VAProfileH264Main, crop_pp, nullptr, 0, 0, 0, 1920, 1080);
    const std::vector<uint8_t> crop_rbsp =
        unescape_rbsp(crop_ps.sps_nal.data() + 1, crop_ps.sps_nal.size() - 1);
    BitReader cr(crop_rbsp.data(), crop_rbsp.size());
    bool crop_ok = cr.read_bits(8, &v) && v == 77;
    crop_ok = crop_ok && cr.read_bits(8, &v) && v == 0x40;
    crop_ok = crop_ok && cr.read_bits(8, &v) && v == 51;
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // sps_id
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // log2_max_frame_num_minus4
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // poc_type
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // log2_max_poc_lsb_minus4
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // max_num_ref_frames
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 0;  // gaps flag
    crop_ok = crop_ok && cr.read_ue(&v) && v == 119;  // width_mbs_minus1
    crop_ok = crop_ok && cr.read_ue(&v) && v == 67;   // height_map_units_minus1
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 1;  // frame_mbs_only
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 0;  // direct_8x8
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 1;  // frame_cropping_flag
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // crop_left
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // crop_right
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // crop_top
    crop_ok = crop_ok && cr.read_ue(&v) && v == 4;    // crop_bottom=(1088-1080)/2
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 1;  // vui present
    for (int i = 0; i < 8 && crop_ok; ++i) {
        crop_ok = cr.read_bits(1, &v) && v == 0;
    }
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 1;  // bitstream_restriction
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 1;  // mv over boundaries
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;
    crop_ok = crop_ok && cr.read_ue(&v) && v == 16;
    crop_ok = crop_ok && cr.read_ue(&v) && v == 16;
    crop_ok = crop_ok && cr.read_ue(&v) && v == 0;    // max_num_reorder_frames
    crop_ok = crop_ok && cr.read_ue(&v) && v == 1;    // max_dec_frame_buffering
    crop_ok = crop_ok && cr.read_bits(1, &v) && v == 1;  // rbsp stop bit
    check(crop_ok, "unit: H264 frame_cropping flag 1920x1080 in 1920x1088");

    // Slice prefix parse + Annex-B wrapping without double start codes.
    BitWriter sw;
    sw.write_ue(0);
    sw.write_ue(2);
    sw.write_ue(0);
    sw.write_bits(0, 4);
    sw.write_ue(0);
    sw.rbsp_trailing_bits();
    std::vector<uint8_t> slice;
    slice.push_back(0x65);  // IDR, nal_ref_idc=3
    const std::vector<uint8_t> payload = sw.finish();
    slice.insert(slice.end(), payload.begin(), payload.end());
    const H264SlicePrefix pref = parse_h264_slice_prefix(slice.data(), slice.size());
    check(pref.valid && pref.nal_unit_type == 5 && pref.first_mb_in_slice == 0 &&
              pref.slice_type == 2 && pref.pps_id == 0,
          "unit: H264 slice header prefix parse");

    const std::vector<std::vector<uint8_t>> slices_naked = {slice};
    const std::vector<uint8_t> au1 =
        h264_build_access_unit(ps, true, slices_naked);
    const std::vector<uint8_t> expected_tail = {0, 0, 0, 1, 0x65};
    const bool naked_ok =
        std::search(au1.end() - static_cast<long>(slice.size() + 4), au1.end(),
                    expected_tail.begin(), expected_tail.end()) != au1.end() ||
        au1.size() >= slice.size() + 4;
    std::vector<uint8_t> slice_with_sc = {0, 0, 1};
    slice_with_sc.insert(slice_with_sc.end(), slice.begin(), slice.end());
    const std::vector<std::vector<uint8_t>> slices_with_sc = {slice_with_sc};
    const std::vector<uint8_t> au2 =
        h264_build_access_unit(ps, false, slices_with_sc);
    const std::vector<uint8_t> bad_double = {0, 0, 0, 1, 0, 0, 0, 1};
    const bool no_double =
        std::search(au2.begin(), au2.end(), bad_double.begin(), bad_double.end()) ==
        au2.end();
    check(naked_ok && au2.size() == 3 + slice.size() && no_double,
          "unit: H264 slice start-code wrapping avoids double start codes");
}

void unit_test_hevc() {
    using namespace u2604;
    VAPictureParameterBufferHEVC pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.pic_width_in_luma_samples = 128;
    pp.pic_height_in_luma_samples = 96;
    pp.CurrPic.picture_id = 1;
    pp.CurrPic.pic_order_cnt = 4;
    pp.ReferenceFrames[0].picture_id = 2;
    pp.ReferenceFrames[0].pic_order_cnt = 2;
    pp.ReferenceFrames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
    pp.pic_fields.bits.chroma_format_idc = 1;
    pp.pic_fields.bits.scaling_list_enabled_flag = 1;
    pp.pic_fields.bits.amp_enabled_flag = 1;
    pp.slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag = 1;
    pp.slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag = 1;
    pp.sps_max_dec_pic_buffering_minus1 = 3;
    pp.log2_min_luma_coding_block_size_minus3 = 0;
    pp.log2_diff_max_min_luma_coding_block_size = 3;
    pp.log2_min_transform_block_size_minus2 = 0;
    pp.log2_diff_max_min_transform_block_size = 3;
    pp.max_transform_hierarchy_depth_inter = 2;
    pp.max_transform_hierarchy_depth_intra = 2;
    pp.num_short_term_ref_pic_sets = 1;
    pp.init_qp_minus26 = 0;
    pp.pps_cb_qp_offset = 0;
    pp.pps_cr_qp_offset = 0;
    pp.pps_beta_offset_div2 = 0;
    pp.pps_tc_offset_div2 = 0;
    pp.log2_parallel_merge_level_minus2 = 0;

    VAIQMatrixBufferHEVC iq;
    std::memset(&iq, 0, sizeof(iq));
    for (int m = 0; m < 6; ++m) {
        for (int j = 0; j < 16; ++j) {
            iq.ScalingList4x4[m][j] = 16;
        }
        for (int j = 0; j < 64; ++j) {
            iq.ScalingList8x8[m][j] = static_cast<uint8_t>(16 + (j % 3));
            iq.ScalingList16x16[m][j] = static_cast<uint8_t>(16 + (j % 5));
        }
        iq.ScalingListDC16x16[m] = 8;
    }
    for (int m = 0; m < 2; ++m) {
        for (int j = 0; j < 64; ++j) {
            iq.ScalingList32x32[m][j] = static_cast<uint8_t>(16 + (j % 7));
        }
        iq.ScalingListDC32x32[m] = 8;
    }

    const HevcParamSets ps = synthesize_hevc_ps(pp, &iq, 0);
    bool framing = ps.vps_nal.size() > 2 && ps.vps_nal[0] == 0x40 &&
                   ps.vps_nal[1] == 0x01 && ps.sps_nal.size() > 2 &&
                   ps.sps_nal[0] == 0x42 && ps.sps_nal[1] == 0x01 &&
                   ps.pps_nal.size() > 2 && ps.pps_nal[0] == 0x44 &&
                   ps.pps_nal[1] == 0x01;
    const size_t off_sps = 4 + ps.vps_nal.size();
    const size_t off_pps = off_sps + 4 + ps.sps_nal.size();
    framing = framing && ps.annexb.size() > off_pps + 5 &&
              ps.annexb[0] == 0 && ps.annexb[1] == 0 &&
              ps.annexb[2] == 0 && ps.annexb[3] == 1 &&
              ps.annexb[off_sps] == 0 && ps.annexb[off_sps + 1] == 0 &&
              ps.annexb[off_sps + 2] == 0 && ps.annexb[off_sps + 3] == 1 &&
              ps.annexb[off_sps + 4] == 0x42 &&
              ps.annexb[off_pps] == 0 && ps.annexb[off_pps + 1] == 0 &&
              ps.annexb[off_pps + 2] == 0 && ps.annexb[off_pps + 3] == 1 &&
              ps.annexb[off_pps + 4] == 0x44;
    check(framing, "unit: HEVC Annex-B VPS(32)+SPS(33)+PPS(34) framing");

    bool ebsp_ok = true;
    auto check_ebsp = [&](const std::vector<uint8_t>& nal) {
        size_t zeros = 0;
        for (size_t i = 2; i < nal.size(); ++i) {
            const uint8_t b = nal[i];
            if (zeros >= 2 && b < 0x03) {
                ebsp_ok = false;
            }
            if (b == 0x00) {
                ++zeros;
            } else {
                zeros = 0;
            }
        }
    };
    check_ebsp(ps.vps_nal);
    check_ebsp(ps.sps_nal);
    check_ebsp(ps.pps_nal);
    check(ebsp_ok, "unit: HEVC parameter sets RBSP escaped");

    const std::vector<uint8_t> sps_rbsp =
        unescape_rbsp(ps.sps_nal.data() + 2, ps.sps_nal.size() - 2);
    BitReader sr(sps_rbsp.data(), sps_rbsp.size());
    uint32_t v = 0;
    int32_t sv = 0;
    bool sps_ok = sr.read_bits(4, &v) && v == 0;
    sps_ok = sps_ok && sr.read_bits(3, &v) && v == 0;
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // temporal_id_nesting
    sps_ok = sps_ok && sr.read_bits(2, &v) && v == 0;  // profile_space
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // tier
    sps_ok = sps_ok && sr.read_bits(5, &v) && v == 1;  // profile_idc Main
    uint32_t compat = 0;
    sps_ok = sps_ok && sr.read_bits(32, &compat) && compat == 0x40000000u;
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // progressive
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // interlaced
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // non_packed
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // frame_only
    sps_ok = sps_ok && sr.read_bits(32, &v) && v == 0;  // reserved 32
    sps_ok = sps_ok && sr.read_bits(12, &v) && v == 0;  // remaining 12
    sps_ok = sps_ok && sr.read_bits(8, &v) && v == 93;  // level 3.1
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // sps_id
    sps_ok = sps_ok && sr.read_ue(&v) && v == 1;  // chroma_format_idc
    sps_ok = sps_ok && sr.read_ue(&v) && v == 128;  // width
    sps_ok = sps_ok && sr.read_ue(&v) && v == 96;  // height
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // conformance window
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // bit_depth_luma_minus8
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // bit_depth_chroma_minus8
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // log2_max_poc_lsb_minus4
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // ordering info present
    sps_ok = sps_ok && sr.read_ue(&v) && v == 3;  // max_dec_pic_buffering_minus1
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // max_num_reorder_pics
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // max_latency_increase_plus1
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // log2_min_cb_minus3
    sps_ok = sps_ok && sr.read_ue(&v) && v == 3;  // log2_diff_max_min_cb
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // log2_min_tb_minus2
    sps_ok = sps_ok && sr.read_ue(&v) && v == 3;  // log2_diff_max_min_tb
    sps_ok = sps_ok && sr.read_ue(&v) && v == 2;  // max_tx_hierarchy_inter
    sps_ok = sps_ok && sr.read_ue(&v) && v == 2;  // max_tx_hierarchy_intra
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // scaling_list_enabled
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // scaling list data present
    for (int size_id = 0; size_id < 4 && sps_ok; ++size_id) {
        const int mcount = size_id == 3 ? 2 : 6;
        const int coef = std::min(64, 1 << (4 + (size_id << 1)));
        for (int m = 0; m < mcount && sps_ok; ++m) {
            sps_ok = sr.read_bits(1, &v) && v == 1;
            if (size_id > 1) {
                sps_ok = sps_ok && sr.read_se(&sv) && sv == 0;
            }
            int last = 8;
            for (int j = 0; j < coef && sps_ok; ++j) {
                int32_t delta = 0;
                sps_ok = sr.read_se(&delta);
                last += delta;
                int expected = 16;
                if (size_id == 0) {
                    expected = iq.ScalingList4x4[m][j];
                } else if (size_id == 1) {
                    expected = iq.ScalingList8x8[m][j];
                } else if (size_id == 2) {
                    expected = iq.ScalingList16x16[m][j];
                } else {
                    expected = iq.ScalingList32x32[m][j];
                }
                sps_ok = sps_ok && last == expected;
            }
        }
    }
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // amp
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // sao
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // pcm
    sps_ok = sps_ok && sr.read_ue(&v) && v == 0;  // num_short_term_ref_pic_sets == 0
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // long_term_ref_present
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // temporal_mvp
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // strong_intra_smoothing
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // vui
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 0;  // extension
    sps_ok = sps_ok && sr.read_bits(1, &v) && v == 1;  // rbsp stop bit
    check(sps_ok, "unit: HEVC SPS fields nst=0 + scaling lists");

    const std::vector<uint8_t> pps_rbsp =
        unescape_rbsp(ps.pps_nal.data() + 2, ps.pps_nal.size() - 2);
    BitReader pr(pps_rbsp.data(), pps_rbsp.size());
    bool pps_ok = pr.read_ue(&v) && v == 0;  // pps_id
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;  // sps_id
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // dependent slices
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // output_flag_present
    pps_ok = pps_ok && pr.read_bits(3, &v) && v == 0;  // extra slice header bits
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // sign_data_hiding
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // cabac_init_present
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;  // l0 default
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;  // l1 default
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 0;  // init_qp_minus26
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // constrained_intra
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // transform_skip
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // cu_qp_delta
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 0;  // cb_qp_offset
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 0;  // cr_qp_offset
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // slice_chroma_qp_offsets
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // weighted_pred
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // weighted_bipred
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // transquant_bypass
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // tiles_enabled
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // entropy_coding_sync
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // loop_filter_across_slices
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 1;  // deblocking present
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // override enabled
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // pps disabled
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 0;  // pps beta
    pps_ok = pps_ok && pr.read_se(&sv) && sv == 0;  // pps tc
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // pps scaling list
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // lists_modification
    pps_ok = pps_ok && pr.read_ue(&v) && v == 0;  // log2_parallel_merge_level
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // slice_header_ext
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 0;  // pps_extension
    pps_ok = pps_ok && pr.read_bits(1, &v) && v == 1;  // rbsp stop bit
    check(pps_ok, "unit: HEVC PPS fields");

    BitWriter sw;
    sw.write_bit(1);
    sw.write_bit(0);
    sw.write_ue(0);
    sw.write_ue(2);
    sw.rbsp_trailing_bits();
    std::vector<uint8_t> slice = {0x26, 0x01};  // IDR_W_RADL (19), tid=1
    const std::vector<uint8_t> payload = sw.finish();
    slice.insert(slice.end(), payload.begin(), payload.end());
    const HevcSlicePrefix pref =
        parse_hevc_slice_prefix(slice.data(), slice.size());
    check(pref.valid && pref.nal_type == 19 && pref.pps_id == 0 &&
              pref.first_slice_segment_in_pic,
          "unit: HEVC slice segment prefix parse + IRAP detection");

    // P-slice referencing SPS RPS entry (flag=1, nst=2, idx=0) -> inline RPS
    // (flag=0 + delta_poc=-1) with untouched CABAC payload byte alignment.
    VAPictureParameterBufferHEVC rpp;
    std::memset(&rpp, 0, sizeof(rpp));
    rpp.pic_width_in_luma_samples = 128;
    rpp.pic_height_in_luma_samples = 96;
    rpp.CurrPic.picture_id = 1;
    rpp.CurrPic.pic_order_cnt = 2;
    rpp.ReferenceFrames[0].picture_id = 2;
    rpp.ReferenceFrames[0].pic_order_cnt = 1;
    rpp.ReferenceFrames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
    rpp.pic_fields.bits.chroma_format_idc = 1;
    rpp.slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag = 1;
    rpp.num_short_term_ref_pic_sets = 2;
    rpp.log2_max_pic_order_cnt_lsb_minus4 = 0;
    rpp.log2_min_luma_coding_block_size_minus3 = 1;       // min CB 16
    rpp.log2_diff_max_min_luma_coding_block_size = 1;     // max CB 32
    rpp.log2_min_transform_block_size_minus2 = 0;
    rpp.log2_diff_max_min_transform_block_size = 3;
    rpp.max_transform_hierarchy_depth_inter = 1;
    rpp.max_transform_hierarchy_depth_intra = 1;
    rpp.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1;

    BitWriter pw;
    const size_t prefix_bit_count_before_flag = [&]() -> size_t {
        pw.write_bit(1);   // first_slice_segment_in_pic_flag
        pw.write_ue(0);    // slice_pic_parameter_set_id
        pw.write_ue(1);    // slice_type = P
        pw.write_bits(2, 4);  // slice_pic_order_cnt_lsb (CurrPic POC 2)
        return pw.bit_size();
    }();
    pw.write_bit(1);       // short_term_ref_pic_set_sps_flag = 1
    pw.write_bit(0);       // short_term_ref_pic_set_idx (nst=2 -> 1 bit)
    const size_t pos_after_idx = pw.bit_size();
    pw.write_bit(1);       // slice_temporal_mvp_enabled_flag
    pw.write_bit(0);       // num_ref_idx_active_override_flag
    // l0 default = 0 -> no collocated_ref_idx
    pw.write_ue(0);        // five_minus_max_num_merge_cand
    pw.write_se(0);        // slice_qp_delta
    pw.write_bit(1);       // slice_loop_filter_across_slices_enabled_flag
    const size_t content_end_bits = pw.bit_size();
    pw.write_bit(1);       // byte_alignment stop bit
    while ((pw.bit_size() % 8u) != 0u) {
        pw.write_bit(0);
    }
    const std::vector<uint8_t> orig_header_rbsp = pw.finish();
    const std::vector<uint8_t> orig_header_ebsp = escape_rbsp(orig_header_rbsp);
    std::vector<uint8_t> cabac = {0x8e, 0x5f, 0xff, 0xea, 0x71, 0x96,
                                  0xa0, 0x2c, 0x1b, 0xb0, 0x00, 0x00, 0x01,
                                  0xde, 0xad, 0xbe, 0xef};
    std::vector<uint8_t> orig_nal = {0x02, 0x01};  // TRAIL_R, tid=1
    orig_nal.insert(orig_nal.end(), orig_header_ebsp.begin(),
                    orig_header_ebsp.end());
    orig_nal.insert(orig_nal.end(), cabac.begin(), cabac.end());

    const uint32_t slice_byte_offset =
        2u + static_cast<uint32_t>(orig_header_rbsp.size());
    const std::vector<uint8_t> rewritten_fast =
        hevc_rewrite_slice_inline_rps(rpp, orig_nal.data(), orig_nal.size(),
                                      slice_byte_offset, 0);
    const std::vector<uint8_t> rewritten_fallback =
        hevc_rewrite_slice_inline_rps(rpp, orig_nal.data(), orig_nal.size(), 0, 0);
    std::vector<uint8_t> expected_nal = {0x02, 0x01};
    {
        BitWriter ew;
        for (size_t i = 0; i < prefix_bit_count_before_flag; ++i) {
            ew.write_bit((orig_header_rbsp[i >> 3] >> (7u - (i & 7u))) & 1u);
        }
        ew.write_bit(0);          // short_term_ref_pic_set_sps_flag = 0
        ew.write_ue(1);           // num_negative_pics = 1
        ew.write_ue(0);           // num_positive_pics = 0
        ew.write_ue(0);           // delta_poc_s0_minus1 = 0 -> delta -1
        ew.write_bit(1);          // used_by_curr_pic_s0_flag
        for (size_t i = pos_after_idx; i < content_end_bits; ++i) {
            ew.write_bit((orig_header_rbsp[i >> 3] >> (7u - (i & 7u))) & 1u);
        }
        ew.write_bit(1);          // byte_alignment stop bit
        while ((ew.bit_size() % 8u) != 0u) {
            ew.write_bit(0);
        }
        const std::vector<uint8_t> exp_hdr_rbsp = ew.finish();
        const std::vector<uint8_t> exp_hdr_ebsp = escape_rbsp(exp_hdr_rbsp);
        expected_nal.insert(expected_nal.end(), exp_hdr_ebsp.begin(),
                            exp_hdr_ebsp.end());
        expected_nal.insert(expected_nal.end(), cabac.begin(), cabac.end());
    }
    const bool cabac_preserved =
        rewritten_fast.size() >= cabac.size() &&
        std::equal(cabac.begin(), cabac.end(),
                   rewritten_fast.end() - static_cast<long>(cabac.size()));
    const bool exact_match =
        rewritten_fast == expected_nal && rewritten_fallback == expected_nal;
    const std::vector<uint8_t> idr_unchanged =
        hevc_rewrite_slice_inline_rps(rpp, slice.data(), slice.size(), 0, 0);
    check(cabac_preserved && exact_match && idr_unchanged == slice,
          "unit: HEVC slice inline-RPS rewrite preserves CABAC byte alignment");
}

void unit_test_av1() {
    using namespace u2604;
    VADecPictureParameterBufferAV1 pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.profile = 0;
    pp.order_hint_bits_minus_1 = 6;
    pp.bit_depth_idx = 0;
    pp.matrix_coefficients = 1;
    pp.seq_info_fields.fields.use_128x128_superblock = 0;
    pp.seq_info_fields.fields.enable_filter_intra = 1;
    pp.seq_info_fields.fields.enable_intra_edge_filter = 1;
    pp.seq_info_fields.fields.enable_interintra_compound = 1;
    pp.seq_info_fields.fields.enable_masked_compound = 1;
    pp.seq_info_fields.fields.enable_dual_filter = 1;
    pp.seq_info_fields.fields.enable_order_hint = 1;
    pp.seq_info_fields.fields.enable_jnt_comp = 1;
    pp.seq_info_fields.fields.enable_cdef = 1;
    pp.seq_info_fields.fields.mono_chrome = 0;
    pp.seq_info_fields.fields.color_range = 0;
    pp.seq_info_fields.fields.subsampling_x = 1;
    pp.seq_info_fields.fields.subsampling_y = 1;
    pp.seq_info_fields.fields.film_grain_params_present = 0;
    pp.frame_width_minus1 = 127;
    pp.frame_height_minus1 = 95;
    pp.pic_info_fields.bits.frame_type = 0;
    pp.pic_info_fields.bits.allow_warped_motion = 0;
    pp.pic_info_fields.bits.use_superres = 0;

    const std::vector<uint8_t> obu = av1_make_sequence_header_obu(pp);
    const Av1ObuScan scan = av1_scan_obus(obu.data(), obu.size());
    bool hdr_ok = obu.size() > 4 && ((obu[0] >> 3) & 0x0f) == 1 &&
                  (obu[0] & 0x02) != 0 && scan.valid && scan.has_sequence_header;
    // Parse LEB128 size field.
    size_t pos = 1;
    uint64_t size = 0;
    int shift = 0;
    while (pos < obu.size()) {
        const uint8_t b = obu[pos++];
        size |= static_cast<uint64_t>(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0) {
            break;
        }
        shift += 7;
    }
    hdr_ok = hdr_ok && size == obu.size() - pos;
    check(hdr_ok, "unit: AV1 Sequence Header OBU framing + LEB128 size");

    BitReader br(obu.data() + pos, static_cast<size_t>(size));
    uint32_t v = 0;
    bool seq_ok = br.read_bits(3, &v) && v == 0;  // seq_profile
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // still_picture
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // reduced header
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // timing_info_present
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // initial_display_delay
    seq_ok = seq_ok && br.read_bits(5, &v) && v == 0;  // operating_points_cnt_minus_1
    seq_ok = seq_ok && br.read_bits(12, &v) && v == 0;  // operating_point_idc
    seq_ok = seq_ok && br.read_bits(5, &v) && v == 0;  // seq_level_idx (2.0 for 128x96)
    seq_ok = seq_ok && br.read_bits(4, &v) && v == 6;  // width bits minus1
    seq_ok = seq_ok && br.read_bits(4, &v) && v == 6;  // height bits minus1
    seq_ok = seq_ok && br.read_bits(7, &v) && v == 127;  // max width -1
    seq_ok = seq_ok && br.read_bits(7, &v) && v == 95;  // max height -1
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // frame_id_numbers
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // use_128x128
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // filter_intra
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // intra_edge_filter
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // interintra_compound
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // masked_compound
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // warped_motion
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // dual_filter
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // order_hint
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // jnt_comp
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // ref_frame_mvs
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // choose_screen_content
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // choose_integer_mv
    seq_ok = seq_ok && br.read_bits(3, &v) && v == 6;  // order_hint_bits_minus_1
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // enable_superres
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // enable_cdef
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // enable_restoration
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // high_bitdepth
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // mono_chrome
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // color_description
    seq_ok = seq_ok && br.read_bits(8, &v) && v == 2;  // color_primaries
    seq_ok = seq_ok && br.read_bits(8, &v) && v == 2;  // transfer
    seq_ok = seq_ok && br.read_bits(8, &v) && v == 1;  // matrix_coefficients
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // color_range
    seq_ok = seq_ok && br.read_bits(2, &v) && v == 0;  // chroma_sample_position
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // separate_uv_delta_q
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 0;  // film_grain_params_present
    seq_ok = seq_ok && br.read_bits(1, &v) && v == 1;  // trailing stop bit
    check(seq_ok, "unit: AV1 Sequence Header fields");

    const std::vector<uint8_t> frame_obu = av1_make_obu(6, {0x11, 0x22, 0x33}, true);
    const std::vector<uint8_t> prepared =
        av1_prepare_packet(pp, frame_obu, true);
    const Av1ObuScan pscan = av1_scan_obus(prepared.data(), prepared.size());
    const bool starts_seq =
        prepared.size() > obu.size() &&
        std::equal(obu.begin(), obu.end(), prepared.begin()) &&
        std::equal(frame_obu.begin(), frame_obu.end(),
                   prepared.begin() + static_cast<long>(obu.size()));
    const std::vector<uint8_t> passthrough =
        av1_prepare_packet(pp, prepared, true);
    const bool no_dup = passthrough == prepared;
    const std::vector<uint8_t> inter =
        av1_prepare_packet(pp, frame_obu, false);
    check(pscan.has_sequence_header && starts_seq && no_dup &&
              inter == frame_obu,
          "unit: AV1 sequence-header OBU prepend once + pass-through");

    // AV1 Annex A.3 level selection check (720p must be 3.1, not 3.0).
    const bool levels_ok =
        av1_seq_level_for_dims(320, 240) == 0u &&
        av1_seq_level_for_dims(640, 360) == 1u &&
        av1_seq_level_for_dims(640, 480) == 4u &&
        av1_seq_level_for_dims(1280, 720) == 5u &&
        av1_seq_level_for_dims(1920, 1080) == 8u &&
        av1_seq_level_for_dims(3840, 2160) == 13u &&
        av1_seq_level_for_dims(4096, 2160) == 13u &&
        av1_seq_level_for_dims(7680, 4320) == 17u &&
        av1_seq_level_for_dims(16384, 9216) == 31u;
    check(levels_ok, "unit: AV1 Annex A.3 level table (720p=3.1, 8K=6.1)");

    // enable_restoration derived from loop_restoration_fields & color_desc=0
    // when matrix_coefficients == MC_UNSPECIFIED (2).
    VADecPictureParameterBufferAV1 pp2 = pp;
    pp2.frame_width_minus1 = 1279;
    pp2.frame_height_minus1 = 719;
    pp2.matrix_coefficients = 2;  // MC_UNSPECIFIED
    pp2.loop_restoration_fields.bits.yframe_restoration_type = 1;  // Wiener
    const std::vector<uint8_t> obu2 = av1_make_sequence_header_obu(pp2);
    size_t p2 = 1;
    uint64_t sz2 = 0;
    int sh2 = 0;
    while (p2 < obu2.size()) {
        const uint8_t b = obu2[p2++];
        sz2 |= static_cast<uint64_t>(b & 0x7fu) << sh2;
        if ((b & 0x80u) == 0) {
            break;
        }
        sh2 += 7;
    }
    BitReader br2(obu2.data() + p2, static_cast<size_t>(sz2));
    uint32_t v2 = 0;
    bool ok2 = br2.read_bits(3, &v2) && v2 == 0;   // profile
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // still
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // reduced
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // timing
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // init_delay
    ok2 = ok2 && br2.read_bits(5, &v2) && v2 == 0;  // op_cnt-1
    ok2 = ok2 && br2.read_bits(12, &v2) && v2 == 0; // op_idc
    ok2 = ok2 && br2.read_bits(5, &v2) && v2 == 5;  // level 3.1 for 1280x720
    ok2 = ok2 && br2.read_bits(4, &v2) && v2 == 10; // width_bits-1 (11 bits)
    ok2 = ok2 && br2.read_bits(4, &v2) && v2 == 9;  // height_bits-1 (10 bits)
    ok2 = ok2 && br2.read_bits(11, &v2) && v2 == 1279;
    ok2 = ok2 && br2.read_bits(10, &v2) && v2 == 719;
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // frame_id
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // 128x128
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // filter_intra
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // intra_edge
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // interintra
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // masked
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // warped
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // dual_filter
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // order_hint
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // jnt_comp
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // ref_frame_mvs
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // choose_sct
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // choose_imv
    ok2 = ok2 && br2.read_bits(3, &v2) && v2 == 6;  // oh_bits-1
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // superres
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // cdef
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // enable_restoration = 1!
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // high_bitdepth
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // mono_chrome
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // color_desc = 0 for MC_UNSPECIFIED
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // color_range
    ok2 = ok2 && br2.read_bits(2, &v2) && v2 == 0;  // csp
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // sep_uv_delta_q
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 0;  // film_grain
    ok2 = ok2 && br2.read_bits(1, &v2) && v2 == 1;  // trailing_one_bit
    check(ok2, "unit: AV1 720p level=3.1 + enable_restoration + color_desc=0");
}

void unit_test_nv12_copy() {
    using namespace u2604;
    auto fill_pattern = [](std::vector<uint8_t>& buf, uint32_t stride,
                           uint32_t slice_h, uint32_t y_off, uint32_t uv_off,
                           uint32_t h) {
        std::fill(buf.begin(), buf.end(), 0xEEu);
        for (uint32_t r = 0; r < h; ++r) {
            for (uint32_t x = 0; x < stride; ++x) {
                buf[y_off + static_cast<size_t>(r) * stride + x] =
                    static_cast<uint8_t>((r * 31u + x * 7u + 13u) & 0xffu);
            }
        }
        const uint32_t uv_h = (h + 1u) / 2u;
        const size_t base = uv_off != 0 ? uv_off : static_cast<size_t>(stride) * slice_h;
        for (uint32_t r = 0; r < uv_h; ++r) {
            for (uint32_t x = 0; x < stride; ++x) {
                buf[base + static_cast<size_t>(r) * stride + x] =
                    static_cast<uint8_t>((r * 17u + x * 11u + 97u) & 0xffu);
            }
        }
    };
    auto verify_exact = [](const std::vector<uint8_t>& src, uint32_t ss,
                           uint32_t ssh, uint32_t syoff, uint32_t suvoff,
                           const std::vector<uint8_t>& dst, uint32_t ds,
                           uint32_t dsh, uint32_t h) {
        const uint32_t row_bytes = std::min(ss, ds);
        const size_t s_uv = suvoff != 0 ? suvoff : static_cast<size_t>(ss) * ssh;
        const size_t d_uv = static_cast<size_t>(ds) * dsh;
        for (uint32_t r = 0; r < h; ++r) {
            if (std::memcmp(src.data() + syoff + static_cast<size_t>(r) * ss,
                            dst.data() + static_cast<size_t>(r) * ds,
                            row_bytes) != 0) {
                return false;
            }
        }
        const uint32_t uv_h = (h + 1u) / 2u;
        for (uint32_t r = 0; r < uv_h; ++r) {
            if (std::memcmp(src.data() + s_uv + static_cast<size_t>(r) * ss,
                            dst.data() + d_uv + static_cast<size_t>(r) * ds,
                            row_bytes) != 0) {
                return false;
            }
        }
        return true;
    };

    // 1. Coalesced full-frame fast path (matching stride & slice_h).
    {
        const uint32_t stride = 1920, sh = 1088, h = 1080;
        const size_t sz = static_cast<size_t>(stride) * sh * 3 / 2;
        std::vector<uint8_t> src(sz), dst(sz, 0);
        fill_pattern(src, stride, sh, 0, stride * sh, sh);
        Nv12CopyParams p{src.data(), sz, h, stride, sh, 0, stride * sh,
                         dst.data(), sz, stride, sh};
        const Nv12CopyPath path = copy_nv12_planes(p);
        check(path == Nv12CopyPath::CoalescedFull &&
                  verify_exact(src, stride, sh, 0, stride * sh, dst, stride, sh, sh),
              "unit: nv12_copy coalesced full-frame 1920x1088 pixel-exact");
    }

    // 2. Coalesced per-plane path (matching stride, different slice_h + crop).
    {
        const uint32_t stride = 1280, ssh = 736, dsh = 720, h = 720;
        const uint32_t y_off = stride * 4;
        const uint32_t uv_off = y_off + stride * ssh;
        const size_t ssz = uv_off + static_cast<size_t>(stride) * (ssh / 2);
        const size_t dsz = static_cast<size_t>(stride) * dsh * 3 / 2;
        std::vector<uint8_t> src(ssz), dst(dsz, 0);
        fill_pattern(src, stride, ssh, y_off, uv_off, h);
        Nv12CopyParams p{src.data(), ssz, h, stride, ssh, y_off, uv_off,
                         dst.data(), dsz, stride, dsh};
        const Nv12CopyPath path = copy_nv12_planes(p);
        check(path == Nv12CopyPath::CoalescedPlanes &&
                  verify_exact(src, stride, ssh, y_off, uv_off, dst, stride, dsh, h),
              "unit: nv12_copy coalesced planes mismatched slice_h + y_offset");
    }

    // 3. Unaligned / mismatched stride row-by-row copy.
    {
        const uint32_t ss = 1300, ds = 1280, ssh = 720, dsh = 720, h = 719;
        const size_t ssz = static_cast<size_t>(ss) * ssh * 3 / 2;
        const size_t dsz = static_cast<size_t>(ds) * dsh * 3 / 2;
        std::vector<uint8_t> src(ssz), dst(dsz, 0);
        fill_pattern(src, ss, ssh, 0, ss * ssh, h);
        Nv12CopyParams p{src.data(), ssz, h, ss, ssh, 0, 0,
                         dst.data(), dsz, ds, dsh};
        const Nv12CopyPath path = copy_nv12_planes(p);
        check(path == Nv12CopyPath::RowByRow &&
                  verify_exact(src, ss, ssh, 0, 0, dst, ds, dsh, h),
              "unit: nv12_copy mismatched stride + odd-height UV pixel-exact");
    }

    // 4. Bounds check rejects truncated destination.
    {
        const uint32_t stride = 640, sh = 480;
        const size_t ssz = static_cast<size_t>(stride) * sh * 3 / 2;
        std::vector<uint8_t> src(ssz, 0x42), dst(ssz - 16, 0);
        Nv12CopyParams p{src.data(), ssz, sh, stride, sh, 0, 0,
                         dst.data(), dst.size(), stride, sh};
        check(copy_nv12_planes(p) == Nv12CopyPath::Failed,
              "unit: nv12_copy rejects truncated destination buffer");
    }

    // 5. Microbenchmark: 100x 1080p full-frame copies (informational).
    {
        const uint32_t stride = 1920, sh = 1088;
        const size_t sz = static_cast<size_t>(stride) * sh * 3 / 2;
        std::vector<uint8_t> src(sz, 0x5A), dst(sz, 0);
        Nv12CopyParams p{src.data(), sz, 1080, stride, sh, 0, stride * sh,
                         dst.data(), sz, stride, sh};
        constexpr int kIters = 100;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kIters; ++i) {
            (void)copy_nv12_planes(p);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double gbps =
            (static_cast<double>(sz) * kIters / (1024.0 * 1024.0 * 1024.0)) /
            (ms / 1000.0);
        std::printf("INFO: nv12_copy 1080p %dx total=%.2fms (%.2f GiB/s)\n",
                    kIters, ms, gbps);
    }
}

void unit_test_p010_proto() {
    const bool ok =
        VDEC_FOURCC_P010 == VDEC_FOURCC('P', '0', '1', '0') &&
        VDEC_FRAME_10BIT == (1u << 2) &&
        VDEC_OPEN_FLAG_LOW_LATENCY == (1u << 0) &&
        VDEC_OPEN_FLAG_10BIT == (1u << 1) &&
        sizeof(struct u2604_vdec_frame_payload) == 56 &&
        VDEC_PROTO_VERSION == 1u;
    check(ok, "unit: P010 proto constants additive + zero ABI change");

    // HEVC Main 10 SPS synthesis: general_profile_idc=2, compat[2]=1,
    // bit_depth_luma_minus8=2, bit_depth_chroma_minus8=2.
    {
        using namespace u2604;
        VAPictureParameterBufferHEVC pp;
        std::memset(&pp, 0, sizeof(pp));
        pp.pic_width_in_luma_samples = 1920;
        pp.pic_height_in_luma_samples = 1080;
        pp.pic_fields.bits.chroma_format_idc = 1;
        pp.bit_depth_luma_minus8 = 2;
        pp.bit_depth_chroma_minus8 = 2;
        pp.log2_max_pic_order_cnt_lsb_minus4 = 4;
        pp.sps_max_dec_pic_buffering_minus1 = 4;
        const std::vector<uint8_t> sps_rbsp = hevc_make_sps_rbsp(pp, nullptr);
        BitReader br(sps_rbsp.data(), sps_rbsp.size());
        uint32_t v = 0;
        bool sps_ok = br.read_bits(4, &v) && v == 0;   // vps_id
        sps_ok = sps_ok && br.read_bits(3, &v) && v == 0;  // max_sub_layers_m1
        sps_ok = sps_ok && br.read_bits(1, &v) && v == 1;  // temporal_id_nesting
        sps_ok = sps_ok && br.read_bits(2, &v) && v == 0;  // profile_space
        sps_ok = sps_ok && br.read_bits(1, &v) && v == 0;  // tier_flag
        sps_ok = sps_ok && br.read_bits(5, &v) && v == 2;  // general_profile_idc = Main 10
        uint32_t compat_mask = 0;
        for (int j = 0; j < 32; ++j) {
            uint32_t c = 0;
            sps_ok = sps_ok && br.read_bits(1, &c);
            if (c) {
                compat_mask |= (1u << (31 - j));
            }
        }
        // compat flag index 2 (MSB-first bit 29) must be set, index 1 clear.
        sps_ok = sps_ok && ((compat_mask & (1u << 29)) != 0u) &&
                 ((compat_mask & (1u << 30)) == 0u);
        for (int i = 0; i < 48; ++i) {
            sps_ok = sps_ok && br.read_bits(1, &v);
        }
        sps_ok = sps_ok && br.read_bits(8, &v) && v == 120u;  // level 4.0 for 1080p
        uint32_t sps_id = 99, chroma = 99, w = 0, h = 0, cw = 99;
        uint32_t bd_l = 99, bd_c = 99;
        sps_ok = sps_ok && br.read_ue(&sps_id) && sps_id == 0;
        sps_ok = sps_ok && br.read_ue(&chroma) && chroma == 1;
        sps_ok = sps_ok && br.read_ue(&w) && w == 1920;
        sps_ok = sps_ok && br.read_ue(&h) && h == 1080;
        sps_ok = sps_ok && br.read_bits(1, &cw) && cw == 0;
        sps_ok = sps_ok && br.read_ue(&bd_l) && bd_l == 2;
        sps_ok = sps_ok && br.read_ue(&bd_c) && bd_c == 2;
        check(sps_ok, "unit: HEVC Main 10 SPS profile_idc=2 + bit_depth=10");
    }

    // P010 16-bit LE copy pixel-exactness (byte stride = width * 2).
    {
        using namespace u2604;
        const uint32_t w = 320, h = 180;
        const uint32_t stride = w * 2u;  // 2 bytes/pixel
        const size_t y_bytes = static_cast<size_t>(stride) * h;
        const size_t uv_bytes = static_cast<size_t>(stride) * (h / 2u);
        const size_t total = y_bytes + uv_bytes;
        std::vector<uint8_t> src(total), dst(total, 0);
        for (size_t i = 0; i < total; i += 2) {
            const uint16_t s = static_cast<uint16_t>(((i * 13u) & 0x3ffu) << 6);
            src[i] = static_cast<uint8_t>(s & 0xffu);
            src[i + 1] = static_cast<uint8_t>(s >> 8);
        }
        Nv12CopyParams p{src.data(), total, h, stride, h, 0,
                         static_cast<uint32_t>(y_bytes), dst.data(), total,
                         stride, h};
        const Nv12CopyPath path = copy_p010_planes(p);
        check(path == Nv12CopyPath::CoalescedFull &&
                  std::memcmp(src.data(), dst.data(), total) == 0,
              "unit: copy_p010_planes 320x180 16-bit LE pixel-exact");
    }
}


// ---------------------------------------------------------------------------
// Minimal fake u2604-vdecd server for stateful-pipeline idle-EOS testing
// ---------------------------------------------------------------------------

class FakeVdecServer {
public:
    explicit FakeVdecServer(std::string path) : path_(std::move(path)) {}
    ~FakeVdecServer() { stop(); }

    bool start() {
        (void)unlink(path_.c_str());
        listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) {
            return false;
        }
        struct sockaddr_un addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        if (path_.size() >= sizeof(addr.sun_path)) {
            stop();
            return false;
        }
        std::memcpy(addr.sun_path, path_.c_str(), path_.size() + 1);
        if (bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr),
                 sizeof(addr)) != 0 ||
            listen(listen_fd_, 4) != 0) {
            stop();
            return false;
        }
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop() {
        stop_.store(true);
        {
            std::lock_guard<std::mutex> lk(client_mu_);
            if (client_fd_ >= 0) {
                (void)shutdown(client_fd_, SHUT_RDWR);
            }
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (listen_fd_ >= 0) {
            close(listen_fd_);
            listen_fd_ = -1;
        }
        (void)unlink(path_.c_str());
    }

    int connections() const { return connections_.load(); }
    int eos_count() const { return eos_count_.load(); }
    int open_count() const { return open_count_.load(); }
    size_t last_open_csd_len() const { return last_open_csd_len_.load(); }

private:
    struct Held {
        bool valid = false;
        uint64_t frame_id = 0;
        int64_t pts_us = 0;
    };

    static int make_frame_fd(uint32_t w, uint32_t h, uint64_t* uv_off,
                             uint64_t* size_out) {
        const uint64_t stride = w;
        const uint64_t slice_h = h;
        const uint64_t y_bytes = stride * slice_h;
        const uint64_t uv_h = (slice_h + 1u) / 2u;
        const uint64_t size = y_bytes + stride * uv_h;
        const int fd = memfd_create("u2604-fake-frame", MFD_CLOEXEC);
        if (fd < 0) {
            return -1;
        }
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            close(fd);
            return -1;
        }
        void* map = mmap(nullptr, static_cast<size_t>(size),
                         PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (map == MAP_FAILED) {
            close(fd);
            return -1;
        }
        uint8_t* p = static_cast<uint8_t*>(map);
        for (uint64_t i = 0; i < y_bytes; ++i) {
            p[i] = static_cast<uint8_t>(1u + (i % 251u));
        }
        std::memset(p + y_bytes, 0x80, static_cast<size_t>(stride * uv_h));
        munmap(map, static_cast<size_t>(size));
        *uv_off = y_bytes;
        *size_out = size;
        return fd;
    }

    bool send_frame(int cfd, const Held& h) {
        const uint32_t w = 128;
        const uint32_t hgt = 96;
        uint64_t uv_off = 0;
        uint64_t size = 0;
        const int fd = make_frame_fd(w, hgt, &uv_off, &size);
        if (fd < 0) {
            return false;
        }
        struct u2604_vdec_frame_payload fp;
        std::memset(&fp, 0, sizeof(fp));
        fp.frame_id = h.frame_id;
        fp.pts_us = h.pts_us;
        fp.width = w;
        fp.height = hgt;
        fp.stride = w;
        fp.slice_height = hgt;
        fp.y_offset = 0;
        fp.uv_offset = static_cast<uint32_t>(uv_off);
        fp.dmabuf_size = size;
        fp.frame_flags = VDEC_FRAME_ZERO_COPY_DMABUF;
        char errbuf[128] = {0};
        const int rc = vdec_send_msg(cfd, VDEC_MSG_FRAME, &fp,
                                     static_cast<uint32_t>(sizeof(fp)), fd, 0,
                                     errbuf, sizeof(errbuf));
        close(fd);
        return rc == 0;
    }

    void handle_connection(int cfd, int conn_index) {
        Held held;
        uint64_t next_frame_id = 1;
        for (;;) {
            if (stop_.load()) {
                break;
            }
            struct u2604_vdec_msg_hdr hdr;
            std::memset(&hdr, 0, sizeof(hdr));
            void* payload = nullptr;
            uint32_t plen = 0;
            int rfd = -1;
            char errbuf[128] = {0};
            const int rc = vdec_recv_msg_alloc(cfd, &hdr, &payload, &plen, &rfd,
                                               errbuf, sizeof(errbuf));
            if (rc != 0) {
                break;
            }
            if (rfd >= 0) {
                close(rfd);
                rfd = -1;
            }
            if (hdr.type == VDEC_MSG_OPEN && payload != nullptr &&
                plen >= sizeof(struct u2604_vdec_open_payload)) {
                struct u2604_vdec_open_payload op;
                std::memcpy(&op, payload, sizeof(op));
                open_count_.fetch_add(1);
                last_open_csd_len_.store(op.csd_len);
                struct u2604_vdec_open_ok_payload ok;
                std::memset(&ok, 0, sizeof(ok));
                ok.width = op.width;
                ok.height = op.height;
                ok.stride = op.width;
                ok.slice_height = op.height;
                ok.fourcc = VDEC_FOURCC_NV12;
                ok.max_in_flight = VDEC_MAX_IN_FLIGHT;
                char e[128] = {0};
                (void)vdec_send_msg(cfd, VDEC_MSG_OPEN_OK, &ok,
                                    static_cast<uint32_t>(sizeof(ok)), -1, 0,
                                    e, sizeof(e));
            } else if (hdr.type == VDEC_MSG_PACKET && payload != nullptr &&
                       plen >= sizeof(struct u2604_vdec_packet_payload)) {
                struct u2604_vdec_packet_payload pp;
                std::memcpy(&pp, payload, sizeof(pp));
                const uint32_t data_len = plen - static_cast<uint32_t>(sizeof(pp));
                if ((pp.pkt_flags & VDEC_PKT_EOS) != 0) {
                    eos_count_.fetch_add(1);
                    if (conn_index == 1 && held.valid) {
                        (void)send_frame(cfd, held);
                        held.valid = false;
                    }
                    struct u2604_vdec_eos_payload ep;
                    std::memset(&ep, 0, sizeof(ep));
                    char e[128] = {0};
                    (void)vdec_send_msg(cfd, VDEC_MSG_EOS, &ep,
                                        static_cast<uint32_t>(sizeof(ep)), -1, 0,
                                        e, sizeof(e));
                } else if (data_len > 0) {
                    if (conn_index == 1) {
                        if (held.valid) {
                            (void)send_frame(cfd, held);
                        }
                        held.valid = true;
                        held.pts_us = static_cast<int64_t>(pp.pts_us);
                        held.frame_id = next_frame_id++;
                    } else {
                        Held f;
                        f.valid = true;
                        f.pts_us = static_cast<int64_t>(pp.pts_us);
                        f.frame_id = next_frame_id++;
                        (void)send_frame(cfd, f);
                    }
                }
            }
            vdec_free_msg(payload);
        }
    }

    void run() {
        int conn_index = 0;
        while (!stop_.load()) {
            struct pollfd pfd;
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            pfd.revents = 0;
            const int pr = poll(&pfd, 1, 20);
            if (pr <= 0 || (pfd.revents & POLLIN) == 0) {
                continue;
            }
            const int cfd = accept(listen_fd_, nullptr, nullptr);
            if (cfd < 0) {
                continue;
            }
            ++conn_index;
            connections_.store(conn_index);
            {
                std::lock_guard<std::mutex> lk(client_mu_);
                client_fd_ = cfd;
            }
            handle_connection(cfd, conn_index);
            {
                std::lock_guard<std::mutex> lk(client_mu_);
                if (client_fd_ == cfd) {
                    client_fd_ = -1;
                }
            }
            close(cfd);
        }
    }

    std::string path_;
    std::thread thread_;
    int listen_fd_ = -1;
    std::mutex client_mu_;
    int client_fd_ = -1;
    std::atomic<bool> stop_{false};
    std::atomic<int> connections_{0};
    std::atomic<int> eos_count_{0};
    std::atomic<int> open_count_{0};
    std::atomic<size_t> last_open_csd_len_{0};
};

// ---------------------------------------------------------------------------
// Integration helpers
// ---------------------------------------------------------------------------

int open_drm_fd() {
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    }
    return fd;
}

VAConfigID create_decode_config(VaApi& va, VADisplay dpy, VAProfile profile) {
    VAConfigAttrib attr;
    std::memset(&attr, 0, sizeof(attr));
    attr.type = VAConfigAttribRTFormat;
    attr.value = VA_RT_FORMAT_YUV420;
    VAConfigID cfg = VA_INVALID_ID;
    const VAStatus st =
        va.CreateConfig(dpy, profile, VAEntrypointVLD, &attr, 1, &cfg);
    check(st == VA_STATUS_SUCCESS && cfg != VA_INVALID_ID,
          "vaCreateConfig " + std::to_string(static_cast<int>(profile)));
    return cfg;
}

std::vector<VASurfaceID> create_surfaces(VaApi& va, VADisplay dpy,
                                         unsigned int width, unsigned int height,
                                         unsigned int count) {
    std::vector<VASurfaceID> surfaces(count, VA_INVALID_SURFACE);
    const VAStatus st = va.CreateSurfaces(
        dpy, VA_RT_FORMAT_YUV420, width, height, surfaces.data(), count,
        nullptr, 0);
    check(st == VA_STATUS_SUCCESS, "vaCreateSurfaces");
    return surfaces;
}

bool export_and_verify(VaApi& va, VADisplay dpy, VASurfaceID surface,
                       uint32_t flags, bool expect_separate,
                       const std::string& label) {
    VADRMPRIMESurfaceDescriptor desc;
    std::memset(&desc, 0, sizeof(desc));
    const VAStatus st = va.ExportSurfaceHandle(
        dpy, surface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, flags, &desc);
    if (st != VA_STATUS_SUCCESS) {
        std::fprintf(stderr, "export failed: %s status=%d\n", label.c_str(), st);
        return false;
    }
    bool ok = desc.fourcc == VA_FOURCC_NV12 && desc.width > 0 &&
              desc.height > 0 && desc.num_objects == 1 &&
              desc.objects[0].fd >= 0 && desc.objects[0].size > 0 &&
              desc.objects[0].drm_format_modifier == DRM_FORMAT_MOD_LINEAR;
    uint32_t y_off = 0, uv_off = 0, y_pitch = 0, uv_pitch = 0;
    if (expect_separate) {
        ok = ok && desc.num_layers == 2 &&
             desc.layers[0].drm_format == DRM_FORMAT_R8 &&
             desc.layers[0].num_planes == 1 &&
             desc.layers[1].drm_format == DRM_FORMAT_GR88 &&
             desc.layers[1].num_planes == 1;
        if (desc.num_layers >= 2) {
            y_off = desc.layers[0].offset[0];
            y_pitch = desc.layers[0].pitch[0];
            uv_off = desc.layers[1].offset[0];
            uv_pitch = desc.layers[1].pitch[0];
        }
    } else {
        ok = ok && desc.num_layers == 1 &&
             desc.layers[0].drm_format == DRM_FORMAT_NV12 &&
             desc.layers[0].num_planes == 2;
        if (desc.num_layers >= 1) {
            y_off = desc.layers[0].offset[0];
            y_pitch = desc.layers[0].pitch[0];
            uv_off = desc.layers[0].offset[1];
            uv_pitch = desc.layers[0].pitch[1];
        }
    }
    if (ok && y_pitch > 0 && uv_pitch > 0 && desc.objects[0].size > 0) {
        void* map = mmap(nullptr, desc.objects[0].size, PROT_READ, MAP_SHARED,
                         desc.objects[0].fd, 0);
        if (map == MAP_FAILED) {
            ok = false;
        } else {
            const uint8_t* base = static_cast<const uint8_t*>(map);
            size_t nonzero_y = 0;
            for (uint32_t row = 0; row < desc.height; ++row) {
                const uint64_t off =
                    static_cast<uint64_t>(y_off) + static_cast<uint64_t>(row) * y_pitch;
                if (off + desc.width > desc.objects[0].size) {
                    ok = false;
                    break;
                }
                for (uint32_t x = 0; x < desc.width; ++x) {
                    if (base[off + x] != 0) {
                        ++nonzero_y;
                    }
                }
            }
            size_t uv_marker = 0;
            const uint32_t uv_rows = (desc.height + 1u) / 2u;
            if (uv_off >= desc.objects[0].size) {
                ok = false;
            } else {
                for (uint32_t row = 0; row < uv_rows && row < 2; ++row) {
                    const uint64_t off = static_cast<uint64_t>(uv_off) +
                                         static_cast<uint64_t>(row) * uv_pitch;
                    if (off + desc.width > desc.objects[0].size) {
                        break;
                    }
                    for (uint32_t x = 0; x < desc.width; ++x) {
                        if (base[off + x] == 0x80u) {
                            ++uv_marker;
                        }
                    }
                }
            }
            ok = ok && nonzero_y > 0 && uv_marker > 0;
            munmap(map, desc.objects[0].size);
        }
    } else {
        ok = false;
    }
    if (desc.objects[0].fd >= 0) {
        close(desc.objects[0].fd);
    }
    return ok;
}

std::vector<VABufferID> create_decode_buffers(VaApi& va, VADisplay dpy,
                                              VAContextID context,
                                              const void* pp, size_t pp_size,
                                              const void* sp, size_t sp_size,
                                              const std::vector<uint8_t>& data) {
    std::vector<VABufferID> bufs(3, VA_INVALID_ID);
    VAStatus st = va.CreateBuffer(dpy, context, VAPictureParameterBufferType,
                                  static_cast<unsigned int>(pp_size), 1,
                                  const_cast<void*>(pp), &bufs[0]);
    if (st == VA_STATUS_SUCCESS) {
        st = va.CreateBuffer(dpy, context, VASliceParameterBufferType,
                             static_cast<unsigned int>(sp_size), 1,
                             const_cast<void*>(sp), &bufs[1]);
    }
    if (st == VA_STATUS_SUCCESS) {
        st = va.CreateBuffer(dpy, context, VASliceDataBufferType,
                             static_cast<unsigned int>(data.size()), 1,
                             const_cast<uint8_t*>(data.data()), &bufs[2]);
    }
    if (st != VA_STATUS_SUCCESS) {
        std::fprintf(stderr, "create_decode_buffers failed: status=%d\n", st);
    }
    return bufs;
}

void destroy_buffers(VaApi& va, VADisplay dpy, std::vector<VABufferID>& bufs) {
    for (VABufferID& id : bufs) {
        if (id != VA_INVALID_ID) {
            (void)va.DestroyBuffer(dpy, id);
            id = VA_INVALID_ID;
        }
    }
}

VAPictureParameterBufferH264 make_h264_pp() {
    VAPictureParameterBufferH264 pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.picture_width_in_mbs_minus1 = 7;
    pp.picture_height_in_mbs_minus1 = 5;
    pp.num_ref_frames = 2;
    pp.seq_fields.bits.chroma_format_idc = 1;
    pp.seq_fields.bits.frame_mbs_only_flag = 1;
    pp.seq_fields.bits.direct_8x8_inference_flag = 1;
    pp.seq_fields.bits.log2_max_frame_num_minus4 = 0;
    pp.seq_fields.bits.pic_order_cnt_type = 0;
    pp.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 0;
    pp.pic_init_qp_minus26 = -2;
    pp.chroma_qp_index_offset = 1;
    pp.second_chroma_qp_index_offset = -1;
    pp.pic_fields.bits.entropy_coding_mode_flag = 1;
    pp.pic_fields.bits.transform_8x8_mode_flag = 1;
    pp.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    pp.pic_fields.bits.reference_pic_flag = 1;
    pp.CurrPic.picture_id = 0;
    pp.CurrPic.flags = VA_PICTURE_H264_SHORT_TERM_REFERENCE;
    return pp;
}

std::vector<uint8_t> make_h264_idr_slice() {
    using namespace u2604;
    BitWriter w;
    w.write_ue(0);  // first_mb_in_slice
    w.write_ue(2);  // slice_type I
    w.write_ue(0);  // pic_parameter_set_id
    w.write_bits(0, 4);  // frame_num
    w.write_ue(0);  // idr_pic_id
    w.write_bits(0, 4);  // pic_order_cnt_lsb
    w.write_bits(0, 1);  // no_output_of_prior_pics_flag
    w.write_bits(0, 1);  // long_term_reference_flag
    w.write_se(0);  // slice_qp_delta
    w.write_ue(0);  // disable_deblocking_filter_idc
    w.rbsp_trailing_bits();
    std::vector<uint8_t> slice = {0x65};
    const std::vector<uint8_t> payload = w.finish();
    slice.insert(slice.end(), payload.begin(), payload.end());
    return slice;
}

void test_h264_e2e(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileH264High);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID, "H264 vaCreateContext");
    std::vector<VASurfaceID> surfaces = create_surfaces(va, dpy, 128, 96, 4);
    const VAPictureParameterBufferH264 pp = make_h264_pp();
    VASliceParameterBufferH264 sp;
    std::memset(&sp, 0, sizeof(sp));
    const std::vector<uint8_t> slice = make_h264_idr_slice();
    sp.slice_data_size = static_cast<uint32_t>(slice.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.first_mb_in_slice = 0;
    sp.slice_type = 2;
    std::vector<VABufferID> bufs = create_decode_buffers(
        va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), slice);
    const VAStatus bst = va.BeginPicture(dpy, ctx, surfaces[0]);
    const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                          static_cast<int>(bufs.size()));
    const VAStatus est = va.EndPicture(dpy, ctx);
    check(bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
              est == VA_STATUS_SUCCESS,
          "H264 Begin/Render/EndPicture");
    const VAStatus sst = va.SyncSurface(dpy, surfaces[0]);
    check(sst == VA_STATUS_SUCCESS, "H264 vaSyncSurface");
    VASurfaceStatus status = VASurfaceSkipped;
    const VAStatus qst = va.QuerySurfaceStatus(dpy, surfaces[0], &status);
    check(qst == VA_STATUS_SUCCESS && status == VASurfaceReady,
          "H264 vaQuerySurfaceStatus READY");

    const bool sep_ok = export_and_verify(
        va, dpy, surfaces[0],
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, true,
        "H264 export SEPARATE");
    check(sep_ok, "H264 vaExportSurfaceHandle SEPARATE_LAYERS NV12 non-zero");
    const bool comp_ok = export_and_verify(
        va, dpy, surfaces[0],
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS, false,
        "H264 export COMPOSED");
    check(comp_ok, "H264 vaExportSurfaceHandle COMPOSED_LAYERS NV12 non-zero");

    destroy_buffers(va, dpy, bufs);
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, surfaces.data(),
                             static_cast<int>(surfaces.size()));
    (void)va.DestroyConfig(dpy, cfg);
}

VAPictureParameterBufferHEVC make_hevc_pp() {
    VAPictureParameterBufferHEVC pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.pic_width_in_luma_samples = 128;
    pp.pic_height_in_luma_samples = 96;
    pp.CurrPic.picture_id = 1;
    pp.CurrPic.pic_order_cnt = 4;
    pp.ReferenceFrames[0].picture_id = 2;
    pp.ReferenceFrames[0].pic_order_cnt = 2;
    pp.ReferenceFrames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
    pp.pic_fields.bits.chroma_format_idc = 1;
    pp.pic_fields.bits.amp_enabled_flag = 1;
    pp.slice_parsing_fields.bits.sample_adaptive_offset_enabled_flag = 1;
    pp.slice_parsing_fields.bits.sps_temporal_mvp_enabled_flag = 1;
    pp.sps_max_dec_pic_buffering_minus1 = 3;
    pp.log2_min_luma_coding_block_size_minus3 = 0;
    pp.log2_diff_max_min_luma_coding_block_size = 3;
    pp.log2_min_transform_block_size_minus2 = 0;
    pp.log2_diff_max_min_transform_block_size = 3;
    pp.max_transform_hierarchy_depth_inter = 2;
    pp.max_transform_hierarchy_depth_intra = 2;
    pp.num_short_term_ref_pic_sets = 1;
    return pp;
}

std::vector<uint8_t> make_hevc_idr_slice() {
    using namespace u2604;
    BitWriter w;
    w.write_bit(1);  // first_slice_segment_in_pic_flag
    w.write_bit(0);  // no_output_of_prior_pics_flag
    w.write_ue(0);   // slice_pic_parameter_set_id
    w.write_ue(2);   // slice_type I
    w.rbsp_trailing_bits();
    std::vector<uint8_t> slice = {0x26, 0x01};
    const std::vector<uint8_t> payload = w.finish();
    slice.insert(slice.end(), payload.begin(), payload.end());
    return slice;
}

void test_hevc_e2e(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileHEVCMain);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID, "HEVC vaCreateContext");
    std::vector<VASurfaceID> surfaces = create_surfaces(va, dpy, 128, 96, 4);
    const VAPictureParameterBufferHEVC pp = make_hevc_pp();
    VASliceParameterBufferHEVC sp;
    std::memset(&sp, 0, sizeof(sp));
    const std::vector<uint8_t> slice = make_hevc_idr_slice();
    sp.slice_data_size = static_cast<uint32_t>(slice.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.slice_segment_address = 0;
    sp.LongSliceFlags.fields.slice_type = 2;
    sp.LongSliceFlags.fields.LastSliceOfPic = 1;
    std::vector<VABufferID> bufs = create_decode_buffers(
        va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), slice);
    const VAStatus bst = va.BeginPicture(dpy, ctx, surfaces[0]);
    const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                          static_cast<int>(bufs.size()));
    const VAStatus est = va.EndPicture(dpy, ctx);
    check(bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
              est == VA_STATUS_SUCCESS,
          "HEVC Begin/Render/EndPicture");
    const VAStatus sst = va.SyncSurface(dpy, surfaces[0]);
    check(sst == VA_STATUS_SUCCESS, "HEVC vaSyncSurface");

    VAImage derived;
    std::memset(&derived, 0, sizeof(derived));
    const VAStatus dst = va.DeriveImage(dpy, surfaces[0], &derived);
    check(dst == VA_STATUS_SUCCESS && derived.format.fourcc == VA_FOURCC_NV12 &&
              derived.num_planes == 2 && derived.pitches[0] == 128 &&
              derived.offsets[1] == derived.pitches[0] * 96 &&
              derived.data_size > 0,
          "HEVC vaDeriveImage NV12 metadata");
    std::vector<uint8_t> derived_bytes;
    if (dst == VA_STATUS_SUCCESS) {
        void* p = nullptr;
        const VAStatus mst = va.MapBuffer(dpy, derived.buf, &p);
        bool map_ok = mst == VA_STATUS_SUCCESS && p != nullptr;
        if (map_ok) {
            derived_bytes.assign(static_cast<uint8_t*>(p),
                                 static_cast<uint8_t*>(p) + derived.data_size);
            size_t nonzero = 0;
            size_t uv80 = 0;
            for (size_t i = 0; i < derived_bytes.size(); ++i) {
                if (derived_bytes[i] != 0) {
                    ++nonzero;
                }
                if (derived_bytes[i] == 0x80) {
                    ++uv80;
                }
            }
            map_ok = nonzero > 0 && uv80 > 0;
        }
        check(map_ok, "HEVC vaDeriveImage vaMapBuffer non-zero NV12");
        const VAStatus ust = va.UnmapBuffer(dpy, derived.buf);
        check(ust == VA_STATUS_SUCCESS, "HEVC vaUnmapBuffer derived");
        (void)va.DestroyImage(dpy, derived.image_id);
    }

    VAImageFormat fmt;
    std::memset(&fmt, 0, sizeof(fmt));
    fmt.fourcc = VA_FOURCC_NV12;
    fmt.byte_order = VA_LSB_FIRST;
    fmt.bits_per_pixel = 12;
    VAImage cpu_img;
    std::memset(&cpu_img, 0, sizeof(cpu_img));
    const VAStatus cim = va.CreateImage(dpy, &fmt, 128, 96, &cpu_img);
    check(cim == VA_STATUS_SUCCESS && cpu_img.format.fourcc == VA_FOURCC_NV12 &&
              cpu_img.num_planes == 2,
          "HEVC vaCreateImage NV12");
    if (cim == VA_STATUS_SUCCESS) {
        const VAStatus gst =
            va.GetImage(dpy, surfaces[0], 0, 0, 128, 96, cpu_img.image_id);
        check(gst == VA_STATUS_SUCCESS, "HEVC vaGetImage");
        void* p = nullptr;
        const VAStatus mst = va.MapBuffer(dpy, cpu_img.buf, &p);
        bool copy_ok = mst == VA_STATUS_SUCCESS && p != nullptr;
        if (copy_ok) {
            const size_t y_size =
                static_cast<size_t>(cpu_img.pitches[0]) * cpu_img.height;
            const uint8_t* src = static_cast<uint8_t*>(p);
            size_t nonzero = 0;
            for (size_t i = 0; i < y_size; ++i) {
                if (src[i] != 0) {
                    ++nonzero;
                }
            }
            bool equal_luma = true;
            if (!derived_bytes.empty()) {
                const size_t cmp = std::min<size_t>(y_size, derived_bytes.size());
                equal_luma = std::memcmp(derived_bytes.data(), src, cmp) == 0;
            }
            copy_ok = nonzero > 0 && equal_luma;
        }
        check(copy_ok, "HEVC vaGetImage NV12 copy matches derived data");
        (void)va.UnmapBuffer(dpy, cpu_img.buf);
        (void)va.DestroyImage(dpy, cpu_img.image_id);
    }

    destroy_buffers(va, dpy, bufs);
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, surfaces.data(),
                             static_cast<int>(surfaces.size()));
    (void)va.DestroyConfig(dpy, cfg);
}

void test_vp9_e2e(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileVP9Profile0);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID, "VP9 vaCreateContext");
    std::vector<VASurfaceID> surfaces = create_surfaces(va, dpy, 128, 96, 4);
    VADecPictureParameterBufferVP9 pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.frame_width = 128;
    pp.frame_height = 96;
    pp.pic_fields.bits.frame_type = 0;  // KEY_FRAME
    pp.pic_fields.bits.subsampling_x = 1;
    pp.pic_fields.bits.subsampling_y = 1;
    pp.pic_fields.bits.show_frame = 1;
    pp.profile = 0;
    pp.bit_depth = 8;
    VASliceParameterBufferVP9 sp;
    std::memset(&sp, 0, sizeof(sp));
    std::vector<uint8_t> data;
    for (int i = 0; i < 64; ++i) {
        data.push_back(static_cast<uint8_t>((i * 7 + 3) & 0xff));
    }
    sp.slice_data_size = static_cast<uint32_t>(data.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    std::vector<VABufferID> bufs = create_decode_buffers(
        va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), data);
    const VAStatus bst = va.BeginPicture(dpy, ctx, surfaces[0]);
    const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                          static_cast<int>(bufs.size()));
    const VAStatus est = va.EndPicture(dpy, ctx);
    check(bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
              est == VA_STATUS_SUCCESS,
          "VP9 Begin/Render/EndPicture");
    const VAStatus sst = va.SyncSurface(dpy, surfaces[0]);
    check(sst == VA_STATUS_SUCCESS, "VP9 vaSyncSurface");
    const bool exp_ok = export_and_verify(
        va, dpy, surfaces[0],
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, true,
        "VP9 export");
    check(exp_ok, "VP9 vaExportSurfaceHandle NV12 non-zero");
    destroy_buffers(va, dpy, bufs);
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, surfaces.data(),
                             static_cast<int>(surfaces.size()));
    (void)va.DestroyConfig(dpy, cfg);
}

VADecPictureParameterBufferAV1 make_av1_pp() {
    VADecPictureParameterBufferAV1 pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.profile = 0;
    pp.order_hint_bits_minus_1 = 6;
    pp.bit_depth_idx = 0;
    pp.matrix_coefficients = 1;
    pp.seq_info_fields.fields.use_128x128_superblock = 0;
    pp.seq_info_fields.fields.enable_filter_intra = 1;
    pp.seq_info_fields.fields.enable_intra_edge_filter = 1;
    pp.seq_info_fields.fields.enable_interintra_compound = 1;
    pp.seq_info_fields.fields.enable_masked_compound = 1;
    pp.seq_info_fields.fields.enable_dual_filter = 1;
    pp.seq_info_fields.fields.enable_order_hint = 1;
    pp.seq_info_fields.fields.enable_jnt_comp = 1;
    pp.seq_info_fields.fields.enable_cdef = 1;
    pp.seq_info_fields.fields.subsampling_x = 1;
    pp.seq_info_fields.fields.subsampling_y = 1;
    pp.frame_width_minus1 = 127;
    pp.frame_height_minus1 = 95;
    pp.pic_info_fields.bits.frame_type = 0;  // KEY_FRAME
    pp.pic_info_fields.bits.show_frame = 1;
    pp.pic_info_fields.bits.allow_warped_motion = 0;
    pp.pic_info_fields.bits.use_superres = 0;
    pp.current_frame = 0;
    pp.anchor_frames_list = nullptr;
    return pp;
}

void test_av1_e2e(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileAV1Profile0);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID, "AV1 vaCreateContext");
    std::vector<VASurfaceID> surfaces = create_surfaces(va, dpy, 128, 96, 4);
    const VADecPictureParameterBufferAV1 pp = make_av1_pp();
    VASliceParameterBufferAV1 sp;
    std::memset(&sp, 0, sizeof(sp));
    const std::vector<uint8_t> frame_obu =
        u2604::av1_make_obu(6, {0x11, 0x22, 0x33, 0x44, 0x55}, true);
    sp.slice_data_size = static_cast<uint32_t>(frame_obu.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.tile_row = 0;
    sp.tile_column = 0;
    std::vector<VABufferID> bufs = create_decode_buffers(
        va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), frame_obu);
    const VAStatus bst = va.BeginPicture(dpy, ctx, surfaces[0]);
    const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                          static_cast<int>(bufs.size()));
    const VAStatus est = va.EndPicture(dpy, ctx);
    check(bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
              est == VA_STATUS_SUCCESS,
          "AV1 Begin/Render/EndPicture");
    const VAStatus sst = va.SyncSurface(dpy, surfaces[0]);
    check(sst == VA_STATUS_SUCCESS, "AV1 vaSyncSurface");
    const bool exp_ok = export_and_verify(
        va, dpy, surfaces[0],
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, true,
        "AV1 export");
    check(exp_ok, "AV1 vaExportSurfaceHandle NV12 non-zero");
    destroy_buffers(va, dpy, bufs);
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, surfaces.data(),
                             static_cast<int>(surfaces.size()));
    (void)va.DestroyConfig(dpy, cfg);
}

void test_stress(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileH264High);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID,
          "stress vaCreateContext");
    const VAPictureParameterBufferH264 pp = make_h264_pp();
    const std::vector<uint8_t> slice = make_h264_idr_slice();
    VASliceParameterBufferH264 sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.slice_data_size = static_cast<uint32_t>(slice.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.first_mb_in_slice = 0;
    sp.slice_type = 2;

    // Part A: 16 surfaces, 24 pictures submitted without sync/export.
    std::vector<VASurfaceID> surfaces16 = create_surfaces(va, dpy, 128, 96, 16);
    bool submit_ok = true;
    for (int i = 0; i < 24; ++i) {
        const VASurfaceID target = surfaces16[static_cast<size_t>(i % 16)];
        std::vector<VABufferID> bufs = create_decode_buffers(
            va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), slice);
        const VAStatus bst = va.BeginPicture(dpy, ctx, target);
        const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                              static_cast<int>(bufs.size()));
        const VAStatus est = va.EndPicture(dpy, ctx);
        destroy_buffers(va, dpy, bufs);
        if (bst != VA_STATUS_SUCCESS || rst != VA_STATUS_SUCCESS ||
            est != VA_STATUS_SUCCESS) {
            submit_ok = false;
            break;
        }
    }
    check(submit_ok, "stress: 16 surfaces / 24 pictures submitted without deadlock");
    bool all16_ok = true;
    for (VASurfaceID s : surfaces16) {
        const VAStatus sst = va.SyncSurface(dpy, s);
        if (sst != VA_STATUS_SUCCESS ||
            !export_and_verify(va, dpy, s,
                               VA_EXPORT_SURFACE_READ_ONLY |
                                   VA_EXPORT_SURFACE_SEPARATE_LAYERS,
                               true, "stress16")) {
            all16_ok = false;
        }
    }
    check(all16_ok, "stress: all 16 DPB surfaces export valid non-zero NV12");
    (void)va.DestroySurfaces(dpy, surfaces16.data(),
                             static_cast<int>(surfaces16.size()));

    // Part B: 24 distinct surfaces, 24 pictures all leased before any sync.
    std::vector<VASurfaceID> surfaces24 = create_surfaces(va, dpy, 128, 96, 24);
    bool submit24_ok = true;
    for (int i = 0; i < 24; ++i) {
        std::vector<VABufferID> bufs = create_decode_buffers(
            va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), slice);
        const VAStatus bst =
            va.BeginPicture(dpy, ctx, surfaces24[static_cast<size_t>(i)]);
        const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                              static_cast<int>(bufs.size()));
        const VAStatus est = va.EndPicture(dpy, ctx);
        destroy_buffers(va, dpy, bufs);
        if (bst != VA_STATUS_SUCCESS || rst != VA_STATUS_SUCCESS ||
            est != VA_STATUS_SUCCESS) {
            submit24_ok = false;
            break;
        }
    }
    check(submit24_ok, "stress: 24 pictures submitted before releasing DPB");
    bool all24_ok = true;
    for (VASurfaceID s : surfaces24) {
        const VAStatus sst = va.SyncSurface(dpy, s);
        if (sst != VA_STATUS_SUCCESS ||
            !export_and_verify(va, dpy, s,
                               VA_EXPORT_SURFACE_READ_ONLY |
                                   VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                               false, "stress24")) {
            all24_ok = false;
        }
    }
    check(all24_ok, "stress: all 24 surfaces export valid non-zero NV12 (memfd fallback)");
    (void)va.DestroySurfaces(dpy, surfaces24.data(),
                             static_cast<int>(surfaces24.size()));
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroyConfig(dpy, cfg);
}



void test_persistent_preexport(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileH264High);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst = va.CreateContext(dpy, cfg, 1920, 1088, VA_PROGRESSIVE,
                                          nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID,
          "persistent: vaCreateContext 1920x1088");

    VASurfaceAttrib attrs[2];
    std::memset(attrs, 0, sizeof(attrs));
    attrs[0].type = VASurfaceAttribPixelFormat;
    attrs[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[0].value.type = VAGenericValueTypeInteger;
    attrs[0].value.value.i = static_cast<int32_t>(VA_FOURCC_NV12);
    attrs[1].type = VASurfaceAttribUsageHint;
    attrs[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[1].value.type = VAGenericValueTypeInteger;
    attrs[1].value.value.i =
        VA_SURFACE_ATTRIB_USAGE_HINT_DECODER | VA_SURFACE_ATTRIB_USAGE_HINT_EXPORT;
    VASurfaceID surf = VA_INVALID_SURFACE;
    const VAStatus sst = va.CreateSurfaces(
        dpy, VA_RT_FORMAT_YUV420, 1920, 1088, &surf, 1, attrs, 2);
    check(sst == VA_STATUS_SUCCESS && surf != VA_INVALID_SURFACE,
          "persistent: vaCreateSurfaces 1920x1088 with PixelFormat+UsageHint");

    // Chromium exact sequence: export DRM_PRIME_2 surface BEFORE BeginPicture.
    VADRMPRIMESurfaceDescriptor desc;
    std::memset(&desc, 0, sizeof(desc));
    const VAStatus est = va.ExportSurfaceHandle(
        dpy, surf, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &desc);
    const uint32_t pers_stride = 1920;
    const uint32_t pers_slice_h = 1088;
    const uint32_t pers_uv_off = pers_stride * pers_slice_h;
    const uint64_t pers_y_bytes = static_cast<uint64_t>(pers_stride) * pers_slice_h;
    const uint64_t pers_min_size = pers_y_bytes + pers_y_bytes / 2u;
    const bool desc_ok =
        est == VA_STATUS_SUCCESS && desc.fourcc == VA_FOURCC_NV12 &&
        desc.width == 1920 && desc.height == 1088 && desc.num_objects == 1 &&
        desc.objects[0].fd >= 0 && desc.objects[0].size >= pers_min_size &&
        desc.objects[0].drm_format_modifier == DRM_FORMAT_MOD_LINEAR &&
        desc.num_layers == 2 &&
        desc.layers[0].drm_format == DRM_FORMAT_R8 &&
        desc.layers[0].num_planes == 1 &&
        desc.layers[0].offset[0] == 0 &&
        desc.layers[0].pitch[0] == pers_stride &&
        desc.layers[1].drm_format == DRM_FORMAT_GR88 &&
        desc.layers[1].num_planes == 1 &&
        desc.layers[1].offset[0] == pers_uv_off &&
        desc.layers[1].pitch[0] == pers_stride;
    check(desc_ok,
          "persistent: pre-BeginPicture vaExportSurfaceHandle succeeds");

    VADRMPRIMESurfaceDescriptor comp;
    std::memset(&comp, 0, sizeof(comp));
    const VAStatus cest = va.ExportSurfaceHandle(
        dpy, surf, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS, &comp);
    const bool comp_ok =
        cest == VA_STATUS_SUCCESS && comp.fourcc == VA_FOURCC_NV12 &&
        comp.width == 1920 && comp.height == 1088 &&
        comp.num_objects == 1 && comp.objects[0].fd >= 0 &&
        comp.objects[0].size >= pers_min_size && comp.num_layers == 1 &&
        comp.layers[0].drm_format == DRM_FORMAT_NV12 &&
        comp.layers[0].num_planes == 2 &&
        comp.layers[0].offset[0] == 0 &&
        comp.layers[0].offset[1] == pers_uv_off &&
        comp.layers[0].pitch[0] == pers_stride &&
        comp.layers[0].pitch[1] == pers_stride;
    if (comp.objects[0].fd >= 0) {
        close(comp.objects[0].fd);
    }
    check(comp_ok,
          "persistent: pre-BeginPicture COMPOSED_LAYERS export succeeds");

    // Initial pre-export buffer must be black Y=0x10 / neutral UV=0x80.
    bool init_ok = false;
    if (desc.objects[0].fd >= 0 && desc.objects[0].size > 0) {
        void* map = mmap(nullptr, desc.objects[0].size, PROT_READ, MAP_SHARED,
                         desc.objects[0].fd, 0);
        if (map != MAP_FAILED) {
            const uint8_t* p = static_cast<const uint8_t*>(map);
            init_ok = true;
            for (uint64_t i = 0; i < pers_y_bytes; ++i) {
                if (p[i] != 0x10u) {
                    init_ok = false;
                    break;
                }
            }
            for (uint64_t i = pers_y_bytes;
                 init_ok && i < pers_min_size; ++i) {
                if (p[i] != 0x80u) {
                    init_ok = false;
                    break;
                }
            }
            munmap(map, desc.objects[0].size);
        }
    }
    check(init_ok, "persistent: pre-export buffer initialized Y=0x10 UV=0x80");

    VAPictureParameterBufferH264 pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.picture_width_in_mbs_minus1 = 119;   // 1920
    pp.picture_height_in_mbs_minus1 = 67;   // 1088
    pp.num_ref_frames = 2;
    pp.seq_fields.bits.chroma_format_idc = 1;
    pp.seq_fields.bits.frame_mbs_only_flag = 1;
    pp.seq_fields.bits.direct_8x8_inference_flag = 1;
    pp.seq_fields.bits.log2_max_frame_num_minus4 = 0;
    pp.seq_fields.bits.pic_order_cnt_type = 0;
    pp.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 0;
    pp.pic_init_qp_minus26 = -2;
    pp.chroma_qp_index_offset = 1;
    pp.second_chroma_qp_index_offset = -1;
    pp.pic_fields.bits.entropy_coding_mode_flag = 1;
    pp.pic_fields.bits.transform_8x8_mode_flag = 1;
    pp.pic_fields.bits.deblocking_filter_control_present_flag = 1;
    pp.pic_fields.bits.reference_pic_flag = 1;
    const std::vector<uint8_t> slice = make_h264_idr_slice();
    VASliceParameterBufferH264 sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.slice_data_size = static_cast<uint32_t>(slice.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.first_mb_in_slice = 0;
    sp.slice_type = 2;

    auto submit_frame = [&]() -> bool {
        std::vector<VABufferID> bufs = create_decode_buffers(
            va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), slice);
        const VAStatus b = va.BeginPicture(dpy, ctx, surf);
        const VAStatus r = va.RenderPicture(dpy, ctx, bufs.data(),
                                            static_cast<int>(bufs.size()));
        const VAStatus e = va.EndPicture(dpy, ctx);
        destroy_buffers(va, dpy, bufs);
        return b == VA_STATUS_SUCCESS && r == VA_STATUS_SUCCESS &&
               e == VA_STATUS_SUCCESS;
    };

    auto check_frame_row0 = [&](int64_t seq, std::vector<uint8_t>* row_out) -> bool {
        void* map = mmap(nullptr, desc.objects[0].size, PROT_READ, MAP_SHARED,
                         desc.objects[0].fd, 0);
        if (map == MAP_FAILED) {
            return false;
        }
        const uint8_t* p = static_cast<const uint8_t*>(map);
        bool ok = true;
        std::vector<uint8_t> row(1920);
        for (uint32_t x = 0; x < 1920; ++x) {
            const uint8_t expected = static_cast<uint8_t>(
                1u + ((0x11u + 0u + x + static_cast<uint32_t>(seq)) % 251u));
            if (p[x] != expected) {
                ok = false;
                break;
            }
            row[x] = p[x];
        }
        munmap(map, desc.objects[0].size);
        if (ok && row_out != nullptr) {
            *row_out = std::move(row);
        }
        return ok;
    };

    const bool sub1 = submit_frame();
    const VAStatus sync1 = va.SyncSurface(dpy, surf);
    std::vector<uint8_t> row1;
    const bool pix1 = check_frame_row0(1, &row1);
    check(sub1 && sync1 == VA_STATUS_SUCCESS && pix1,
          "persistent: decoded frame 1 landed in same pre-exported fd");

    const bool sub2 = submit_frame();
    const VAStatus sync2 = va.SyncSurface(dpy, surf);
    std::vector<uint8_t> row2;
    const bool pix2 = check_frame_row0(2, &row2);
    const bool updated = !row1.empty() && !row2.empty() && row1 != row2;
    check(sub2 && sync2 == VA_STATUS_SUCCESS && pix2 && updated,
          "persistent: decoded frame 2 updates same pre-exported fd");

    // vaDeriveImage / vaGetImage must read the persistent backing buffer.
    VAImage derived;
    std::memset(&derived, 0, sizeof(derived));
    const VAStatus dst = va.DeriveImage(dpy, surf, &derived);
    bool derive_ok = dst == VA_STATUS_SUCCESS &&
                     derived.format.fourcc == VA_FOURCC_NV12 &&
                     derived.width == 1920 && derived.height == 1088 &&
                     derived.num_planes == 2 &&
                     derived.pitches[0] == pers_stride &&
                     derived.pitches[1] == pers_stride &&
                     derived.offsets[1] == pers_uv_off &&
                     derived.data_size == desc.objects[0].size;
    if (derive_ok) {
        void* p = nullptr;
        if (va.MapBuffer(dpy, derived.buf, &p) == VA_STATUS_SUCCESS && p != nullptr) {
            const uint8_t* row = static_cast<const uint8_t*>(p);
            derive_ok = row1.size() == 1920 &&
                        std::equal(row2.begin(), row2.end(), row);
        } else {
            derive_ok = false;
        }
        (void)va.UnmapBuffer(dpy, derived.buf);
        (void)va.DestroyImage(dpy, derived.image_id);
    }
    check(derive_ok, "persistent: vaDeriveImage reads persistent buffer");

    VAImageFormat fmt;
    std::memset(&fmt, 0, sizeof(fmt));
    fmt.fourcc = VA_FOURCC_NV12;
    fmt.byte_order = VA_LSB_FIRST;
    fmt.bits_per_pixel = 12;
    VAImage cpu_img;
    std::memset(&cpu_img, 0, sizeof(cpu_img));
    bool get_ok = va.CreateImage(dpy, &fmt, 1920, 1088, &cpu_img) == VA_STATUS_SUCCESS;
    if (get_ok) {
        const VAStatus gst =
            va.GetImage(dpy, surf, 0, 0, 1920, 1088, cpu_img.image_id);
        void* p = nullptr;
        if (gst == VA_STATUS_SUCCESS &&
            va.MapBuffer(dpy, cpu_img.buf, &p) == VA_STATUS_SUCCESS &&
            p != nullptr) {
            const uint8_t* data = static_cast<const uint8_t*>(p);
            get_ok = row2.size() == 1920 &&
                     std::equal(row2.begin(), row2.end(),
                                data + cpu_img.offsets[0]);
        } else {
            get_ok = false;
        }
        (void)va.UnmapBuffer(dpy, cpu_img.buf);
        (void)va.DestroyImage(dpy, cpu_img.image_id);
    }
    check(get_ok, "persistent: vaGetImage reads persistent buffer");

    if (desc.objects[0].fd >= 0) {
        close(desc.objects[0].fd);
        desc.objects[0].fd = -1;
    }
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, &surf, 1);
    (void)va.DestroyConfig(dpy, cfg);
}

void test_sync_eos_recovery(VaApi& va, VADisplay dpy) {
    char sockpath[160];
    std::snprintf(sockpath, sizeof(sockpath), "/tmp/u2604-phase2-eos-%d.sock",
                  static_cast<int>(getpid()));
    FakeVdecServer server(sockpath);
    check(server.start(), "EOS test: fake stateful decoder socket started");

    const char* old_sock = std::getenv("U2604_VDEC_SOCKET");
    const bool had_old_sock = old_sock != nullptr;
    const std::string old_sock_val = old_sock != nullptr ? old_sock : "";
    setenv("U2604_VDEC_SOCKET", sockpath, 1);

    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileH264High);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst = va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE,
                                          nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID,
          "EOS test: vaCreateContext with fake decoder");
    std::vector<VASurfaceID> surfaces = create_surfaces(va, dpy, 128, 96, 3);
    const VAPictureParameterBufferH264 pp = make_h264_pp();
    const std::vector<uint8_t> slice = make_h264_idr_slice();
    VASliceParameterBufferH264 sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.slice_data_size = static_cast<uint32_t>(slice.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.first_mb_in_slice = 0;
    sp.slice_type = 2;

    auto submit = [&](size_t surface_index) -> bool {
        std::vector<VABufferID> bufs = create_decode_buffers(
            va, dpy, ctx, &pp, sizeof(pp), &sp, sizeof(sp), slice);
        const VAStatus bst = va.BeginPicture(dpy, ctx, surfaces[surface_index]);
        const VAStatus rst = va.RenderPicture(dpy, ctx, bufs.data(),
                                              static_cast<int>(bufs.size()));
        const VAStatus est = va.EndPicture(dpy, ctx);
        destroy_buffers(va, dpy, bufs);
        return bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
               est == VA_STATUS_SUCCESS;
    };

    const bool sub01 = submit(0) && submit(1);
    check(sub01, "EOS test: two pictures submitted to stateful pipeline");

    const auto t0 = std::chrono::steady_clock::now();
    const VAStatus s1 = va.SyncSurface(dpy, surfaces[0]);
    const auto elapsed1 = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
    check(s1 == VA_STATUS_SUCCESS && elapsed1 < 120 &&
              server.eos_count() == 0,
          "EOS test: active playback frame syncs without idle EOS");

    const auto t1 = std::chrono::steady_clock::now();
    const VAStatus s2 = va.SyncSurface(dpy, surfaces[1]);
    const auto elapsed2 = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t1)
                              .count();
    check(s2 == VA_STATUS_SUCCESS && elapsed2 >= 90 && elapsed2 < 2000 &&
              server.eos_count() == 1,
          "EOS test: idle vaSyncSurface triggers EOS drain (~120ms)");

    const bool drained_ok = export_and_verify(
        va, dpy, surfaces[1],
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, true,
        "EOS drained export");
    check(drained_ok, "EOS test: drained pipeline frame exports non-zero NV12");

    const bool sub2 = submit(2);
    const VAStatus s3 = va.SyncSurface(dpy, surfaces[2]);
    const bool reopened = server.connections() >= 2 &&
                          server.open_count() >= 2 &&
                          server.last_open_csd_len() > 0;
    check(sub2 && s3 == VA_STATUS_SUCCESS && reopened,
          "EOS test: post-EOS vaEndPicture reconnects with fresh OPEN+CSD");

    const bool recovered_ok = export_and_verify(
        va, dpy, surfaces[2],
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS, false,
        "EOS recovered export");
    check(recovered_ok,
          "EOS test: recovered frame exports non-zero NV12");

    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, surfaces.data(),
                             static_cast<int>(surfaces.size()));
    (void)va.DestroyConfig(dpy, cfg);
    server.stop();
    if (had_old_sock) {
        setenv("U2604_VDEC_SOCKET", old_sock_val.c_str(), 1);
    } else {
        unsetenv("U2604_VDEC_SOCKET");
    }
}

bool test_init_queries(VaApi& va, VADisplay dpy) {
    const char* vendor = va.QueryVendorString(dpy);
    check(vendor != nullptr && std::strstr(vendor, "u2604") != nullptr,
          "vaQueryVendorString contains u2604");

    const int max_profiles = va.MaxNumProfiles(dpy);
    std::vector<VAProfile> profiles(static_cast<size_t>(std::max(0, max_profiles)));
    int num_profiles = 0;
    VAStatus st = va.QueryConfigProfiles(dpy, profiles.data(), &num_profiles);
    bool profiles_ok = st == VA_STATUS_SUCCESS &&
                       max_profiles >= 6 && num_profiles == 5;
    const VAProfile expected[] = {
        VAProfileH264ConstrainedBaseline, VAProfileH264Main, VAProfileH264High,
        VAProfileHEVCMain, VAProfileVP9Profile0};
    for (VAProfile p : expected) {
        if (std::find(profiles.begin(), profiles.begin() + num_profiles, p) ==
            profiles.begin() + num_profiles) {
            profiles_ok = false;
        }
    }
    if (std::find(profiles.begin(), profiles.begin() + num_profiles,
                  VAProfileAV1Profile0) != profiles.begin() + num_profiles) {
        profiles_ok = false;
    }
    check(profiles_ok, "vaQueryConfigProfiles returns 5 default profiles (AV1 gated off)");

    VAConfigID av1_denied = VA_INVALID_ID;
    check(va.CreateConfig(dpy, VAProfileAV1Profile0, VAEntrypointVLD, nullptr,
                          0, &av1_denied) == VA_STATUS_ERROR_UNSUPPORTED_PROFILE,
          "AV1 profile rejected when U2604_VAAPI_ENABLE_AV1 unset");

    const char* venc_env = std::getenv("U2604_VENC_SOCK");
    const char* enc_kill = std::getenv("U2604_VAAPI_ENABLE_ENC");
    const bool venc_present =
        ((venc_env != nullptr && venc_env[0] != '\0') ||
         access("/opt/mb-sock/venc.sock", F_OK) == 0) &&
        !(enc_kill != nullptr && std::strcmp(enc_kill, "0") == 0);
    bool entry_ok = true;
    for (VAProfile p : expected) {
        const int max_ep = va.MaxNumEntrypoints(dpy);
        std::vector<VAEntrypoint> eps(static_cast<size_t>(std::max(0, max_ep)));
        int num_ep = 0;
        const bool can_encode =
            venc_present &&
            (p == VAProfileH264ConstrainedBaseline ||
             p == VAProfileH264Main || p == VAProfileH264High ||
             p == VAProfileHEVCMain);
        const int want_ep = can_encode ? 2 : 1;
        if (va.QueryConfigEntrypoints(dpy, p, eps.data(), &num_ep) !=
                VA_STATUS_SUCCESS ||
            num_ep != want_ep || eps[0] != VAEntrypointVLD ||
            (can_encode && eps[1] != VAEntrypointEncSlice)) {
            entry_ok = false;
        }
    }
    check(entry_ok,
          "vaQueryConfigEntrypoints returns VAEntrypointVLD (+EncSlice when "
          "venc available)");

    const int max_attr = va.MaxNumConfigAttributes(dpy);
    std::vector<VAConfigAttrib> attrs(static_cast<size_t>(std::max(0, max_attr)));
    attrs[0].type = VAConfigAttribRTFormat;
    attrs[0].value = 0;
    attrs[1].type = VAConfigAttribDecSliceMode;
    attrs[1].value = 0;
    attrs[2].type = VAConfigAttribMaxPictureWidth;
    attrs[2].value = 0;
    attrs[3].type = VAConfigAttribMaxPictureHeight;
    attrs[3].value = 0;
    st = va.GetConfigAttributes(dpy, VAProfileH264High, VAEntrypointVLD,
                                attrs.data(), 4);
    check(st == VA_STATUS_SUCCESS && attrs[0].value == VA_RT_FORMAT_YUV420 &&
              attrs[1].value == VA_DEC_SLICE_MODE_NORMAL &&
              attrs[2].value == 16384 && attrs[3].value == 16384,
          "vaGetConfigAttributes RTFormat/DecSliceMode/MaxDim");

    const int max_fmt = va.MaxNumImageFormats(dpy);
    std::vector<VAImageFormat> fmts(static_cast<size_t>(std::max(0, max_fmt)));
    int num_fmt = 0;
    st = va.QueryImageFormats(dpy, fmts.data(), &num_fmt);
    bool fmt_ok = st == VA_STATUS_SUCCESS && num_fmt == 1;
    if (fmt_ok) {
        fmt_ok = fmts[0].fourcc == VA_FOURCC_NV12 &&
                 fmts[0].byte_order == VA_LSB_FIRST &&
                 fmts[0].bits_per_pixel == 12;
    }
    check(fmt_ok, "vaQueryImageFormats returns NV12");

    // Config + query config attributes + query surface attributes.
    VAConfigAttrib cattr;
    std::memset(&cattr, 0, sizeof(cattr));
    cattr.type = VAConfigAttribRTFormat;
    cattr.value = VA_RT_FORMAT_YUV420;
    VAConfigID cfg = VA_INVALID_ID;
    st = va.CreateConfig(dpy, VAProfileHEVCMain, VAEntrypointVLD, &cattr, 1, &cfg);
    bool cfg_ok = st == VA_STATUS_SUCCESS;
    if (cfg_ok) {
        VAProfile qp = VAProfileNone;
        VAEntrypoint qe = VAEntrypointVLD;
        std::vector<VAConfigAttrib> qattrs(static_cast<size_t>(std::max(1, max_attr)));
        int qn = 0;
        st = va.QueryConfigAttributes(dpy, cfg, &qp, &qe, qattrs.data(), &qn);
        cfg_ok = st == VA_STATUS_SUCCESS && qp == VAProfileHEVCMain &&
                 qe == VAEntrypointVLD && qn >= 2;
    }
    check(cfg_ok, "vaCreateConfig/vaQueryConfigAttributes");

    unsigned int surf_attr_n = 0;
    st = va.QuerySurfaceAttributes(dpy, cfg, nullptr, &surf_attr_n);
    bool sattr_ok = st == VA_STATUS_SUCCESS && surf_attr_n >= 5;
    if (sattr_ok) {
        std::vector<VASurfaceAttrib> sattrs(surf_attr_n);
        st = va.QuerySurfaceAttributes(dpy, cfg, sattrs.data(), &surf_attr_n);
        sattr_ok = st == VA_STATUS_SUCCESS;
        bool saw_pix = false;
        bool saw_mem = false;
        for (const VASurfaceAttrib& a : sattrs) {
            if (a.type == VASurfaceAttribPixelFormat &&
                a.value.type == VAGenericValueTypeInteger &&
                a.value.value.i == static_cast<int>(VA_FOURCC_NV12)) {
                saw_pix = true;
            }
            if (a.type == VASurfaceAttribMemoryType &&
                (static_cast<uint32_t>(a.value.value.i) &
                 VA_SURFACE_ATTRIB_MEM_TYPE_VA) != 0) {
                saw_mem = true;
            }
        }
        sattr_ok = sattr_ok && saw_pix && saw_mem;
    }
    check(sattr_ok, "vaQuerySurfaceAttributes returns NV12 + VA memory type");
    (void)va.DestroyConfig(dpy, cfg);
    return true;
}

void test_hevc_main10_p010_e2e(VaApi& va, VADisplay dpy) {
    const VAConfigID cfg = create_decode_config(va, dpy, VAProfileHEVCMain10);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        va.CreateContext(dpy, cfg, 128, 96, VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID,
          "P010: HEVC Main10 vaCreateContext");
    std::vector<VASurfaceID> surfs = create_surfaces(va, dpy, 128, 96, 4);
    if (cfg == VA_INVALID_ID || ctx == VA_INVALID_ID) {
        return;
    }

    // Verify vaQuerySurfaceAttributes reports P010 for HEVC Main 10 config.
    unsigned int n_sa = 0;
    bool sa_p010 = false;
    if (va.QuerySurfaceAttributes(dpy, cfg, nullptr, &n_sa) == VA_STATUS_SUCCESS &&
        n_sa > 0) {
        std::vector<VASurfaceAttrib> sattrs(n_sa);
        if (va.QuerySurfaceAttributes(dpy, cfg, sattrs.data(), &n_sa) ==
            VA_STATUS_SUCCESS) {
            for (const auto& a : sattrs) {
                if (a.type == VASurfaceAttribPixelFormat &&
                    a.value.value.i == static_cast<int32_t>(VA_FOURCC_P010)) {
                    sa_p010 = true;
                }
            }
        }
    }
    check(sa_p010, "P010: vaQuerySurfaceAttributes reports VA_FOURCC_P010");

    // Re-create a P010 surface with VA_RT_FORMAT_YUV420_10.
    VASurfaceID p010_surf = VA_INVALID_SURFACE;
    VAStatus st = va.CreateSurfaces(dpy, VA_RT_FORMAT_YUV420_10, 128, 96,
                                    &p010_surf, 1, nullptr, 0);
    check(st == VA_STATUS_SUCCESS && p010_surf != VA_INVALID_SURFACE,
          "P010: vaCreateSurfaces VA_RT_FORMAT_YUV420_10");
    if (st != VA_STATUS_SUCCESS) {
        (void)va.DestroyContext(dpy, ctx);
        (void)va.DestroySurfaces(dpy, surfs.data(), static_cast<int>(surfs.size()));
        (void)va.DestroyConfig(dpy, cfg);
        return;
    }

    VAPictureParameterBufferHEVC pp = make_hevc_pp();
    pp.bit_depth_luma_minus8 = 2;
    pp.bit_depth_chroma_minus8 = 2;
    pp.CurrPic.picture_id = p010_surf;
    const std::vector<uint8_t> slice = make_hevc_idr_slice();
    VASliceParameterBufferHEVC sp;
    std::memset(&sp, 0, sizeof(sp));
    sp.slice_data_size = static_cast<uint32_t>(slice.size());
    sp.slice_data_offset = 0;
    sp.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    sp.slice_segment_address = 0;
    sp.LongSliceFlags.fields.slice_type = 2;
    sp.LongSliceFlags.fields.LastSliceOfPic = 1;

    st = va.BeginPicture(dpy, ctx, p010_surf);
    auto bufs = create_decode_buffers(va, dpy, ctx, &pp, sizeof(pp), &sp,
                                      sizeof(sp), slice);
    if (st == VA_STATUS_SUCCESS && bufs.size() == 3) {
        st = va.RenderPicture(dpy, ctx, bufs.data(),
                              static_cast<int>(bufs.size()));
    }
    if (st == VA_STATUS_SUCCESS) {
        st = va.EndPicture(dpy, ctx);
    }
    check(st == VA_STATUS_SUCCESS, "P010: HEVC Main10 Begin/Render/EndPicture");
    st = va.SyncSurface(dpy, p010_surf);
    check(st == VA_STATUS_SUCCESS, "P010: vaSyncSurface");

    // Verify DRM_PRIME_2 composed (DRM_FORMAT_P010) and separate (R16/GR1616).
#ifndef DRM_FORMAT_P010
#define DRM_FORMAT_P010 fourcc_code('P', '0', '1', '0')
#endif
#ifndef DRM_FORMAT_R16
#define DRM_FORMAT_R16 fourcc_code('R', '1', '6', ' ')
#endif
#ifndef DRM_FORMAT_GR1616
#define DRM_FORMAT_GR1616 fourcc_code('G', 'R', '3', '2')
#endif
    VADRMPRIMESurfaceDescriptor comp;
    std::memset(&comp, 0, sizeof(comp));
    st = va.ExportSurfaceHandle(dpy, p010_surf,
                                VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                VA_EXPORT_SURFACE_READ_ONLY |
                                    VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                                &comp);
    const bool comp_ok =
        st == VA_STATUS_SUCCESS && comp.fourcc == VA_FOURCC_P010 &&
        comp.num_layers == 1 &&
        comp.layers[0].drm_format == DRM_FORMAT_P010 &&
        comp.layers[0].pitch[0] == 256u;
    if (st == VA_STATUS_SUCCESS && comp.num_objects > 0 && comp.objects[0].fd >= 0) {
        close(comp.objects[0].fd);
    }
    check(comp_ok, "P010: vaExportSurfaceHandle COMPOSED DRM_FORMAT_P010 stride=256");

    VADRMPRIMESurfaceDescriptor sep;
    std::memset(&sep, 0, sizeof(sep));
    st = va.ExportSurfaceHandle(dpy, p010_surf,
                                VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                VA_EXPORT_SURFACE_READ_ONLY |
                                    VA_EXPORT_SURFACE_SEPARATE_LAYERS,
                                &sep);
    const bool sep_ok =
        st == VA_STATUS_SUCCESS && sep.fourcc == VA_FOURCC_P010 &&
        sep.num_layers == 2 &&
        sep.layers[0].drm_format == DRM_FORMAT_R16 &&
        sep.layers[1].drm_format == DRM_FORMAT_GR1616 &&
        sep.layers[0].pitch[0] == 256u &&
        sep.layers[1].pitch[0] == 256u;
    if (st == VA_STATUS_SUCCESS && sep.num_objects > 0 && sep.objects[0].fd >= 0) {
        close(sep.objects[0].fd);
    }
    check(sep_ok, "P010: vaExportSurfaceHandle SEPARATE R16+GR1616 stride=256");

    // Verify vaDeriveImage returns VA_FOURCC_P010 with pitch == 256.
    VAImage dimg;
    std::memset(&dimg, 0, sizeof(dimg));
    st = va.DeriveImage(dpy, p010_surf, &dimg);
    const bool dimg_ok = st == VA_STATUS_SUCCESS &&
                         dimg.format.fourcc == VA_FOURCC_P010 &&
                         dimg.pitches[0] == 256u &&
                         dimg.pitches[1] == 256u;
    check(dimg_ok, "P010: vaDeriveImage VA_FOURCC_P010 pitch=256");
    if (st == VA_STATUS_SUCCESS) {
        (void)va.DestroyImage(dpy, dimg.image_id);
    }

    // Verify vaGetImage succeeds with P010 image AND rejects NV12 mismatch.
    VAImageFormat p010_fmt;
    std::memset(&p010_fmt, 0, sizeof(p010_fmt));
    p010_fmt.fourcc = VA_FOURCC_P010;
    p010_fmt.byte_order = VA_LSB_FIRST;
    p010_fmt.bits_per_pixel = 24;
    VAImage p010_img;
    std::memset(&p010_img, 0, sizeof(p010_img));
    st = va.CreateImage(dpy, &p010_fmt, 128, 96, &p010_img);
    bool get_p010_ok = st == VA_STATUS_SUCCESS;
    if (get_p010_ok) {
        get_p010_ok = va.GetImage(dpy, p010_surf, 0, 0, 128, 96,
                                  p010_img.image_id) == VA_STATUS_SUCCESS;
        (void)va.DestroyImage(dpy, p010_img.image_id);
    }
    check(get_p010_ok, "P010: vaGetImage succeeds with matching VA_FOURCC_P010");

    VAImageFormat nv12_fmt;
    std::memset(&nv12_fmt, 0, sizeof(nv12_fmt));
    nv12_fmt.fourcc = VA_FOURCC_NV12;
    nv12_fmt.byte_order = VA_LSB_FIRST;
    nv12_fmt.bits_per_pixel = 12;
    VAImage nv12_img;
    std::memset(&nv12_img, 0, sizeof(nv12_img));
    st = va.CreateImage(dpy, &nv12_fmt, 128, 96, &nv12_img);
    bool mismatch_rejected = false;
    if (st == VA_STATUS_SUCCESS) {
        mismatch_rejected =
            va.GetImage(dpy, p010_surf, 0, 0, 128, 96, nv12_img.image_id) ==
            VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
        (void)va.DestroyImage(dpy, nv12_img.image_id);
    }
    check(mismatch_rejected,
          "P010: vaGetImage rejects mismatched NV12 image format");

    destroy_buffers(va, dpy, bufs);
    (void)va.DestroyContext(dpy, ctx);
    (void)va.DestroySurfaces(dpy, &p010_surf, 1);
    (void)va.DestroySurfaces(dpy, surfs.data(), static_cast<int>(surfs.size()));
    (void)va.DestroyConfig(dpy, cfg);
}

// ---------------------------------------------------------------------------
// T86 encode (VAEntrypointEncSlice) test helpers
// ---------------------------------------------------------------------------

struct EnvGuard {
    std::string name;
    bool had = false;
    std::string old_value;

    EnvGuard(const char* env_name, const char* new_value)
        : name(env_name) {
        const char* v = std::getenv(env_name);
        if (v != nullptr) {
            had = true;
            old_value = v;
        }
        if (new_value != nullptr) {
            setenv(env_name, new_value, 1);
        } else {
            unsetenv(env_name);
        }
    }

    ~EnvGuard() {
        if (had) {
            setenv(name.c_str(), old_value.c_str(), 1);
        } else {
            unsetenv(name.c_str());
        }
    }
};

std::vector<uint8_t> make_nv12_frame(uint32_t width, uint32_t height,
                                     uint32_t seed) {
    const size_t y_size = static_cast<size_t>(width) * height;
    const size_t uv_rows = (height + 1u) / 2u;
    std::vector<uint8_t> out(y_size + static_cast<size_t>(width) * uv_rows);
    for (uint32_t row = 0; row < height; ++row) {
        for (uint32_t col = 0; col < width; ++col) {
            out[static_cast<size_t>(row) * width + col] =
                static_cast<uint8_t>((col * 5u + row * 3u + seed * 17u +
                                      0x20u) &
                                     0xffu);
        }
    }
    uint8_t* uv = out.data() + y_size;
    for (uint32_t row = 0; row < uv_rows; ++row) {
        for (uint32_t col = 0; col < width; ++col) {
            uv[static_cast<size_t>(row) * width + col] =
                static_cast<uint8_t>(0x80u ^
                                     ((col + row * 2u + seed * 7u) & 0x3fu));
        }
    }
    return out;
}

uint64_t nv12_checksum_layout(const uint8_t* data, uint32_t width,
                              uint32_t height, uint32_t y_stride,
                              uint32_t uv_stride, uint32_t uv_offset) {
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](uint8_t b) {
        hash ^= b;
        hash *= 1099511628211ull;
    };
    for (uint32_t row = 0; row < height; ++row) {
        const uint8_t* p = data + static_cast<size_t>(row) * y_stride;
        for (uint32_t col = 0; col < width; ++col) {
            mix(p[col]);
        }
    }
    const uint32_t uv_rows = (height + 1u) / 2u;
    for (uint32_t row = 0; row < uv_rows; ++row) {
        const uint8_t* p =
            data + uv_offset + static_cast<size_t>(row) * uv_stride;
        for (uint32_t col = 0; col < width; ++col) {
            mix(p[col]);
        }
    }
    return hash;
}

std::vector<uint32_t> parse_annexb_nal_types(const uint8_t* data, size_t len,
                                             uint32_t codec) {
    std::vector<uint32_t> types;
    if (data == nullptr || len < 3) {
        return types;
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
        const size_t nal_end =
            (k + 1 < scs.size()) ? scs[k + 1].start : len;
        if (nal_end <= nal_start) {
            continue;
        }
        const uint8_t* nal = data + nal_start;
        const size_t nlen = nal_end - nal_start;
        if (codec == VENC_CODEC_AVC) {
            types.push_back(nal[0] & 0x1fu);
        } else if (nlen >= 2) {
            types.push_back((static_cast<uint32_t>(nal[0]) >> 1) & 0x3fu);
        }
    }
    return types;
}

bool has_type(const std::vector<uint32_t>& types, uint32_t t) {
    return std::find(types.begin(), types.end(), t) != types.end();
}

std::vector<uint8_t> build_fake_enc_bitstream(uint32_t codec, bool key,
                                              uint64_t pts,
                                              uint64_t checksum) {
    std::vector<uint8_t> out;
    auto add_nal = [&out](const std::vector<uint8_t>& nal) {
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        out.push_back(1);
        out.insert(out.end(), nal.begin(), nal.end());
    };
    auto append_hash = [&out](uint64_t a, uint64_t b) {
        for (int i = 0; i < 8; ++i) {
            out.push_back(
                static_cast<uint8_t>(0x20u + ((a >> (i * 8)) & 0x5fu)));
        }
        for (int i = 0; i < 8; ++i) {
            out.push_back(
                static_cast<uint8_t>(0x20u + ((b >> (i * 8)) & 0x5fu)));
        }
    };
    if (codec == VENC_CODEC_AVC) {
        if (key) {
            add_nal({0x67, 0x64, 0x00, 0x29, 0xac, 0xe8, 0x14, 0x1f, 0x90});
            add_nal({0x68, 0xce, 0x3c, 0x80});
        }
        std::vector<uint8_t> slice;
        slice.push_back(static_cast<uint8_t>(key ? 0x65 : 0x41));
        slice.push_back(0x88);
        slice.push_back(0x84);
        for (int i = 0; i < 8; ++i) {
            slice.push_back(
                static_cast<uint8_t>(0x20u + ((checksum >> (i * 8)) & 0x5fu)));
        }
        for (int i = 0; i < 8; ++i) {
            slice.push_back(
                static_cast<uint8_t>(0x20u + ((pts >> (i * 8)) & 0x5fu)));
        }
        add_nal(slice);
    } else {
        if (key) {
            add_nal({0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60});
            add_nal({0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x90});
            add_nal({0x44, 0x01, 0xc1, 0x62, 0x08, 0x8b});
        }
        std::vector<uint8_t> slice;
        slice.push_back(static_cast<uint8_t>(key ? 0x26 : 0x02));
        slice.push_back(0x01);
        slice.push_back(0x80);
        for (int i = 0; i < 8; ++i) {
            slice.push_back(
                static_cast<uint8_t>(0x20u + ((checksum >> (i * 8)) & 0x5fu)));
        }
        for (int i = 0; i < 8; ++i) {
            slice.push_back(
                static_cast<uint8_t>(0x20u + ((pts >> (i * 8)) & 0x5fu)));
        }
        add_nal(slice);
    }
    (void)append_hash;
    return out;
}

class FakeVencServer {
public:
    struct OpenInfo {
        uint32_t codec = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t fps_num = 0;
        uint32_t fps_den = 0;
        uint32_t bitrate_bps = 0;
        uint32_t rc_mode = 0;
        uint32_t qp = 0;
        uint32_t gop_size = 0;
        uint32_t profile = 0;
        uint32_t level = 0;
    };
    struct FrameInfo {
        uint64_t pts_us = 0;
        uint32_t flags = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t y_stride = 0;
        uint32_t uv_stride = 0;
        uint32_t uv_offset = 0;
        bool via_fd = false;
        uint64_t checksum = 0;
    };

    explicit FakeVencServer(std::string path) : path_(std::move(path)) {}
    ~FakeVencServer() { stop(); }

    bool start() {
        (void)unlink(path_.c_str());
        listen_fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) {
            return false;
        }
        struct sockaddr_un addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        if (path_.size() >= sizeof(addr.sun_path)) {
            stop();
            return false;
        }
        std::memcpy(addr.sun_path, path_.c_str(), path_.size() + 1);
        if (bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr),
                 sizeof(addr)) != 0 ||
            listen(listen_fd_, 8) != 0) {
            stop();
            return false;
        }
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop() {
        stop_.store(true);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (client_fd_ >= 0) {
                (void)shutdown(client_fd_, SHUT_RDWR);
            }
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (listen_fd_ >= 0) {
            close(listen_fd_);
            listen_fd_ = -1;
        }
        (void)unlink(path_.c_str());
    }

    int connections() const {
        std::lock_guard<std::mutex> lk(mu_);
        return connections_;
    }
    std::vector<OpenInfo> opens() const {
        std::lock_guard<std::mutex> lk(mu_);
        return opens_;
    }
    std::vector<FrameInfo> frames() const {
        std::lock_guard<std::mutex> lk(mu_);
        return frames_;
    }

private:
    static uint32_t align_up(uint32_t v, uint32_t a) {
        return (v + a - 1u) & ~(a - 1u);
    }

    bool send_ok(int cfd, uint32_t ack_type, uint64_t pts,
                 const OpenInfo* open) {
        struct u2604_venc_ok_payload ok;
        std::memset(&ok, 0, sizeof(ok));
        ok.ack_type = ack_type;
        ok.pts_us = pts;
        if (open != nullptr) {
            ok.width = open->width;
            ok.height = open->height;
            ok.stride = align_up(open->width, 64u);
            ok.slice_height = align_up(open->height, 16u);
            ok.fourcc = VENC_FOURCC_NV12;
        }
        char errbuf[128] = {0};
        return venc_send_msg(cfd, VENC_MSG_OK, &ok,
                             static_cast<uint32_t>(sizeof(ok)), -1, 0, errbuf,
                             sizeof(errbuf)) == 0;
    }

    bool send_error(int cfd, uint32_t code, const char* msg) {
        struct u2604_venc_error_payload ep;
        std::memset(&ep, 0, sizeof(ep));
        ep.err_code = code;
        (void)snprintf(ep.message, sizeof(ep.message), "%s", msg);
        char errbuf[128] = {0};
        return venc_send_msg(cfd, VENC_MSG_ERROR, &ep,
                             static_cast<uint32_t>(sizeof(ep)), -1, 0, errbuf,
                             sizeof(errbuf)) == 0;
    }

    void handle_connection(int cfd) {
        OpenInfo sess_open;
        bool have_open = false;
        uint32_t session_frames = 0;
        for (;;) {
            if (stop_.load()) {
                break;
            }
            struct u2604_venc_msg_hdr hdr;
            std::memset(&hdr, 0, sizeof(hdr));
            void* payload = nullptr;
            uint32_t plen = 0;
            int rfd = -1;
            char errbuf[128] = {0};
            const int rc = venc_recv_msg_alloc(cfd, &hdr, &payload, &plen,
                                               &rfd, errbuf, sizeof(errbuf));
            if (rc != 0) {
                venc_close_fd(&rfd);
                break;
            }
            bool keep = true;
            if (hdr.type == VENC_MSG_OPEN &&
                plen >= sizeof(struct u2604_venc_open_payload)) {
                venc_close_fd(&rfd);
                struct u2604_venc_open_payload op;
                std::memcpy(&op, payload, sizeof(op));
                sess_open = OpenInfo{};
                sess_open.codec = op.codec;
                sess_open.width = op.width;
                sess_open.height = op.height;
                sess_open.fps_num = op.fps_num;
                sess_open.fps_den = op.fps_den;
                sess_open.bitrate_bps = op.bitrate_bps;
                sess_open.rc_mode = op.rc_mode;
                sess_open.qp = op.qp;
                sess_open.gop_size = op.gop_size;
                sess_open.profile = op.profile;
                sess_open.level = op.level;
                have_open = true;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    opens_.push_back(sess_open);
                }
                if (!send_ok(cfd, VENC_OK_OPEN, 0, &sess_open)) {
                    keep = false;
                }
            } else if (hdr.type == VENC_MSG_ENCODE_FRAME &&
                       plen >= sizeof(struct u2604_venc_encode_frame_payload)) {
                struct u2604_venc_encode_frame_payload fp;
                std::memcpy(&fp, payload, sizeof(fp));
                FrameInfo fi;
                fi.pts_us = fp.pts_us;
                fi.flags = fp.flags;
                fi.width = fp.width;
                fi.height = fp.height;
                fi.y_stride = fp.y_stride;
                fi.uv_stride = fp.uv_stride;
                fi.uv_offset = fp.uv_offset;
                const uint64_t uv_rows = (fp.height + 1u) / 2u;
                const uint64_t uv_end =
                    static_cast<uint64_t>(fp.uv_offset) +
                    static_cast<uint64_t>(fp.uv_stride) * uv_rows;
                bool ok = false;
                if (rfd >= 0) {
                    fi.via_fd = true;
                    size_t map_len = static_cast<size_t>(fp.fd_size);
                    if (map_len == 0) {
                        struct stat st;
                        std::memset(&st, 0, sizeof(st));
                        if (fstat(rfd, &st) == 0 && st.st_size > 0) {
                            map_len = static_cast<size_t>(st.st_size);
                        }
                    }
                    if (map_len >= uv_end && uv_end > 0) {
                        void* map = mmap(nullptr, map_len, PROT_READ,
                                         MAP_SHARED, rfd, 0);
                        if (map != MAP_FAILED) {
                            fi.checksum = nv12_checksum_layout(
                                static_cast<const uint8_t*>(map), fp.width,
                                fp.height, fp.y_stride, fp.uv_stride,
                                fp.uv_offset);
                            munmap(map, map_len);
                            ok = true;
                        }
                    }
                    venc_close_fd(&rfd);
                } else if (plen >= sizeof(fp) + fp.inline_size &&
                           fp.inline_size >= uv_end && uv_end > 0) {
                    const uint8_t* data =
                        static_cast<const uint8_t*>(payload) + sizeof(fp);
                    fi.checksum = nv12_checksum_layout(
                        data, fp.width, fp.height, fp.y_stride, fp.uv_stride,
                        fp.uv_offset);
                    ok = true;
                } else {
                    venc_close_fd(&rfd);
                }
                if (!ok || !have_open) {
                    (void)send_error(cfd, VENC_ERR_BAD_REQUEST,
                                     "bad fake encode frame");
                    keep = false;
                } else {
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        frames_.push_back(fi);
                    }
                    const bool key =
                        session_frames == 0 ||
                        (fp.flags & VENC_FRAME_FLAG_FORCE_IDR) != 0 ||
                        (sess_open.gop_size > 0 &&
                         (session_frames % sess_open.gop_size) == 0);
                    const std::vector<uint8_t> bs = build_fake_enc_bitstream(
                        sess_open.codec, key, fp.pts_us, fi.checksum);
                    struct u2604_venc_bitstream_payload bp;
                    std::memset(&bp, 0, sizeof(bp));
                    bp.pts_us = fp.pts_us;
                    bp.flags = key ? (VENC_BS_FLAG_KEYFRAME |
                                      VENC_BS_FLAG_CONFIG)
                                   : 0u;
                    std::vector<uint8_t> bpayload(
                        sizeof(bp) + bs.size());
                    std::memcpy(bpayload.data(), &bp, sizeof(bp));
                    std::memcpy(bpayload.data() + sizeof(bp), bs.data(),
                                bs.size());
                    if (venc_send_msg(cfd, VENC_MSG_BITSTREAM,
                                      bpayload.data(),
                                      static_cast<uint32_t>(bpayload.size()),
                                      -1, 0, errbuf, sizeof(errbuf)) != 0 ||
                        !send_ok(cfd, VENC_OK_FRAME, fp.pts_us, nullptr)) {
                        keep = false;
                    }
                    ++session_frames;
                }
            } else if (hdr.type == VENC_MSG_FLUSH) {
                venc_close_fd(&rfd);
                if (!send_ok(cfd, VENC_OK_FLUSH, 0, nullptr) ||
                    venc_send_msg(cfd, VENC_MSG_EOS, nullptr, 0, -1, 0,
                                  errbuf, sizeof(errbuf)) != 0) {
                    keep = false;
                }
            } else if (hdr.type == VENC_MSG_CLOSE) {
                venc_close_fd(&rfd);
                (void)send_ok(cfd, VENC_OK_CLOSE, 0, nullptr);
                keep = false;
            } else {
                venc_close_fd(&rfd);
                (void)send_error(cfd, VENC_ERR_BAD_REQUEST,
                                 "unexpected fake message");
                keep = false;
            }
            venc_free_msg(payload);
            if (!keep) {
                break;
            }
        }
    }

    void run() {
        while (!stop_.load()) {
            struct pollfd pfd;
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            pfd.revents = 0;
            const int pr = poll(&pfd, 1, 20);
            if (pr <= 0 || (pfd.revents & POLLIN) == 0) {
                continue;
            }
            const int cfd = accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd < 0) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                client_fd_ = cfd;
                ++connections_;
            }
            handle_connection(cfd);
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (client_fd_ == cfd) {
                    client_fd_ = -1;
                }
            }
            close(cfd);
        }
    }

    std::string path_;
    std::thread thread_;
    mutable std::mutex mu_;
    int listen_fd_ = -1;
    int client_fd_ = -1;
    int connections_ = 0;
    std::vector<OpenInfo> opens_;
    std::vector<FrameInfo> frames_;
    std::atomic<bool> stop_{false};
};

std::vector<VASurfaceID> create_nv12_encode_surfaces(VaApi& va, VADisplay dpy,
                                                     unsigned int width,
                                                     unsigned int height,
                                                     unsigned int count) {
    VASurfaceAttrib attrs[2];
    std::memset(attrs, 0, sizeof(attrs));
    attrs[0].type = VASurfaceAttribPixelFormat;
    attrs[0].flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE;
    attrs[0].value.type = VAGenericValueTypeInteger;
    attrs[0].value.value.i = static_cast<int32_t>(VA_FOURCC_NV12);
    attrs[1].type = VASurfaceAttribMemoryType;
    attrs[1].flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE;
    attrs[1].value.type = VAGenericValueTypeInteger;
    attrs[1].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_VA |
                             VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    std::vector<VASurfaceID> surfaces(count, VA_INVALID_SURFACE);
    const VAStatus st = va.CreateSurfaces(
        dpy, VA_RT_FORMAT_YUV420, width, height, surfaces.data(), count,
        attrs, 2);
    check(st == VA_STATUS_SUCCESS,
          "encode: vaCreateSurfaces NV12 " + std::to_string(width) + "x" +
              std::to_string(height));
    return surfaces;
}

bool upload_frame_derive(VaApi& va, VADisplay dpy, VASurfaceID surface,
                         const std::vector<uint8_t>& frame, uint32_t width,
                         uint32_t height) {
    VAImage img;
    std::memset(&img, 0, sizeof(img));
    if (va.DeriveImage(dpy, surface, &img) != VA_STATUS_SUCCESS) {
        return false;
    }
    bool ok = img.format.fourcc == VA_FOURCC_NV12 && img.width == width &&
              img.height == height && img.num_planes == 2 &&
              img.pitches[0] >= width && img.pitches[1] >= width &&
              img.offsets[1] >= static_cast<uint32_t>(width * height);
    void* map = nullptr;
    if (ok &&
        (va.MapBuffer(dpy, img.buf, &map) != VA_STATUS_SUCCESS ||
         map == nullptr)) {
        ok = false;
    }
    if (ok) {
        uint8_t* base = static_cast<uint8_t*>(map);
        const size_t y_bytes = static_cast<size_t>(width) * height;
        const uint32_t uv_rows = (height + 1u) / 2u;
        const uint64_t end_y = static_cast<uint64_t>(img.offsets[0]) +
                               static_cast<uint64_t>(img.pitches[0]) * height;
        const uint64_t end_uv =
            static_cast<uint64_t>(img.offsets[1]) +
            static_cast<uint64_t>(img.pitches[1]) * uv_rows;
        if (end_y > img.data_size || end_uv > img.data_size) {
            ok = false;
        } else {
            for (uint32_t row = 0; row < height; ++row) {
                std::memcpy(base + img.offsets[0] +
                                static_cast<size_t>(row) * img.pitches[0],
                            frame.data() + static_cast<size_t>(row) * width,
                            width);
            }
            for (uint32_t row = 0; row < uv_rows; ++row) {
                std::memcpy(base + img.offsets[1] +
                                static_cast<size_t>(row) * img.pitches[1],
                            frame.data() + y_bytes +
                                static_cast<size_t>(row) * width,
                            width);
            }
        }
        (void)va.UnmapBuffer(dpy, img.buf);
    }
    (void)va.DestroyImage(dpy, img.image_id);
    return ok;
}

bool upload_frame_putimage(VaApi& va, VADisplay dpy, VASurfaceID surface,
                           const std::vector<uint8_t>& frame, uint32_t width,
                           uint32_t height) {
    VAImageFormat fmt;
    std::memset(&fmt, 0, sizeof(fmt));
    fmt.fourcc = VA_FOURCC_NV12;
    fmt.byte_order = VA_LSB_FIRST;
    fmt.bits_per_pixel = 12;
    VAImage img;
    std::memset(&img, 0, sizeof(img));
    if (va.CreateImage(dpy, &fmt, static_cast<int>(width),
                       static_cast<int>(height), &img) != VA_STATUS_SUCCESS) {
        return false;
    }
    bool ok = true;
    void* map = nullptr;
    if (va.MapBuffer(dpy, img.buf, &map) != VA_STATUS_SUCCESS ||
        map == nullptr) {
        ok = false;
    } else {
        uint8_t* base = static_cast<uint8_t*>(map);
        const size_t y_bytes = static_cast<size_t>(width) * height;
        const uint32_t uv_rows = (height + 1u) / 2u;
        for (uint32_t row = 0; row < height; ++row) {
            std::memcpy(base + img.offsets[0] +
                            static_cast<size_t>(row) * img.pitches[0],
                        frame.data() + static_cast<size_t>(row) * width,
                        width);
        }
        for (uint32_t row = 0; row < uv_rows; ++row) {
            std::memcpy(base + img.offsets[1] +
                            static_cast<size_t>(row) * img.pitches[1],
                        frame.data() + y_bytes +
                            static_cast<size_t>(row) * width,
                        width);
        }
        (void)va.UnmapBuffer(dpy, img.buf);
    }
    if (ok) {
        const VAStatus pst = va.PutImage(
            dpy, surface, img.image_id, 0, 0, width, height, 0, 0, width,
            height);
        ok = pst == VA_STATUS_SUCCESS;
    }
    (void)va.DestroyImage(dpy, img.image_id);
    return ok;
}

bool upload_frame_auto(VaApi& va, VADisplay dpy, VASurfaceID surface,
                       const std::vector<uint8_t>& frame, uint32_t width,
                       uint32_t height) {
    return upload_frame_derive(va, dpy, surface, frame, width, height);
}

VAStatus create_encode_config(VaApi& va, VADisplay dpy, VAProfile profile,
                              uint32_t rate_control, VAConfigID* cfg) {
    VAConfigAttrib attrs[2];
    std::memset(attrs, 0, sizeof(attrs));
    attrs[0].type = VAConfigAttribRTFormat;
    attrs[0].value = VA_RT_FORMAT_YUV420;
    attrs[1].type = VAConfigAttribRateControl;
    attrs[1].value = rate_control;
    return va.CreateConfig(dpy, profile, VAEntrypointEncSlice, attrs, 2, cfg);
}

VAStatus create_enc_misc_framerate(VaApi& va, VADisplay dpy, VAContextID ctx,
                                   uint32_t num, uint32_t den,
                                   VABufferID* buf) {
    std::vector<uint8_t> raw(sizeof(VAEncMiscParameterBuffer) +
                             sizeof(VAEncMiscParameterFrameRate));
    std::memset(raw.data(), 0, raw.size());
    VAEncMiscParameterBuffer misc;
    std::memset(&misc, 0, sizeof(misc));
    misc.type = VAEncMiscParameterTypeFrameRate;
    std::memcpy(raw.data(), &misc, sizeof(misc));
    VAEncMiscParameterFrameRate fr;
    std::memset(&fr, 0, sizeof(fr));
    fr.framerate = ((den & 0xffffu) << 16) | (num & 0xffffu);
    std::memcpy(raw.data() + sizeof(misc), &fr, sizeof(fr));
    return va.CreateBuffer(dpy, ctx, VAEncMiscParameterBufferType,
                           static_cast<unsigned int>(raw.size()), 1,
                           raw.data(), buf);
}

void test_encode_init_queries(VaApi& va, VADisplay dpy) {
    EnvGuard sock_guard("U2604_VENC_SOCK",
                        "/tmp/u2604-venc-query-only.sock");
    EnvGuard kill_guard("U2604_VAAPI_ENABLE_ENC", nullptr);

    const VAProfile enc_profiles[] = {
        VAProfileH264ConstrainedBaseline, VAProfileH264Main,
        VAProfileH264High, VAProfileHEVCMain};
    bool eps_ok = true;
    for (VAProfile p : enc_profiles) {
        const int max_ep = va.MaxNumEntrypoints(dpy);
        std::vector<VAEntrypoint> eps(
            static_cast<size_t>(std::max(0, max_ep)));
        int n = 0;
        if (va.QueryConfigEntrypoints(dpy, p, eps.data(), &n) !=
                VA_STATUS_SUCCESS ||
            n != 2 || eps[0] != VAEntrypointVLD ||
            eps[1] != VAEntrypointEncSlice) {
            eps_ok = false;
        }
    }
    check(eps_ok,
          "encode: vaQueryConfigEntrypoints advertises VLD+EncSlice for "
          "H264/HEVC");

    // VP9 only exposes VLD even when venc socket is available.
    {
        const int max_ep = va.MaxNumEntrypoints(dpy);
        std::vector<VAEntrypoint> eps(
            static_cast<size_t>(std::max(0, max_ep)));
        int n = 0;
        const bool vp9_ok =
            va.QueryConfigEntrypoints(dpy, VAProfileVP9Profile0, eps.data(),
                                      &n) == VA_STATUS_SUCCESS &&
            n == 1 && eps[0] == VAEntrypointVLD;
        check(vp9_ok,
              "encode: VP9 still exposes only VAEntrypointVLD");
    }

    const uint32_t attr_types[] = {
        VAConfigAttribRTFormat,      VAConfigAttribRateControl,
        VAConfigAttribEncPackedHeaders, VAConfigAttribEncMaxRefFrames,
        VAConfigAttribEncMaxSlices,  VAConfigAttribEncSliceStructure,
        VAConfigAttribMaxPictureWidth, VAConfigAttribMaxPictureHeight};
    const int n_attr_types =
        static_cast<int>(sizeof(attr_types) / sizeof(attr_types[0]));
    auto query_enc_attrs = [&](VAProfile p, std::vector<VAConfigAttrib>* out) {
        std::vector<VAConfigAttrib> attrs(
            static_cast<size_t>(n_attr_types));
        for (int i = 0; i < n_attr_types; ++i) {
            std::memset(&attrs[static_cast<size_t>(i)], 0,
                        sizeof(VAConfigAttrib));
            attrs[static_cast<size_t>(i)].type =
                static_cast<VAConfigAttribType>(attr_types[i]);
        }
        const VAStatus st = va.GetConfigAttributes(
            dpy, p, VAEntrypointEncSlice, attrs.data(), n_attr_types);
        *out = attrs;
        return st;
    };
    std::vector<VAConfigAttrib> h264_attrs;
    const VAStatus hst = query_enc_attrs(VAProfileH264High, &h264_attrs);
    const bool h264_attr_ok =
        hst == VA_STATUS_SUCCESS &&
        h264_attrs[0].value == VA_RT_FORMAT_YUV420 &&
        h264_attrs[1].value == (VA_RC_CQP | VA_RC_CBR | VA_RC_VBR) &&
        h264_attrs[2].value == VA_ENC_PACKED_HEADER_NONE &&
        h264_attrs[3].value == 1u && h264_attrs[4].value == 1u &&
        h264_attrs[5].value != VA_ATTRIB_NOT_SUPPORTED &&
        h264_attrs[5].value != 0u && h264_attrs[6].value == 8192u &&
        h264_attrs[7].value == 8192u;
    check(h264_attr_ok,
          "encode: vaGetConfigAttributes H264 EncSlice "
          "RT/RC/Packed/Refs/Slices/Struct/8192");
    std::vector<VAConfigAttrib> hevc_attrs;
    const VAStatus hest = query_enc_attrs(VAProfileHEVCMain, &hevc_attrs);
    const bool hevc_attr_ok =
        hest == VA_STATUS_SUCCESS &&
        hevc_attrs[0].value == VA_RT_FORMAT_YUV420 &&
        hevc_attrs[1].value == (VA_RC_CQP | VA_RC_CBR | VA_RC_VBR) &&
        hevc_attrs[2].value == VA_ENC_PACKED_HEADER_NONE &&
        hevc_attrs[3].value == 1u && hevc_attrs[4].value == 1u &&
        hevc_attrs[5].value != VA_ATTRIB_NOT_SUPPORTED &&
        hevc_attrs[5].value != 0u && hevc_attrs[6].value == 8192u &&
        hevc_attrs[7].value == 8192u;
    check(hevc_attr_ok,
          "encode: vaGetConfigAttributes HEVC EncSlice attributes");

    {
        VAConfigAttrib a;
        std::memset(&a, 0, sizeof(a));
        a.type = VAConfigAttribRTFormat;
        a.value = 0;
        const bool vp9_enc_ok =
            va.GetConfigAttributes(dpy, VAProfileVP9Profile0,
                                   VAEntrypointEncSlice, &a, 1) ==
            VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
        check(vp9_enc_ok,
              "encode: vaGetConfigAttributes EncSlice rejected for VP9");
    }

    // Kill switch U2604_VAAPI_ENABLE_ENC=0 hides EncSlice everywhere.
    {
        EnvGuard off_guard("U2604_VAAPI_ENABLE_ENC", "0");
        const int max_ep = va.MaxNumEntrypoints(dpy);
        std::vector<VAEntrypoint> eps(
            static_cast<size_t>(std::max(0, max_ep)));
        int n = 0;
        const bool eps_off =
            va.QueryConfigEntrypoints(dpy, VAProfileH264High, eps.data(),
                                      &n) == VA_STATUS_SUCCESS &&
            n == 1 && eps[0] == VAEntrypointVLD;
        VAConfigAttrib a;
        std::memset(&a, 0, sizeof(a));
        a.type = VAConfigAttribRTFormat;
        const bool attr_off =
            va.GetConfigAttributes(dpy, VAProfileH264High,
                                   VAEntrypointEncSlice, &a, 1) ==
            VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
        VAConfigID bad_cfg = VA_INVALID_ID;
        const bool cfg_off =
            va.CreateConfig(dpy, VAProfileH264High, VAEntrypointEncSlice,
                            nullptr, 0, &bad_cfg) ==
            VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
        check(eps_off && attr_off && cfg_off,
              "encode: U2604_VAAPI_ENABLE_ENC=0 kill-switch hides EncSlice");
    }

    VAConfigID cfg = VA_INVALID_ID;
    const VAStatus cst = create_encode_config(va, dpy, VAProfileH264High,
                                              VA_RC_CBR, &cfg);
    check(cst == VA_STATUS_SUCCESS && cfg != VA_INVALID_ID,
          "encode: vaCreateConfig H264 High EncSlice CBR");
    if (cst == VA_STATUS_SUCCESS) {
        const int max_attr = va.MaxNumConfigAttributes(dpy);
        std::vector<VAConfigAttrib> qattrs(
            static_cast<size_t>(std::max(1, max_attr)));
        VAProfile qp = VAProfileNone;
        VAEntrypoint qe = VAEntrypointVLD;
        int qn = 0;
        const VAStatus qst = va.QueryConfigAttributes(
            dpy, cfg, &qp, &qe, qattrs.data(), &qn);
        bool q_ok = qst == VA_STATUS_SUCCESS && qp == VAProfileH264High &&
                    qe == VAEntrypointEncSlice && qn >= 8;
        bool saw_rc = false;
        bool saw_slices = false;
        for (int i = 0; i < qn && q_ok; ++i) {
            if (qattrs[static_cast<size_t>(i)].type ==
                    VAConfigAttribRateControl &&
                qattrs[static_cast<size_t>(i)].value == VA_RC_CBR) {
                saw_rc = true;
            }
            if (qattrs[static_cast<size_t>(i)].type ==
                    VAConfigAttribEncMaxSlices &&
                qattrs[static_cast<size_t>(i)].value == 1u) {
                saw_slices = true;
            }
        }
        check(q_ok && saw_rc && saw_slices,
              "encode: vaQueryConfigAttributes EncSlice CBR");

        unsigned int n_sa = 0;
        bool sa_ok =
            va.QuerySurfaceAttributes(dpy, cfg, nullptr, &n_sa) ==
                VA_STATUS_SUCCESS &&
            n_sa >= 5;
        if (sa_ok) {
            std::vector<VASurfaceAttrib> sattrs(n_sa);
            if (va.QuerySurfaceAttributes(dpy, cfg, sattrs.data(), &n_sa) !=
                VA_STATUS_SUCCESS) {
                sa_ok = false;
            } else {
                bool saw_maxw = false;
                bool saw_maxh = false;
                bool saw_nv12 = false;
                for (const VASurfaceAttrib& sa : sattrs) {
                    if (sa.type == VASurfaceAttribMaxWidth &&
                        sa.value.value.i == 8192) {
                        saw_maxw = true;
                    }
                    if (sa.type == VASurfaceAttribMaxHeight &&
                        sa.value.value.i == 8192) {
                        saw_maxh = true;
                    }
                    if (sa.type == VASurfaceAttribPixelFormat &&
                        sa.value.value.i == static_cast<int>(VA_FOURCC_NV12)) {
                        saw_nv12 = true;
                    }
                }
                sa_ok = sa_ok && saw_maxw && saw_maxh && saw_nv12;
            }
        }
        check(sa_ok,
              "encode: vaQuerySurfaceAttributes encode cfg max 8192 + NV12");
        (void)va.DestroyConfig(dpy, cfg);
    }

    // Zero-attribute EncSlice config uses VBR default.
    VAConfigID hevc_cfg = VA_INVALID_ID;
    const VAStatus hcst =
        va.CreateConfig(dpy, VAProfileHEVCMain, VAEntrypointEncSlice, nullptr,
                        0, &hevc_cfg);
    check(hcst == VA_STATUS_SUCCESS && hevc_cfg != VA_INVALID_ID,
          "encode: vaCreateConfig HEVC Main EncSlice default attrs");
    if (hcst == VA_STATUS_SUCCESS) {
        (void)va.DestroyConfig(dpy, hevc_cfg);
    }

    // Invalid attribute rejection.
    {
        VAConfigAttrib bad_rt;
        std::memset(&bad_rt, 0, sizeof(bad_rt));
        bad_rt.type = VAConfigAttribRTFormat;
        bad_rt.value = 0x80000000u;
        VAConfigID id = VA_INVALID_ID;
        const bool rt_bad =
            va.CreateConfig(dpy, VAProfileH264High, VAEntrypointEncSlice,
                            &bad_rt, 1, &id) ==
            VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
        VAConfigAttrib bad_rc;
        std::memset(&bad_rc, 0, sizeof(bad_rc));
        bad_rc.type = VAConfigAttribRateControl;
        bad_rc.value = 0x80000000u;
        const bool rc_bad =
            va.CreateConfig(dpy, VAProfileH264High, VAEntrypointEncSlice,
                            &bad_rc, 1, &id) ==
            VA_STATUS_ERROR_UNSUPPORTED_FILTER;
        VAConfigAttrib bad_packed;
        std::memset(&bad_packed, 0, sizeof(bad_packed));
        bad_packed.type = VAConfigAttribEncPackedHeaders;
        bad_packed.value = VA_ENC_PACKED_HEADER_SEQUENCE;
        const bool packed_bad =
            va.CreateConfig(dpy, VAProfileH264High, VAEntrypointEncSlice,
                            &bad_packed, 1, &id) ==
            VA_STATUS_ERROR_UNSUPPORTED_FILTER;
        check(rt_bad && rc_bad && packed_bad,
              "encode: vaCreateConfig rejects unsupported RT/RC/packed attrs");
    }
}

void test_h264_encode_e2e(VaApi& va, VADisplay dpy) {
    const std::string sock = "/tmp/u2604-test-venc-h264-" +
                             std::to_string(static_cast<long>(getpid())) +
                             ".sock";
    FakeVencServer server(sock);
    const bool srv_ok = server.start();
    check(srv_ok, "encode: FakeVencServer start (H264)");
    EnvGuard sock_guard("U2604_VENC_SOCK", sock.c_str());
    EnvGuard kill_guard("U2604_VAAPI_ENABLE_ENC", nullptr);
    EnvGuard inline_guard("U2604_VENC_INLINE", nullptr);

    const uint32_t w = 320;
    const uint32_t h = 240;
    const uint32_t mbs_w = w / 16u;
    const uint32_t mbs_h = h / 16u;
    const std::vector<uint8_t> frame0 = make_nv12_frame(w, h, 1);
    const std::vector<uint8_t> frame1 = make_nv12_frame(w, h, 2);
    const uint64_t cs0 =
        nv12_checksum_layout(frame0.data(), w, h, w, w, w * h);
    const uint64_t cs1 =
        nv12_checksum_layout(frame1.data(), w, h, w, w, w * h);

    VAConfigID cfg = VA_INVALID_ID;
    VAContextID ctx = VA_INVALID_ID;
    std::vector<VASurfaceID> surfaces;
    const VAStatus cst =
        create_encode_config(va, dpy, VAProfileH264High, VA_RC_VBR, &cfg);
    check(cst == VA_STATUS_SUCCESS && cfg != VA_INVALID_ID,
          "H264 encode: vaCreateConfig EncSlice VBR");
    surfaces = create_nv12_encode_surfaces(va, dpy, w, h, 3);
    const VAStatus xst =
        va.CreateContext(dpy, cfg, static_cast<int>(w), static_cast<int>(h),
                         VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(xst == VA_STATUS_SUCCESS && ctx != VA_INVALID_ID,
          "H264 encode: vaCreateContext");
    if (cst == VA_STATUS_SUCCESS && xst == VA_STATUS_SUCCESS) {
        bool upload0 = false;
        bool upload1 = false;
        bool segment0 = false;
        bool segment1 = false;
        bool nals0 = false;
        bool nals1 = false;
        for (int f = 0; f < 2; ++f) {
            const VASurfaceID surf = surfaces[static_cast<size_t>(f)];
            const std::vector<uint8_t>& frame = f == 0 ? frame0 : frame1;
            bool up_ok = false;
            if (f == 0) {
                up_ok = upload_frame_derive(va, dpy, surf, frame, w, h);
                upload0 = up_ok;
            } else {
                up_ok = upload_frame_putimage(va, dpy, surf, frame, w, h);
                upload1 = up_ok;
            }
            VABufferID coded = VA_INVALID_ID;
            const VAStatus cb_st = va.CreateBuffer(
                dpy, ctx, VAEncCodedBufferType, w * h * 2, 1, nullptr, &coded);
            VAEncSequenceParameterBufferH264 seq;
            std::memset(&seq, 0, sizeof(seq));
            seq.seq_parameter_set_id = 0;
            seq.level_idc = 41;
            seq.intra_period = 30;
            seq.intra_idr_period = 30;
            seq.ip_period = 1;
            seq.bits_per_second = 2000000;
            seq.max_num_ref_frames = 1;
            seq.picture_width_in_mbs = static_cast<uint16_t>(mbs_w);
            seq.picture_height_in_mbs = static_cast<uint16_t>(mbs_h);
            seq.seq_fields.bits.chroma_format_idc = 1;
            seq.seq_fields.bits.frame_mbs_only_flag = 1;
            seq.seq_fields.bits.direct_8x8_inference_flag = 1;
            seq.seq_fields.bits.log2_max_frame_num_minus4 = 0;
            seq.seq_fields.bits.pic_order_cnt_type = 0;
            seq.seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 = 0;
            seq.vui_parameters_present_flag = 1;
            seq.vui_fields.bits.timing_info_present_flag = 1;
            seq.num_units_in_tick = 1;
            seq.time_scale = 60;
            VABufferID seq_buf = VA_INVALID_ID;
            const VAStatus sq_st = va.CreateBuffer(
                dpy, ctx, VAEncSequenceParameterBufferType, sizeof(seq), 1,
                &seq, &seq_buf);
            VABufferID misc_buf = VA_INVALID_ID;
            const VAStatus mi_st =
                create_enc_misc_framerate(va, dpy, ctx, 30, 1, &misc_buf);
            VAEncPictureParameterBufferH264 pic;
            std::memset(&pic, 0, sizeof(pic));
            pic.CurrPic.picture_id = surf;
            pic.CurrPic.flags = VA_PICTURE_H264_SHORT_TERM_REFERENCE;
            pic.coded_buf = coded;
            pic.pic_parameter_set_id = 0;
            pic.seq_parameter_set_id = 0;
            pic.frame_num = static_cast<uint16_t>(f);
            pic.pic_init_qp = 26;
            pic.num_ref_idx_l0_active_minus1 = 0;
            pic.num_ref_idx_l1_active_minus1 = 0;
            pic.pic_fields.bits.idr_pic_flag = f == 0 ? 1u : 0u;
            pic.pic_fields.bits.reference_pic_flag = 1;
            pic.pic_fields.bits.entropy_coding_mode_flag = 1;
            pic.pic_fields.bits.deblocking_filter_control_present_flag = 1;
            VABufferID pic_buf = VA_INVALID_ID;
            const VAStatus pi_st = va.CreateBuffer(
                dpy, ctx, VAEncPictureParameterBufferType, sizeof(pic), 1,
                &pic, &pic_buf);
            VAEncSliceParameterBufferH264 sl;
            std::memset(&sl, 0, sizeof(sl));
            sl.macroblock_address = 0;
            sl.num_macroblocks = mbs_w * mbs_h;
            sl.macroblock_info = VA_INVALID_ID;
            sl.slice_type = f == 0 ? 2u : 0u;
            sl.pic_parameter_set_id = 0;
            sl.idr_pic_id = 0;
            sl.slice_qp_delta = 0;
            sl.disable_deblocking_filter_idc = 1;
            VABufferID sl_buf = VA_INVALID_ID;
            const VAStatus sl_st = va.CreateBuffer(
                dpy, ctx, VAEncSliceParameterBufferType, sizeof(sl), 1, &sl,
                &sl_buf);
            const bool bufs_ok =
                cb_st == VA_STATUS_SUCCESS && sq_st == VA_STATUS_SUCCESS &&
                mi_st == VA_STATUS_SUCCESS && pi_st == VA_STATUS_SUCCESS &&
                sl_st == VA_STATUS_SUCCESS;
            const VAStatus bst = va.BeginPicture(dpy, ctx, surf);
            VABufferID rbufs[4] = {seq_buf, misc_buf, pic_buf, sl_buf};
            const VAStatus rst =
                bufs_ok ? va.RenderPicture(dpy, ctx, rbufs, 4)
                        : VA_STATUS_ERROR_INVALID_BUFFER;
            const VAStatus est = bufs_ok ? va.EndPicture(dpy, ctx)
                                         : VA_STATUS_ERROR_INVALID_BUFFER;
            const bool flow_ok = bufs_ok && bst == VA_STATUS_SUCCESS &&
                                 rst == VA_STATUS_SUCCESS &&
                                 est == VA_STATUS_SUCCESS;
            VACodedBufferSegment* seg = nullptr;
            bool map_ok = false;
            if (flow_ok &&
                va.SyncBuffer(dpy, coded, VA_TIMEOUT_INFINITE) ==
                    VA_STATUS_SUCCESS) {
                void* ptr = nullptr;
                if (va.MapBuffer(dpy, coded, &ptr) == VA_STATUS_SUCCESS &&
                    ptr != nullptr) {
                    seg = static_cast<VACodedBufferSegment*>(ptr);
                    map_ok = true;
                }
            }
            const bool seg_struct_ok =
                map_ok && seg != nullptr && seg->size > 0 &&
                seg->buf != nullptr && seg->next == nullptr &&
                seg->status == 0;
            if (seg_struct_ok) {
                const std::vector<uint32_t> types = parse_annexb_nal_types(
                    static_cast<const uint8_t*>(seg->buf), seg->size,
                    VENC_CODEC_AVC);
                if (f == 0) {
                    nals0 = has_type(types, 7) && has_type(types, 8) &&
                            has_type(types, 5);
                } else {
                    nals1 = has_type(types, 1) && !has_type(types, 5) &&
                            !has_type(types, 7) && !has_type(types, 8);
                }
            }
            if (f == 0) {
                segment0 = seg_struct_ok;
            } else {
                segment1 = seg_struct_ok;
            }
            if (map_ok) {
                (void)va.UnmapBuffer(dpy, coded);
            }
            if (coded != VA_INVALID_ID) {
                (void)va.DestroyBuffer(dpy, coded);
            }
            if (seq_buf != VA_INVALID_ID) {
                (void)va.DestroyBuffer(dpy, seq_buf);
            }
            if (misc_buf != VA_INVALID_ID) {
                (void)va.DestroyBuffer(dpy, misc_buf);
            }
            if (pic_buf != VA_INVALID_ID) {
                (void)va.DestroyBuffer(dpy, pic_buf);
            }
            if (sl_buf != VA_INVALID_ID) {
                (void)va.DestroyBuffer(dpy, sl_buf);
            }
        }
        check(upload0 && upload1,
              "H264 encode: hwupload via vaDeriveImage and vaPutImage");
        check(segment0 && nals0,
              "H264 encode: frame0 IDR bitstream has SPS+PPS+IDR");
        check(segment1 && nals1,
              "H264 encode: frame1 P bitstream has non-IDR slice");

        const std::vector<FakeVencServer::OpenInfo> opens = server.opens();
        const std::vector<FakeVencServer::FrameInfo> frames =
            server.frames();
        bool open_ok = opens.size() == 1 && frames.size() == 2;
        if (open_ok) {
            const auto& o = opens[0];
            open_ok = o.codec == VENC_CODEC_AVC && o.width == w &&
                      o.height == h && o.fps_num == 30 && o.fps_den == 1 &&
                      o.bitrate_bps == 2000000 &&
                      o.rc_mode == VENC_RC_VBR && o.qp == 26 &&
                      o.gop_size == 30 && o.profile == 100 && o.level == 41;
        }
        check(open_ok,
              "H264 encode: venc OPEN carries 320x240/30fps/2Mbps/VBR/gop30/"
              "High@4.1/qp26");
        const bool frame_meta_ok =
            frames.size() == 2 && frames[0].via_fd && frames[1].via_fd &&
            (frames[0].flags & VENC_FRAME_FLAG_FORCE_IDR) != 0u &&
            (frames[1].flags & VENC_FRAME_FLAG_FORCE_IDR) == 0u;
        check(frame_meta_ok,
              "H264 encode: frames sent via SCM_RIGHTS fd with FORCE_IDR on "
              "IDR only");
        const bool checksum_ok =
            frames.size() == 2 && frames[0].checksum == cs0 &&
            frames[1].checksum == cs1;
        check(checksum_ok,
              "H264 encode: uploaded NV12 checksums match (derive + "
              "vaPutImage)");
    }
    if (ctx != VA_INVALID_ID) {
        (void)va.DestroyContext(dpy, ctx);
    }
    if (!surfaces.empty()) {
        (void)va.DestroySurfaces(dpy, surfaces.data(),
                                 static_cast<int>(surfaces.size()));
    }
    if (cfg != VA_INVALID_ID) {
        (void)va.DestroyConfig(dpy, cfg);
    }

    // CQP mode + inline NV12 fallback path.
    {
        EnvGuard inline_mode("U2604_VENC_INLINE", "1");
        VAConfigID cqp_cfg = VA_INVALID_ID;
        VAContextID cqp_ctx = VA_INVALID_ID;
        const VAStatus cqp_cst = create_encode_config(
            va, dpy, VAProfileH264High, VA_RC_CQP, &cqp_cfg);
        std::vector<VASurfaceID> cqp_surfs =
            create_nv12_encode_surfaces(va, dpy, w, h, 2);
        const VAStatus cqp_xst =
            va.CreateContext(dpy, cqp_cfg, static_cast<int>(w),
                             static_cast<int>(h), VA_PROGRESSIVE, nullptr, 0,
                             &cqp_ctx);
        bool cqp_ok = cqp_cst == VA_STATUS_SUCCESS &&
                      cqp_xst == VA_STATUS_SUCCESS &&
                      cqp_ctx != VA_INVALID_ID;
        bool cqp_upload = false;
        bool cqp_seg_ok = false;
        bool cqp_nals_ok = false;
        if (cqp_ok) {
            const std::vector<uint8_t> f = make_nv12_frame(w, h, 3);
            const uint64_t csum =
                nv12_checksum_layout(f.data(), w, h, w, w, w * h);
            const VASurfaceID surf = cqp_surfs[0];
            cqp_upload = upload_frame_derive(va, dpy, surf, f, w, h);
            VABufferID coded = VA_INVALID_ID;
            (void)va.CreateBuffer(dpy, cqp_ctx, VAEncCodedBufferType,
                                  w * h * 2, 1, nullptr, &coded);
            VAEncSequenceParameterBufferH264 seq;
            std::memset(&seq, 0, sizeof(seq));
            seq.level_idc = 41;
            seq.intra_period = 30;
            seq.intra_idr_period = 30;
            seq.ip_period = 1;
            seq.bits_per_second = 2000000;
            seq.max_num_ref_frames = 1;
            seq.picture_width_in_mbs = static_cast<uint16_t>(mbs_w);
            seq.picture_height_in_mbs = static_cast<uint16_t>(mbs_h);
            seq.seq_fields.bits.chroma_format_idc = 1;
            seq.seq_fields.bits.frame_mbs_only_flag = 1;
            seq.seq_fields.bits.direct_8x8_inference_flag = 1;
            VABufferID seq_buf = VA_INVALID_ID;
            (void)va.CreateBuffer(dpy, cqp_ctx,
                                  VAEncSequenceParameterBufferType,
                                  sizeof(seq), 1, &seq, &seq_buf);
            VAEncPictureParameterBufferH264 pic;
            std::memset(&pic, 0, sizeof(pic));
            pic.CurrPic.picture_id = surf;
            pic.coded_buf = coded;
            pic.pic_init_qp = 30;
            pic.num_ref_idx_l0_active_minus1 = 0;
            pic.num_ref_idx_l1_active_minus1 = 0;
            pic.pic_fields.bits.idr_pic_flag = 1;
            pic.pic_fields.bits.reference_pic_flag = 1;
            pic.pic_fields.bits.entropy_coding_mode_flag = 1;
            pic.pic_fields.bits.deblocking_filter_control_present_flag = 1;
            VABufferID pic_buf = VA_INVALID_ID;
            (void)va.CreateBuffer(dpy, cqp_ctx,
                                  VAEncPictureParameterBufferType,
                                  sizeof(pic), 1, &pic, &pic_buf);
            VAEncSliceParameterBufferH264 sl;
            std::memset(&sl, 0, sizeof(sl));
            sl.num_macroblocks = mbs_w * mbs_h;
            sl.macroblock_info = VA_INVALID_ID;
            sl.slice_type = 2;
            sl.disable_deblocking_filter_idc = 1;
            VABufferID sl_buf = VA_INVALID_ID;
            (void)va.CreateBuffer(dpy, cqp_ctx,
                                  VAEncSliceParameterBufferType,
                                  sizeof(sl), 1, &sl, &sl_buf);
            const VAStatus bst = va.BeginPicture(dpy, cqp_ctx, surf);
            VABufferID rbufs[3] = {seq_buf, pic_buf, sl_buf};
            const VAStatus rst =
                va.RenderPicture(dpy, cqp_ctx, rbufs, 3);
            const VAStatus est = va.EndPicture(dpy, cqp_ctx);
            void* ptr = nullptr;
            if (bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
                est == VA_STATUS_SUCCESS &&
                va.SyncBuffer(dpy, coded, VA_TIMEOUT_INFINITE) ==
                    VA_STATUS_SUCCESS &&
                va.MapBuffer(dpy, coded, &ptr) == VA_STATUS_SUCCESS &&
                ptr != nullptr) {
                VACodedBufferSegment* seg =
                    static_cast<VACodedBufferSegment*>(ptr);
                cqp_seg_ok = seg->size > 0 && seg->buf != nullptr &&
                             seg->next == nullptr && seg->status == 0;
                if (cqp_seg_ok) {
                    const std::vector<uint32_t> types =
                        parse_annexb_nal_types(
                            static_cast<const uint8_t*>(seg->buf), seg->size,
                            VENC_CODEC_AVC);
                    cqp_nals_ok = has_type(types, 7) &&
                                  has_type(types, 8) &&
                                  has_type(types, 5);
                }
                (void)va.UnmapBuffer(dpy, coded);
            }
            (void)va.DestroyBuffer(dpy, coded);
            (void)va.DestroyBuffer(dpy, seq_buf);
            (void)va.DestroyBuffer(dpy, pic_buf);
            (void)va.DestroyBuffer(dpy, sl_buf);
            const std::vector<FakeVencServer::OpenInfo> opens =
                server.opens();
            const std::vector<FakeVencServer::FrameInfo> frames =
                server.frames();
            const bool cqp_meta =
                opens.size() == 2 && frames.size() == 3 &&
                opens[1].rc_mode == VENC_RC_CQP && opens[1].qp == 30 &&
                !frames[2].via_fd && frames[2].checksum == csum;
            check(cqp_meta,
                  "H264 encode: CQP (rc=1 qp=30) + inline NV12 fallback "
                  "checksum");
        }
        check(cqp_ok && cqp_upload && cqp_seg_ok && cqp_nals_ok,
              "H264 encode: CQP inline frame produces self-contained IDR");
        if (cqp_ctx != VA_INVALID_ID) {
            (void)va.DestroyContext(dpy, cqp_ctx);
        }
        if (!cqp_surfs.empty()) {
            (void)va.DestroySurfaces(dpy, cqp_surfs.data(),
                                     static_cast<int>(cqp_surfs.size()));
        }
        if (cqp_cfg != VA_INVALID_ID) {
            (void)va.DestroyConfig(dpy, cqp_cfg);
        }
    }
}

void test_hevc_encode_e2e(VaApi& va, VADisplay dpy) {
    const std::string sock = "/tmp/u2604-test-venc-hevc-" +
                             std::to_string(static_cast<long>(getpid())) +
                             ".sock";
    FakeVencServer server(sock);
    const bool srv_ok = server.start();
    check(srv_ok, "encode: FakeVencServer start (HEVC)");
    EnvGuard sock_guard("U2604_VENC_SOCK", sock.c_str());
    EnvGuard kill_guard("U2604_VAAPI_ENABLE_ENC", nullptr);
    EnvGuard inline_guard("U2604_VENC_INLINE", nullptr);

    const uint32_t w = 320;
    const uint32_t h = 240;
    const std::vector<uint8_t> frame = make_nv12_frame(w, h, 5);
    const uint64_t csum =
        nv12_checksum_layout(frame.data(), w, h, w, w, w * h);
    VAConfigID cfg = VA_INVALID_ID;
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus cst =
        create_encode_config(va, dpy, VAProfileHEVCMain, VA_RC_VBR, &cfg);
    std::vector<VASurfaceID> surfaces =
        create_nv12_encode_surfaces(va, dpy, w, h, 2);
    const VAStatus xst =
        va.CreateContext(dpy, cfg, static_cast<int>(w), static_cast<int>(h),
                         VA_PROGRESSIVE, nullptr, 0, &ctx);
    check(cst == VA_STATUS_SUCCESS && xst == VA_STATUS_SUCCESS &&
              ctx != VA_INVALID_ID,
          "HEVC encode: vaCreateConfig/vaCreateContext EncSlice");
    if (cst == VA_STATUS_SUCCESS && xst == VA_STATUS_SUCCESS) {
        bool upload_ok = false;
        bool seg_ok = false;
        bool nals_ok = false;
        const VASurfaceID surf = surfaces[0];
        upload_ok = upload_frame_derive(va, dpy, surf, frame, w, h);
        VABufferID coded = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncCodedBufferType, w * h * 2, 1,
                              nullptr, &coded);
        VAEncSequenceParameterBufferHEVC seq;
        std::memset(&seq, 0, sizeof(seq));
        seq.general_profile_idc = 1;
        seq.general_level_idc = 123;
        seq.intra_period = 30;
        seq.intra_idr_period = 30;
        seq.ip_period = 1;
        seq.bits_per_second = 1500000;
        seq.pic_width_in_luma_samples = static_cast<uint16_t>(w);
        seq.pic_height_in_luma_samples = static_cast<uint16_t>(h);
        seq.seq_fields.bits.chroma_format_idc = 1;
        seq.seq_fields.bits.low_delay_seq = 1;
        seq.log2_min_luma_coding_block_size_minus3 = 0;
        seq.log2_diff_max_min_luma_coding_block_size = 3;
        seq.log2_min_transform_block_size_minus2 = 0;
        seq.log2_diff_max_min_transform_block_size = 3;
        seq.max_transform_hierarchy_depth_inter = 2;
        seq.max_transform_hierarchy_depth_intra = 2;
        seq.vui_parameters_present_flag = 1;
        seq.vui_fields.bits.vui_timing_info_present_flag = 1;
        seq.vui_num_units_in_tick = 1;
        seq.vui_time_scale = 30;
        VABufferID seq_buf = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncSequenceParameterBufferType,
                              sizeof(seq), 1, &seq, &seq_buf);
        VABufferID misc_buf = VA_INVALID_ID;
        (void)create_enc_misc_framerate(va, dpy, ctx, 30, 1, &misc_buf);
        VAEncPictureParameterBufferHEVC pic;
        std::memset(&pic, 0, sizeof(pic));
        pic.decoded_curr_pic.picture_id = surf;
        pic.coded_buf = coded;
        pic.pic_init_qp = 30;
        pic.slice_pic_parameter_set_id = 0;
        pic.pic_fields.bits.idr_pic_flag = 1;
        pic.pic_fields.bits.coding_type = 1;
        pic.pic_fields.bits.reference_pic_flag = 1;
        VABufferID pic_buf = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncPictureParameterBufferType,
                              sizeof(pic), 1, &pic, &pic_buf);
        VAEncSliceParameterBufferHEVC sl;
        std::memset(&sl, 0, sizeof(sl));
        sl.slice_segment_address = 0;
        sl.num_ctu_in_slice = 1;
        sl.slice_type = 2;
        sl.slice_pic_parameter_set_id = 0;
        sl.slice_qp_delta = 0;
        sl.slice_fields.bits.last_slice_of_pic_flag = 1;
        VABufferID sl_buf = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncSliceParameterBufferType,
                              sizeof(sl), 1, &sl, &sl_buf);
        const VAStatus bst = va.BeginPicture(dpy, ctx, surf);
        VABufferID rbufs[4] = {seq_buf, misc_buf, pic_buf, sl_buf};
        const VAStatus rst = va.RenderPicture(dpy, ctx, rbufs, 4);
        const VAStatus est = va.EndPicture(dpy, ctx);
        void* ptr = nullptr;
        if (bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
            est == VA_STATUS_SUCCESS &&
            va.SyncBuffer(dpy, coded, VA_TIMEOUT_INFINITE) ==
                VA_STATUS_SUCCESS &&
            va.MapBuffer(dpy, coded, &ptr) == VA_STATUS_SUCCESS &&
            ptr != nullptr) {
            VACodedBufferSegment* seg =
                static_cast<VACodedBufferSegment*>(ptr);
            seg_ok = seg->size > 0 && seg->buf != nullptr &&
                     seg->next == nullptr && seg->status == 0;
            if (seg_ok) {
                const std::vector<uint32_t> types = parse_annexb_nal_types(
                    static_cast<const uint8_t*>(seg->buf), seg->size,
                    VENC_CODEC_HEVC);
                nals_ok = has_type(types, 32) && has_type(types, 33) &&
                          has_type(types, 34) && has_type(types, 19);
            }
            (void)va.UnmapBuffer(dpy, coded);
        }
        (void)va.DestroyBuffer(dpy, coded);
        (void)va.DestroyBuffer(dpy, seq_buf);
        (void)va.DestroyBuffer(dpy, misc_buf);
        (void)va.DestroyBuffer(dpy, pic_buf);
        (void)va.DestroyBuffer(dpy, sl_buf);
        check(upload_ok,
              "HEVC encode: hwupload via vaDeriveImage+vaMapBuffer");
        check(seg_ok && nals_ok,
              "HEVC encode: IDR bitstream has VPS+SPS+PPS+IDR_W_RADL");
        const std::vector<FakeVencServer::OpenInfo> opens = server.opens();
        const std::vector<FakeVencServer::FrameInfo> frames =
            server.frames();
        bool open_ok = opens.size() == 1 && frames.size() == 1;
        if (open_ok) {
            const auto& o = opens[0];
            open_ok = o.codec == VENC_CODEC_HEVC && o.width == w &&
                      o.height == h && o.fps_num == 30 && o.fps_den == 1 &&
                      o.bitrate_bps == 1500000 &&
                      o.rc_mode == VENC_RC_VBR && o.qp == 30 &&
                      o.gop_size == 30 && o.profile == 1 && o.level == 123;
        }
        check(open_ok,
              "HEVC encode: venc OPEN carries 320x240/30fps/1.5Mbps/VBR/"
              "gop30/Main@4.1/qp30");
        check(frames.size() == 1 && frames[0].via_fd &&
                  frames[0].checksum == csum &&
                  (frames[0].flags & VENC_FRAME_FLAG_FORCE_IDR) != 0u,
              "HEVC encode: fd frame checksum + FORCE_IDR match");
    }
    if (ctx != VA_INVALID_ID) {
        (void)va.DestroyContext(dpy, ctx);
    }
    if (!surfaces.empty()) {
        (void)va.DestroySurfaces(dpy, surfaces.data(),
                                 static_cast<int>(surfaces.size()));
    }
    if (cfg != VA_INVALID_ID) {
        (void)va.DestroyConfig(dpy, cfg);
    }
}

void test_encode_error_paths(VaApi& va, VADisplay dpy) {
    const std::string missing = "/tmp/u2604-venc-does-not-exist-" +
                                std::to_string(static_cast<long>(getpid())) +
                                ".sock";
    (void)unlink(missing.c_str());
    EnvGuard sock_guard("U2604_VENC_SOCK", missing.c_str());
    EnvGuard kill_guard("U2604_VAAPI_ENABLE_ENC", nullptr);

    VAConfigID cfg = VA_INVALID_ID;
    const VAStatus cst =
        create_encode_config(va, dpy, VAProfileH264High, VA_RC_VBR, &cfg);
    std::vector<VASurfaceID> surfaces =
        create_nv12_encode_surfaces(va, dpy, 320, 240, 1);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus xst =
        cst == VA_STATUS_SUCCESS
            ? va.CreateContext(dpy, cfg, 320, 240, VA_PROGRESSIVE, nullptr, 0,
                               &ctx)
            : VA_STATUS_ERROR_INVALID_CONFIG;
    check(cst == VA_STATUS_SUCCESS &&
              xst == VA_STATUS_ERROR_OPERATION_FAILED &&
              ctx == VA_INVALID_ID,
          "encode: missing venc socket fails vaCreateContext");

    VAContextID odd_ctx = VA_INVALID_ID;
    const VAStatus odd_st =
        cst == VA_STATUS_SUCCESS
            ? va.CreateContext(dpy, cfg, 321, 240, VA_PROGRESSIVE, nullptr, 0,
                               &odd_ctx)
            : VA_STATUS_ERROR_INVALID_CONFIG;
    VAContextID big_ctx = VA_INVALID_ID;
    const VAStatus big_st =
        cst == VA_STATUS_SUCCESS
            ? va.CreateContext(dpy, cfg, 8194, 240, VA_PROGRESSIVE, nullptr,
                               0, &big_ctx)
            : VA_STATUS_ERROR_INVALID_CONFIG;
    check(odd_st == VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED &&
              big_st == VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED,
          "encode: odd width and >8192 width rejected");
    if (!surfaces.empty()) {
        (void)va.DestroySurfaces(dpy, surfaces.data(),
                                 static_cast<int>(surfaces.size()));
    }
    if (cfg != VA_INVALID_ID) {
        (void)va.DestroyConfig(dpy, cfg);
    }
}

void test_encode_external_daemon(VaApi& va, VADisplay dpy) {
    const char* orig = std::getenv("U2604_VENC_SOCK");
    if (orig == nullptr || orig[0] == '\0') {
        return;  // standalone run without external mock daemon
    }
    const uint32_t w = 320;
    const uint32_t h = 240;
    const std::vector<uint8_t> frame = make_nv12_frame(w, h, 9);
    VAConfigID cfg = VA_INVALID_ID;
    const VAStatus cst =
        create_encode_config(va, dpy, VAProfileH264High, VA_RC_CBR, &cfg);
    std::vector<VASurfaceID> surfaces =
        create_nv12_encode_surfaces(va, dpy, w, h, 2);
    VAContextID ctx = VA_INVALID_ID;
    const VAStatus xst =
        va.CreateContext(dpy, cfg, static_cast<int>(w), static_cast<int>(h),
                         VA_PROGRESSIVE, nullptr, 0, &ctx);
    bool ok = cst == VA_STATUS_SUCCESS && xst == VA_STATUS_SUCCESS &&
              ctx != VA_INVALID_ID;
    bool nals_ok = false;
    if (ok) {
        const VASurfaceID surf = surfaces[0];
        ok = upload_frame_auto(va, dpy, surf, frame, w, h);
        VABufferID coded = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncCodedBufferType, w * h * 2, 1,
                              nullptr, &coded);
        VAEncSequenceParameterBufferH264 seq;
        std::memset(&seq, 0, sizeof(seq));
        seq.level_idc = 41;
        seq.intra_period = 30;
        seq.intra_idr_period = 30;
        seq.ip_period = 1;
        seq.bits_per_second = 2000000;
        seq.max_num_ref_frames = 1;
        seq.picture_width_in_mbs = static_cast<uint16_t>(w / 16u);
        seq.picture_height_in_mbs = static_cast<uint16_t>(h / 16u);
        seq.seq_fields.bits.chroma_format_idc = 1;
        seq.seq_fields.bits.frame_mbs_only_flag = 1;
        seq.seq_fields.bits.direct_8x8_inference_flag = 1;
        VABufferID seq_buf = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncSequenceParameterBufferType,
                              sizeof(seq), 1, &seq, &seq_buf);
        VABufferID misc_buf = VA_INVALID_ID;
        (void)create_enc_misc_framerate(va, dpy, ctx, 30, 1, &misc_buf);
        VAEncPictureParameterBufferH264 pic;
        std::memset(&pic, 0, sizeof(pic));
        pic.CurrPic.picture_id = surf;
        pic.coded_buf = coded;
        pic.pic_init_qp = 26;
        pic.num_ref_idx_l0_active_minus1 = 0;
        pic.num_ref_idx_l1_active_minus1 = 0;
        pic.pic_fields.bits.idr_pic_flag = 1;
        pic.pic_fields.bits.reference_pic_flag = 1;
        pic.pic_fields.bits.entropy_coding_mode_flag = 1;
        pic.pic_fields.bits.deblocking_filter_control_present_flag = 1;
        VABufferID pic_buf = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncPictureParameterBufferType,
                              sizeof(pic), 1, &pic, &pic_buf);
        VAEncSliceParameterBufferH264 sl;
        std::memset(&sl, 0, sizeof(sl));
        sl.num_macroblocks = (w / 16u) * (h / 16u);
        sl.macroblock_info = VA_INVALID_ID;
        sl.slice_type = 2;
        sl.disable_deblocking_filter_idc = 1;
        VABufferID sl_buf = VA_INVALID_ID;
        (void)va.CreateBuffer(dpy, ctx, VAEncSliceParameterBufferType,
                              sizeof(sl), 1, &sl, &sl_buf);
        const VAStatus bst = va.BeginPicture(dpy, ctx, surf);
        VABufferID rbufs[4] = {seq_buf, misc_buf, pic_buf, sl_buf};
        const VAStatus rst = va.RenderPicture(dpy, ctx, rbufs, 4);
        const VAStatus est = va.EndPicture(dpy, ctx);
        void* ptr = nullptr;
        if (bst == VA_STATUS_SUCCESS && rst == VA_STATUS_SUCCESS &&
            est == VA_STATUS_SUCCESS &&
            va.SyncBuffer(dpy, coded, VA_TIMEOUT_INFINITE) ==
                VA_STATUS_SUCCESS &&
            va.MapBuffer(dpy, coded, &ptr) == VA_STATUS_SUCCESS &&
            ptr != nullptr) {
            VACodedBufferSegment* seg =
                static_cast<VACodedBufferSegment*>(ptr);
            if (seg->size > 0 && seg->buf != nullptr) {
                const std::vector<uint32_t> types = parse_annexb_nal_types(
                    static_cast<const uint8_t*>(seg->buf), seg->size,
                    VENC_CODEC_AVC);
                nals_ok = has_type(types, 7) && has_type(types, 8) &&
                          has_type(types, 5);
            }
            (void)va.UnmapBuffer(dpy, coded);
        } else {
            ok = false;
        }
        (void)va.DestroyBuffer(dpy, coded);
        (void)va.DestroyBuffer(dpy, seq_buf);
        (void)va.DestroyBuffer(dpy, misc_buf);
        (void)va.DestroyBuffer(dpy, pic_buf);
        (void)va.DestroyBuffer(dpy, sl_buf);
    }
    check(ok && nals_ok,
          "encode: external u2604-vencd mock daemon H264 end-to-end");
    if (ctx != VA_INVALID_ID) {
        (void)va.DestroyContext(dpy, ctx);
    }
    if (!surfaces.empty()) {
        (void)va.DestroySurfaces(dpy, surfaces.data(),
                                 static_cast<int>(surfaces.size()));
    }
    if (cfg != VA_INVALID_ID) {
        (void)va.DestroyConfig(dpy, cfg);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--shim-probe") == 0) {
        return run_shim_probe();
    }
    VaApi va;
    if (!load_va(&va)) {
        return 2;
    }
    unit_test_bitwriter_rbsp();
    unit_test_h264();
    unit_test_hevc();
    unit_test_av1();
    unit_test_nv12_copy();
    unit_test_p010_proto();

    const int drm_fd = open_drm_fd();
    if (drm_fd < 0) {
        std::fprintf(stderr, "error: cannot open a DRM node for vaGetDisplayDRM: %s\n",
                     std::strerror(errno));
        return 2;
    }
    VADisplay dpy = va.GetDisplayDRM(drm_fd);
    if (dpy == nullptr) {
        std::fprintf(stderr, "error: vaGetDisplayDRM returned null\n");
        close(drm_fd);
        return 2;
    }
    int major = 0;
    int minor = 0;
    const VAStatus ist = va.Initialize(dpy, &major, &minor);
    check(ist == VA_STATUS_SUCCESS && major == 1 && minor == 23,
          "vaInitialize through real libva (1.23)");
    if (ist != VA_STATUS_SUCCESS) {
        close(drm_fd);
        return 1;
    }
    std::printf("INFO: libva=%d.%d vendor=%s\n", major, minor,
                va.QueryVendorString(dpy) ? va.QueryVendorString(dpy) : "(null)");

    test_init_queries(va, dpy);
    test_encode_init_queries(va, dpy);
    test_h264_e2e(va, dpy);
    test_hevc_e2e(va, dpy);
    test_vp9_e2e(va, dpy);
    setenv("U2604_VAAPI_ENABLE_AV1", "1", 1);
    test_av1_e2e(va, dpy);
    unsetenv("U2604_VAAPI_ENABLE_AV1");
    setenv("U2604_VAAPI_ENABLE_P010", "1", 1);
    test_hevc_main10_p010_e2e(va, dpy);
    unsetenv("U2604_VAAPI_ENABLE_P010");
    test_stress(va, dpy);
    test_persistent_preexport(va, dpy);
    test_sync_eos_recovery(va, dpy);
    test_h264_encode_e2e(va, dpy);
    test_hevc_encode_e2e(va, dpy);
    test_encode_error_paths(va, dpy);
    test_encode_external_daemon(va, dpy);

    const VAStatus tst = va.Terminate(dpy);
    check(tst == VA_STATUS_SUCCESS, "vaTerminate");
    close(drm_fd);
    dlclose(va.libva_drm);
    dlclose(va.libva);
    std::printf("SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
