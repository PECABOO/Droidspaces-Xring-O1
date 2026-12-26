// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// u2604-vdec-client: Linux container client and end-to-end verifier for the
// T74 Phase 1 zero-copy DMA-BUF video decode bridge.
//
// Features:
//   - Framed SOCK_STREAM protocol with SCM_RIGHTS DMA-BUF fd reception.
//   - Built-in minimal Annex-B NALU/access-unit splitter for AVC and HEVC.
//   - Built-in minimal IVF parser for AV1 and VP9 (zero FFmpeg dependency).
//   - mmap(PROT_READ, MAP_SHARED) + DMA_BUF_IOCTL_SYNC + sampled luma sanity
//     check, optional linear NV12 dump, immediate RELEASE_FRAME lease return.
//   - Concurrent sender/receiver so server backpressure at 6 in-flight frames
//     never deadlocks, plus optional hold-window test mode.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "u2604_vdec_proto.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <limits>
#include <linux/dma-buf.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Utility
// ---------------------------------------------------------------------------

int64_t now_ns() {
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

size_t count_open_fds() {
    DIR* dir = opendir("/proc/self/fd");
    if (dir == nullptr) {
        return 0;
    }
    size_t count = 0;
    while (readdir(dir) != nullptr) {
        ++count;
    }
    closedir(dir);
    return count >= 2 ? count - 2 : 0;
}

bool read_whole_file(const std::string& path, std::vector<uint8_t>* out,
                     std::string* err) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *err = "open(" + path + ") failed: " + std::strerror(errno);
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        *err = "cannot stat non-empty input: " + path;
        close(fd);
        return false;
    }
    if (st.st_size > 512LL * 1024LL * 1024LL) {
        *err = "input file exceeds 512 MiB limit";
        close(fd);
        return false;
    }
    out->resize((size_t)st.st_size);
    size_t got = 0;
    while (got < out->size()) {
        const ssize_t n = read(fd, out->data() + got, out->size() - got);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            *err = "read(" + path + ") failed: " + std::strerror(errno);
            close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    close(fd);
    if (got == 0) {
        *err = "input file is empty";
        return false;
    }
    out->resize(got);
    return true;
}

bool write_all_fd(int fd, const void* data, size_t len) {
    const uint8_t* ptr = static_cast<const uint8_t*>(data);
    size_t written = 0;
    while (written < len) {
        const ssize_t n = write(fd, ptr + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += (size_t)n;
    }
    return true;
}

uint16_t read_le16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t read_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint64_t read_le64(const uint8_t* p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

// ---------------------------------------------------------------------------
// Input parsing
// ---------------------------------------------------------------------------

struct InputPacket {
    uint64_t pts_us = 0;
    uint32_t pkt_flags = 0;
    std::vector<uint8_t> data;
};

struct ParsedInput {
    std::vector<uint8_t> csd;
    std::vector<InputPacket> packets;
    uint64_t frame_packets = 0;
};

struct NalRange {
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint8_t first_byte = 0;
};

std::vector<NalRange> scan_annexb_nals(const std::vector<uint8_t>& data) {
    std::vector<NalRange> nals;
    const size_t len = data.size();
    if (len < 4) {
        return nals;
    }
    // Find all 00 00 01 start code positions.  A preceding zero is treated as
    // part of a 4-byte start code.
    struct Sc {
        size_t start;
        size_t code_len;
        size_t nal_start;
    };
    std::vector<Sc> scs;
    for (size_t i = 0; i + 3 <= len; ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            const bool four = (i > 0 && data[i - 1] == 0);
            const size_t start = four ? i - 1 : i;
            const size_t code_len = four ? 4 : 3;
            scs.push_back(Sc{start, code_len, i + 3});
            i += 2;
        }
    }
    for (size_t k = 0; k < scs.size(); ++k) {
        const size_t nal_start = scs[k].nal_start;
        const size_t nal_end =
            (k + 1 < scs.size()) ? scs[k + 1].start : len;
        if (nal_end > nal_start) {
            NalRange nr;
            nr.data = data.data() + nal_start;
            nr.size = nal_end - nal_start;
            nr.first_byte = data[nal_start];
            nals.push_back(nr);
        }
    }
    return nals;
}

void append_start_code(std::vector<uint8_t>& out) {
    out.push_back(0);
    out.push_back(0);
    out.push_back(0);
    out.push_back(1);
}

void append_nal(std::vector<uint8_t>& out, const NalRange& nal) {
    append_start_code(out);
    out.insert(out.end(), nal.data, nal.data + nal.size);
}

uint8_t first_rbsp_byte_after_header(const NalRange& nal, size_t header_len) {
    if (nal.size <= header_len) {
        return 0;
    }
    int zero_count = 0;
    for (size_t i = header_len; i < nal.size; ++i) {
        const uint8_t b = nal.data[i];
        if (zero_count >= 2 && b == 0x03) {
            zero_count = 0;
            continue; // emulation prevention byte
        }
        return b;
    }
    return 0;
}

bool avc_slice_starts_picture(const NalRange& nal) {
    // first_mb_in_slice is the first ue(v) in the slice header.  It equals 0
    // iff the first bit is 1.
    const uint8_t b = first_rbsp_byte_after_header(nal, 1);
    return (b & 0x80u) != 0;
}

bool hevc_slice_starts_picture(const NalRange& nal) {
    // first_slice_segment_in_pic_flag is the first bit after the 2-byte NAL
    // header.
    const uint8_t b = first_rbsp_byte_after_header(nal, 2);
    return (b & 0x80u) != 0;
}

bool parse_annexb_stream(const std::vector<uint8_t>& file, uint32_t codec_id,
                         ParsedInput* out, std::string* err) {
    const std::vector<NalRange> nals = scan_annexb_nals(file);
    if (nals.empty()) {
        *err = "no Annex-B start codes found in input";
        return false;
    }
    const bool is_avc = (codec_id == VDEC_CODEC_AVC);

    std::vector<uint8_t> sps;
    std::vector<uint8_t> pps;
    std::vector<uint8_t> vps;
    bool have_sps = false;
    bool have_pps = false;
    bool have_vps = false;

    std::vector<NalRange> cur_nals;
    bool cur_has_vcl = false;
    bool cur_has_key = false;
    bool cur_has_param = false;
    uint64_t frame_index = 0;

    auto flush_au = [&]() {
        if (cur_nals.empty()) {
            return;
        }
        InputPacket pkt;
        for (const NalRange& nal : cur_nals) {
            append_nal(pkt.data, nal);
        }
        if (cur_has_vcl) {
            pkt.pts_us = frame_index * 33333ull;
            ++frame_index;
            if (cur_has_key) {
                pkt.pkt_flags |= VDEC_PKT_KEYFRAME;
            }
            ++out->frame_packets;
        } else {
            pkt.pts_us = frame_index * 33333ull;
            if (cur_has_param) {
                pkt.pkt_flags |= VDEC_PKT_CONFIG;
            }
        }
        if (!pkt.data.empty()) {
            out->packets.push_back(std::move(pkt));
        }
        cur_nals.clear();
        cur_has_vcl = false;
        cur_has_key = false;
        cur_has_param = false;
    };

    for (const NalRange& nal : nals) {
        uint32_t nal_type = 0;
        bool is_vcl = false;
        bool is_param = false;
        bool is_aud = false;
        bool is_key = false;
        if (is_avc) {
            nal_type = nal.first_byte & 0x1Fu;
            is_vcl = (nal_type >= 1 && nal_type <= 5);
            is_param = (nal_type == 7 || nal_type == 8);
            is_aud = (nal_type == 9);
            is_key = (nal_type == 5);
            if (nal_type == 7 && !have_sps) {
                append_nal(sps, nal);
                have_sps = true;
            } else if (nal_type == 8 && !have_pps) {
                append_nal(pps, nal);
                have_pps = true;
            }
        } else {
            nal_type = (uint32_t)((nal.first_byte >> 1) & 0x3Fu);
            is_vcl = (nal_type <= 31);
            is_param = (nal_type == 32 || nal_type == 33 || nal_type == 34);
            is_aud = (nal_type == 35);
            is_key = (nal_type >= 16 && nal_type <= 23);
            if (nal_type == 32 && !have_vps) {
                append_nal(vps, nal);
                have_vps = true;
            } else if (nal_type == 33 && !have_sps) {
                append_nal(sps, nal);
                have_sps = true;
            } else if (nal_type == 34 && !have_pps) {
                append_nal(pps, nal);
                have_pps = true;
            }
        }

        bool start_new = false;
        if (!cur_nals.empty()) {
            if (is_aud) {
                start_new = true;
            } else if (cur_has_vcl) {
                if (is_vcl) {
                    const bool new_pic =
                        is_avc ? avc_slice_starts_picture(nal)
                               : hevc_slice_starts_picture(nal);
                    start_new = new_pic;
                } else {
                    start_new = true;
                }
            }
        }
        if (start_new) {
            flush_au();
        }
        cur_nals.push_back(nal);
        if (is_vcl) {
            cur_has_vcl = true;
        }
        if (is_key) {
            cur_has_key = true;
        }
        if (is_param) {
            cur_has_param = true;
        }
    }
    flush_au();

    if (is_avc) {
        out->csd.insert(out->csd.end(), sps.begin(), sps.end());
        out->csd.insert(out->csd.end(), pps.begin(), pps.end());
    } else {
        out->csd.insert(out->csd.end(), vps.begin(), vps.end());
        out->csd.insert(out->csd.end(), sps.begin(), sps.end());
        out->csd.insert(out->csd.end(), pps.begin(), pps.end());
    }
    return true;
}

bool parse_ivf_stream(const std::vector<uint8_t>& file, uint32_t codec_id,
                      ParsedInput* out, std::string* err) {
    if (file.size() < 32 || memcmp(file.data(), "DKIF", 4) != 0) {
        *err = "AV1/VP9 input is not a valid IVF file (missing DKIF header)";
        return false;
    }
    const uint16_t header_size = read_le16(file.data() + 6);
    if (header_size < 32 || (size_t)header_size > file.size()) {
        *err = "invalid IVF header size";
        return false;
    }
    const char* fourcc = reinterpret_cast<const char*>(file.data() + 8);
    if (codec_id == VDEC_CODEC_AV1) {
        if (memcmp(fourcc, "AV01", 4) != 0) {
            *err = "IVF fourcc is not AV01 for --codec av1";
            return false;
        }
    } else if (codec_id == VDEC_CODEC_VP9) {
        if (memcmp(fourcc, "VP9", 3) != 0) {
            *err = "IVF fourcc is not VP9x for --codec vp9";
            return false;
        }
    }
    const uint32_t rate = read_le32(file.data() + 16);
    const uint32_t scale = read_le32(file.data() + 20);

    size_t pos = header_size;
    uint64_t index = 0;
    while (pos + 12 <= file.size()) {
        const uint32_t frame_size = read_le32(file.data() + pos);
        const uint64_t timestamp = read_le64(file.data() + pos + 4);
        pos += 12;
        if ((uint64_t)frame_size > (uint64_t)(file.size() - pos)) {
            *err = "truncated IVF frame payload";
            return false;
        }
        if (frame_size > 0) {
            InputPacket pkt;
            pkt.data.assign(file.data() + pos, file.data() + pos + frame_size);
            const uint64_t sc = scale == 0 ? 1u : scale;
            if (rate == 0) {
                pkt.pts_us = timestamp;
            } else {
                const __uint128_t us =
                    (__uint128_t)timestamp * (__uint128_t)sc * 1000000ull /
                    (__uint128_t)rate;
                pkt.pts_us = (uint64_t)us;
            }
            if (index == 0) {
                pkt.pkt_flags |= VDEC_PKT_KEYFRAME;
            }
            out->packets.push_back(std::move(pkt));
            ++out->frame_packets;
            ++index;
        }
        pos += frame_size;
    }
    return true;
}

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------

struct ClientOptions {
    std::string socket_path;
    std::string input_path;
    std::string codec;
    uint32_t codec_id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool mmap_verify = true;
    std::string out_nv12;
    bool have_out_nv12 = false;
    uint64_t frames_limit = 0;
    bool low_latency = false;
    int timeout_ms = 30000;
    uint64_t hold_frames = 0;
    int hold_delay_ms = 0;
};

void print_usage(FILE* out) {
    std::fprintf(
        out,
        "u2604-vdec-client - T74 Phase 1 zero-copy DMA-BUF decode client\n"
        "Usage:\n"
        "  u2604-vdec-client --socket PATH --in-annexb FILE\n"
        "                    --codec avc|hevc|av1|vp9 --width W --height H\n"
        "                    [--mmap-verify 1|0] [--out-nv12 PATH|-]\n"
        "                    [--frames-limit N] [--low-latency 1|0]\n"
        "                    [--timeout-ms MS] [--hold-frames N]\n"
        "                    [--hold-delay-ms MS]\n");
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
    *out = (uint64_t)value;
    return true;
}

bool parse_bool_flag(const std::string& text, bool* out) {
    if (text == "1" || text == "true" || text == "yes") {
        *out = true;
        return true;
    }
    if (text == "0" || text == "false" || text == "no") {
        *out = false;
        return true;
    }
    return false;
}

bool parse_cli(int argc, char* argv[], ClientOptions* opts,
               std::string* error) {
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
        } else if (arg == "--socket") {
            if (!need_value(&opts->socket_path)) {
                return false;
            }
        } else if (arg == "--in-annexb") {
            if (!need_value(&opts->input_path)) {
                return false;
            }
        } else if (arg == "--codec") {
            if (!need_value(&opts->codec)) {
                return false;
            }
            std::string c = opts->codec;
            std::transform(c.begin(), c.end(), c.begin(),
                           [](unsigned char ch) {
                               return (char)std::tolower(ch);
                           });
            opts->codec = c;
            if (c == "avc" || c == "h264") {
                opts->codec_id = VDEC_CODEC_AVC;
            } else if (c == "hevc" || c == "h265") {
                opts->codec_id = VDEC_CODEC_HEVC;
            } else if (c == "av1") {
                opts->codec_id = VDEC_CODEC_AV1;
            } else if (c == "vp9") {
                opts->codec_id = VDEC_CODEC_VP9;
            } else {
                *error = "invalid --codec (expected avc|hevc|av1|vp9)";
                return false;
            }
        } else if (arg == "--width" || arg == "--height") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 16384, &parsed) || parsed == 0) {
                *error = "invalid " + arg + " value";
                return false;
            }
            if (arg == "--width") {
                opts->width = (uint32_t)parsed;
            } else {
                opts->height = (uint32_t)parsed;
            }
        } else if (arg == "--mmap-verify") {
            std::string value;
            if (!need_value(&value) ||
                !parse_bool_flag(value, &opts->mmap_verify)) {
                *error = "invalid --mmap-verify value";
                return false;
            }
        } else if (arg == "--out-nv12") {
            if (!need_value(&opts->out_nv12)) {
                return false;
            }
            opts->have_out_nv12 = true;
        } else if (arg == "--frames-limit") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 10000000ull, &parsed)) {
                *error = "invalid --frames-limit value";
                return false;
            }
            opts->frames_limit = parsed;
        } else if (arg == "--low-latency") {
            std::string value;
            if (!need_value(&value) ||
                !parse_bool_flag(value, &opts->low_latency)) {
                *error = "invalid --low-latency value";
                return false;
            }
        } else if (arg == "--timeout-ms") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 600000, &parsed) || parsed == 0) {
                *error = "invalid --timeout-ms value";
                return false;
            }
            opts->timeout_ms = (int)parsed;
        } else if (arg == "--hold-frames") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 64, &parsed)) {
                *error = "invalid --hold-frames value";
                return false;
            }
            opts->hold_frames = parsed;
        } else if (arg == "--hold-delay-ms") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 60000, &parsed)) {
                *error = "invalid --hold-delay-ms value";
                return false;
            }
            opts->hold_delay_ms = (int)parsed;
        } else {
            *error = "unknown option: " + arg;
            return false;
        }
    }
    if (opts->socket_path.empty()) {
        *error = "--socket PATH is required";
        return false;
    }
    if (opts->input_path.empty()) {
        *error = "--in-annexb FILE is required";
        return false;
    }
    if (opts->codec_id == 0) {
        *error = "--codec is required";
        return false;
    }
    if (opts->width == 0 || opts->height == 0) {
        *error = "--width and --height are required";
        return false;
    }
    return true;
}

int connect_unix_socket(const std::string& path, int timeout_ms,
                        std::string* err) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        *err = std::string("socket() failed: ") + std::strerror(errno);
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        *err = "socket path too long";
        close(fd);
        return -1;
    }
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    bool connected = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
                    sizeof(addr)) == 0) {
            connected = true;
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == ENOENT || errno == ECONNREFUSED) {
            usleep(10000);
            continue;
        }
        break;
    }
    if (!connected) {
        *err = "connect(" + path + ") failed: " + std::strerror(errno);
        close(fd);
        return -1;
    }
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

bool send_release_frame(int sock, std::mutex* send_mu, uint64_t frame_id,
                        std::string* err) {
    struct u2604_vdec_release_frame_payload rp;
    memset(&rp, 0, sizeof(rp));
    rp.frame_id = frame_id;
    char errbuf[128] = {0};
    int rc = 0;
    {
        std::lock_guard<std::mutex> lock(*send_mu);
        rc = vdec_send_msg(sock, VDEC_MSG_RELEASE_FRAME, &rp,
                           (uint32_t)sizeof(rp), -1, 0, errbuf, sizeof(errbuf));
    }
    if (rc != 0) {
        *err = std::string("send RELEASE_FRAME failed: ") + errbuf;
        return false;
    }
    return true;
}

void add_sampled_rows(uint32_t height, std::vector<uint32_t>* rows) {
    rows->push_back(0);
    rows->push_back(height / 4u);
    rows->push_back(height / 2u);
    rows->push_back((3u * height) / 4u);
    rows->push_back(height > 0 ? height - 1u : 0u);
    std::sort(rows->begin(), rows->end());
    rows->erase(std::unique(rows->begin(), rows->end()), rows->end());
}

bool frame_has_nonzero_luma(const uint8_t* map_base, uint64_t y_offset,
                            uint32_t width, uint32_t height, uint32_t stride) {
    std::vector<uint32_t> rows;
    add_sampled_rows(height, &rows);
    const uint8_t* ybase = map_base + y_offset;
    for (uint32_t row : rows) {
        if (row >= height) {
            continue;
        }
        const uint8_t* line = ybase + (uint64_t)row * stride;
        for (uint32_t x = 0; x < width; ++x) {
            if (line[x] != 0) {
                return true;
            }
        }
    }
    return false;
}

bool write_linear_nv12(int out_fd, const uint8_t* map_base,
                       const struct u2604_vdec_frame_payload& fp) {
    const uint8_t* ybase = map_base + fp.y_offset;
    for (uint32_t y = 0; y < fp.height; ++y) {
        const uint8_t* src = ybase + (uint64_t)y * fp.stride;
        if (!write_all_fd(out_fd, src, fp.width)) {
            return false;
        }
    }
    const uint8_t* uvbase = map_base + fp.uv_offset;
    const uint32_t uv_rows = (fp.height + 1u) / 2u;
    for (uint32_t y = 0; y < uv_rows; ++y) {
        const uint8_t* src = uvbase + (uint64_t)y * fp.stride;
        if (!write_all_fd(out_fd, src, fp.width)) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    const size_t fds_before = count_open_fds();

    ClientOptions opts;
    std::string error;
    if (!parse_cli(argc, argv, &opts, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        print_usage(stderr);
        return 2;
    }

    std::vector<uint8_t> input;
    if (!read_whole_file(opts.input_path, &input, &error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    ParsedInput parsed;
    bool parsed_ok = false;
    if (opts.codec_id == VDEC_CODEC_AVC || opts.codec_id == VDEC_CODEC_HEVC) {
        parsed_ok = parse_annexb_stream(input, opts.codec_id, &parsed, &error);
    } else {
        parsed_ok = parse_ivf_stream(input, opts.codec_id, &parsed, &error);
    }
    if (!parsed_ok) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    // Apply --frames-limit to the packets we actually submit.
    std::vector<InputPacket> send_packets;
    uint64_t expected_frames = 0;
    uint64_t frames_seen = 0;
    for (InputPacket& pkt : parsed.packets) {
        const bool is_frame = (pkt.pkt_flags & VDEC_PKT_CONFIG) == 0;
        if (is_frame && opts.frames_limit > 0 &&
            frames_seen >= opts.frames_limit) {
            break;
        }
        if (is_frame) {
            ++frames_seen;
            ++expected_frames;
        }
        send_packets.push_back(std::move(pkt));
    }
    if (expected_frames == 0) {
        std::fprintf(stderr, "error: no video frames found in input\n");
        return 1;
    }

    int out_fd = -1;
    bool out_is_stdout = false;
    if (opts.have_out_nv12) {
        if (opts.out_nv12 == "-") {
            out_fd = STDOUT_FILENO;
            out_is_stdout = true;
        } else {
            out_fd = open(opts.out_nv12.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (out_fd < 0) {
                std::fprintf(stderr, "error: open(%s) failed: %s\n",
                             opts.out_nv12.c_str(), std::strerror(errno));
                return 1;
            }
        }
    }

    const int sock = connect_unix_socket(opts.socket_path, opts.timeout_ms,
                                         &error);
    if (sock < 0) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        if (out_fd >= 0 && !out_is_stdout) {
            close(out_fd);
        }
        return 1;
    }

    // ---- OPEN / OPEN_OK handshake ----------------------------------------
    std::vector<uint8_t> open_payload(
        sizeof(struct u2604_vdec_open_payload) + parsed.csd.size(), 0);
    struct u2604_vdec_open_payload op;
    memset(&op, 0, sizeof(op));
    op.codec_id = opts.codec_id;
    op.width = opts.width;
    op.height = opts.height;
    op.low_latency = opts.low_latency ? 1u : 0u;
    op.csd_len = (uint32_t)parsed.csd.size();
    memcpy(open_payload.data(), &op, sizeof(op));
    if (!parsed.csd.empty()) {
        memcpy(open_payload.data() + sizeof(op), parsed.csd.data(),
               parsed.csd.size());
    }
    char errbuf[256] = {0};
    int rc = vdec_send_msg(sock, VDEC_MSG_OPEN, open_payload.data(),
                           (uint32_t)open_payload.size(), -1, 0, errbuf,
                           sizeof(errbuf));
    if (rc != 0) {
        std::fprintf(stderr, "error: send OPEN failed: %s\n", errbuf);
        close(sock);
        if (out_fd >= 0 && !out_is_stdout) {
            close(out_fd);
        }
        return 1;
    }

    struct u2604_vdec_open_ok_payload open_ok;
    memset(&open_ok, 0, sizeof(open_ok));
    bool open_ok_received = false;
    {
        struct u2604_vdec_msg_hdr hdr;
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        rc = vdec_recv_msg_alloc(sock, &hdr, &payload, &plen, &rfd, errbuf,
                                 sizeof(errbuf));
        if (rc != 0) {
            std::fprintf(stderr, "error: recv OPEN response failed: %s\n",
                         errbuf);
        } else if (rfd >= 0) {
            vdec_close_fd(&rfd);
            std::fprintf(stderr,
                         "error: unexpected SCM_RIGHTS fd on OPEN response\n");
        } else if (hdr.type == VDEC_MSG_OPEN_OK) {
            if (plen >= sizeof(open_ok)) {
                memcpy(&open_ok, payload, sizeof(open_ok));
                if (open_ok.fourcc != VDEC_FOURCC_NV12 ||
                    open_ok.max_in_flight == 0 || open_ok.width == 0 ||
                    open_ok.height == 0) {
                    std::fprintf(stderr, "error: invalid OPEN_OK payload\n");
                } else {
                    open_ok_received = true;
                }
            } else {
                std::fprintf(stderr, "error: OPEN_OK payload too short\n");
            }
        } else if (hdr.type == VDEC_MSG_ERROR && plen >= sizeof(uint32_t)) {
            struct u2604_vdec_error_payload ep;
            memset(&ep, 0, sizeof(ep));
            const size_t copy_n =
                plen < sizeof(ep) ? (size_t)plen : sizeof(ep);
            memcpy(&ep, payload, copy_n);
            ep.message[sizeof(ep.message) - 1] = '\0';
            std::fprintf(stderr, "error: host rejected OPEN: code=%u msg=%s\n",
                         ep.err_code, ep.message);
        } else {
            std::fprintf(stderr, "error: unexpected OPEN response type=%u\n",
                         (unsigned)hdr.type);
        }
        vdec_free_msg(payload);
        vdec_close_fd(&rfd);
    }
    if (!open_ok_received) {
        close(sock);
        if (out_fd >= 0 && !out_is_stdout) {
            close(out_fd);
        }
        return 1;
    }

    // ---- Concurrent sender + receiver ------------------------------------
    std::mutex send_mu;
    std::mutex err_mu;
    std::atomic<bool> stop_flag {false};
    std::atomic<bool> sender_failed {false};
    std::atomic<uint64_t> frames_received_atomic {0};
    std::string sender_error;

    auto sender_main = [&]() {
        char send_err[128] = {0};
        uint64_t sent_frames = 0;
        for (const InputPacket& pkt : send_packets) {
            if (stop_flag.load(std::memory_order_acquire)) {
                return;
            }
            const bool is_frame = (pkt.pkt_flags & VDEC_PKT_CONFIG) == 0;
            if (is_frame) {
                // Keep the server packet queue bounded without preventing
                // the receiver from returning leases.
                while (!stop_flag.load(std::memory_order_acquire) &&
                       sent_frames >=
                           frames_received_atomic.load(
                               std::memory_order_relaxed) +
                               64u) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(1));
                }
                if (stop_flag.load(std::memory_order_acquire)) {
                    return;
                }
            }
            std::vector<uint8_t> payload(
                sizeof(struct u2604_vdec_packet_payload) + pkt.data.size(),
                0);
            struct u2604_vdec_packet_payload pp;
            memset(&pp, 0, sizeof(pp));
            pp.pts_us = pkt.pts_us;
            pp.pkt_flags = pkt.pkt_flags;
            memcpy(payload.data(), &pp, sizeof(pp));
            if (!pkt.data.empty()) {
                memcpy(payload.data() + sizeof(pp), pkt.data.data(),
                       pkt.data.size());
            }
            int send_rc = 0;
            {
                std::lock_guard<std::mutex> lock(send_mu);
                send_rc = vdec_send_msg(sock, VDEC_MSG_PACKET, payload.data(),
                                        (uint32_t)payload.size(), -1, 0,
                                        send_err, sizeof(send_err));
            }
            if (send_rc != 0) {
                {
                    std::lock_guard<std::mutex> lock(err_mu);
                    sender_error =
                        std::string("send PACKET failed: ") + send_err;
                }
                sender_failed.store(true, std::memory_order_release);
                stop_flag.store(true, std::memory_order_release);
                (void)shutdown(sock, SHUT_RDWR);
                return;
            }
            if (is_frame) {
                ++sent_frames;
            }
        }

        if (stop_flag.load(std::memory_order_acquire)) {
            return;
        }
        const uint64_t eos_pts =
            send_packets.empty() ? 0 : send_packets.back().pts_us + 33333ull;
        struct u2604_vdec_packet_payload eos_pp;
        memset(&eos_pp, 0, sizeof(eos_pp));
        eos_pp.pts_us = eos_pts;
        eos_pp.pkt_flags = VDEC_PKT_EOS;
        int send_rc = 0;
        {
            std::lock_guard<std::mutex> lock(send_mu);
            send_rc = vdec_send_msg(sock, VDEC_MSG_PACKET, &eos_pp,
                                    (uint32_t)sizeof(eos_pp), -1, 0, send_err,
                                    sizeof(send_err));
        }
        if (send_rc != 0) {
            {
                std::lock_guard<std::mutex> lock(err_mu);
                sender_error = std::string("send EOS packet failed: ") + send_err;
            }
            sender_failed.store(true, std::memory_order_release);
            stop_flag.store(true, std::memory_order_release);
            (void)shutdown(sock, SHUT_RDWR);
        }
    };

    struct rusage ru_start {};
    (void)getrusage(RUSAGE_SELF, &ru_start);
    const int64_t start_ns = now_ns();

    std::thread sender(sender_main);

    uint64_t frames = 0;
    uint64_t frames_released = 0;
    uint64_t mmap_ok = 0;
    uint64_t mmap_failures = 0;
    uint64_t nonzero_frames = 0;
    uint64_t verify_failures = 0;
    uint64_t layout_errors = 0;
    uint64_t backpressure_violations = 0;
    uint64_t max_pending = 0;
    uint64_t dmabuf_size = 0;
    uint32_t stride = 0;
    uint32_t slice_height = 0;
    uint64_t first_frame_id = 0;
    bool eos_received = false;
    bool receiver_error = false;
    std::string receiver_error_msg;
    std::deque<uint64_t> pending_releases;

    auto release_one = [&](uint64_t frame_id) -> bool {
        if (!send_release_frame(sock, &send_mu, frame_id, &error)) {
            receiver_error = true;
            receiver_error_msg = error;
            return false;
        }
        ++frames_released;
        return true;
    };

    for (;;) {
        if (stop_flag.load(std::memory_order_acquire) &&
            frames_received_atomic.load(std::memory_order_relaxed) == 0) {
            // Sender failed before any frame arrived; break to join it.
            if (sender_failed.load(std::memory_order_acquire)) {
                break;
            }
        }
        struct u2604_vdec_msg_hdr hdr;
        memset(&hdr, 0, sizeof(hdr));
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        char recv_err[256] = {0};
        const int recv_rc = vdec_recv_msg_alloc(
            sock, &hdr, &payload, &plen, &rfd, recv_err, sizeof(recv_err));
        if (recv_rc != 0) {
            if (sender_failed.load(std::memory_order_acquire)) {
                // Sender already recorded the root cause.
            } else if (recv_rc != -ECONNRESET) {
                receiver_error = true;
                receiver_error_msg =
                    std::string("recv failed: ") + recv_err;
            } else {
                receiver_error = true;
                receiver_error_msg = "peer closed connection before EOS";
            }
            vdec_free_msg(payload);
            vdec_close_fd(&rfd);
            break;
        }

        if (hdr.type != VDEC_MSG_FRAME && rfd >= 0) {
            vdec_close_fd(&rfd);
            vdec_free_msg(payload);
            receiver_error = true;
            receiver_error_msg =
                "unexpected SCM_RIGHTS fd on non-FRAME message";
            break;
        }

        if (hdr.type == VDEC_MSG_FRAME) {
            struct u2604_vdec_frame_payload fp;
            memset(&fp, 0, sizeof(fp));
            const size_t copy_n =
                plen < sizeof(fp) ? (size_t)plen : sizeof(fp);
            memcpy(&fp, payload, copy_n);
            vdec_free_msg(payload);
            payload = nullptr;

            if (plen < sizeof(fp) || rfd < 0) {
                vdec_close_fd(&rfd);
                receiver_error = true;
                receiver_error_msg =
                    rfd < 0 ? "FRAME missing DMA-BUF fd"
                            : "FRAME payload too short";
                break;
            }
            if (frames == 0) {
                first_frame_id = fp.frame_id;
                dmabuf_size = fp.dmabuf_size;
                stride = fp.stride;
                slice_height = fp.slice_height;
            }
            ++frames;
            frames_received_atomic.store(frames, std::memory_order_relaxed);

            const bool dims_ok = fp.width > 0 && fp.height > 0 &&
                                 fp.stride >= fp.width &&
                                 fp.slice_height >= fp.height &&
                                 fp.dmabuf_size > 0 &&
                                 fp.dmabuf_size <= 512ull * 1024ull * 1024ull;
            uint64_t y_bytes = 0;
            uint64_t uv_bytes = 0;
            bool bounds_ok = false;
            if (dims_ok) {
                y_bytes = (uint64_t)fp.stride * fp.slice_height;
                const uint64_t uv_height =
                    ((uint64_t)fp.slice_height + 1u) / 2u;
                uv_bytes = (uint64_t)fp.stride * uv_height;
                const uint64_t y_end =
                    (uint64_t)fp.y_offset + y_bytes;
                const uint64_t uv_end =
                    (uint64_t)fp.uv_offset + uv_bytes;
                bounds_ok = y_end <= fp.dmabuf_size &&
                            uv_end <= fp.dmabuf_size;
            }
            if (!dims_ok || !bounds_ok) {
                ++layout_errors;
                close(rfd);
                rfd = -1;
                if (!release_one(fp.frame_id)) {
                    break;
                }
                continue;
            }

            void* map_ptr = mmap(nullptr, (size_t)fp.dmabuf_size, PROT_READ,
                                 MAP_SHARED, rfd, 0);
            if (map_ptr == MAP_FAILED) {
                ++mmap_failures;
                close(rfd);
                rfd = -1;
                if (!release_one(fp.frame_id)) {
                    break;
                }
                continue;
            }
            ++mmap_ok;
            const uint8_t* map_base = static_cast<const uint8_t*>(map_ptr);

            struct dma_buf_sync sync;
            memset(&sync, 0, sizeof(sync));
            sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ;
            (void)ioctl(rfd, DMA_BUF_IOCTL_SYNC, &sync);

            const bool nonzero = frame_has_nonzero_luma(
                map_base, fp.y_offset, fp.width, fp.height, fp.stride);
            if (nonzero) {
                ++nonzero_frames;
            } else if (opts.mmap_verify) {
                ++verify_failures;
            }

            if (out_fd >= 0) {
                if (!write_linear_nv12(out_fd, map_base, fp)) {
                    receiver_error = true;
                    receiver_error_msg = "write --out-nv12 failed";
                    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
                    (void)ioctl(rfd, DMA_BUF_IOCTL_SYNC, &sync);
                    munmap(map_ptr, (size_t)fp.dmabuf_size);
                    close(rfd);
                    rfd = -1;
                    break;
                }
            }

            sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
            (void)ioctl(rfd, DMA_BUF_IOCTL_SYNC, &sync);
            munmap(map_ptr, (size_t)fp.dmabuf_size);
            close(rfd);
            rfd = -1;

            if (opts.hold_frames > 1) {
                pending_releases.push_back(fp.frame_id);
                if (pending_releases.size() > max_pending) {
                    max_pending = pending_releases.size();
                }
                if (pending_releases.size() >= opts.hold_frames) {
                    if (opts.hold_delay_ms > 0 &&
                        frames < expected_frames) {
                        struct pollfd pfd;
                        pfd.fd = sock;
                        pfd.events = POLLIN;
                        pfd.revents = 0;
                        const int pr = poll(&pfd, 1, opts.hold_delay_ms);
                        if (pr > 0 &&
                            (pfd.revents &
                             (POLLIN | POLLHUP | POLLERR)) != 0) {
                            ++backpressure_violations;
                        }
                    }
                    const uint64_t rel_id = pending_releases.front();
                    pending_releases.pop_front();
                    if (!release_one(rel_id)) {
                        break;
                    }
                }
            } else {
                if (!release_one(fp.frame_id)) {
                    break;
                }
            }
            continue;
        }

        if (hdr.type == VDEC_MSG_EOS) {
            vdec_free_msg(payload);
            payload = nullptr;
            vdec_close_fd(&rfd);
            while (!pending_releases.empty()) {
                const uint64_t rel_id = pending_releases.front();
                pending_releases.pop_front();
                if (!release_one(rel_id)) {
                    break;
                }
            }
            eos_received = !receiver_error;
            break;
        }

        if (hdr.type == VDEC_MSG_ERROR) {
            struct u2604_vdec_error_payload ep;
            memset(&ep, 0, sizeof(ep));
            const size_t copy_n =
                plen < sizeof(ep) ? (size_t)plen : sizeof(ep);
            memcpy(&ep, payload, copy_n);
            ep.message[sizeof(ep.message) - 1] = '\0';
            receiver_error = true;
            receiver_error_msg = "host ERROR code=" +
                                 std::to_string(ep.err_code) +
                                 " msg=" + ep.message;
            vdec_free_msg(payload);
            payload = nullptr;
            vdec_close_fd(&rfd);
            break;
        }

        vdec_free_msg(payload);
        payload = nullptr;
        vdec_close_fd(&rfd);
        receiver_error = true;
        receiver_error_msg =
            "unexpected message type=" + std::to_string((unsigned)hdr.type);
        break;
    }

    stop_flag.store(true, std::memory_order_release);
    (void)shutdown(sock, SHUT_RDWR);
    if (sender.joinable()) {
        sender.join();
    }
    close(sock);
    if (out_fd >= 0) {
        if (!out_is_stdout) {
            close(out_fd);
        }
        out_fd = -1;
    }

    const int64_t end_ns = now_ns();
    struct rusage ru_end {};
    (void)getrusage(RUSAGE_SELF, &ru_end);
    const double wall_ms = (double)(end_ns - start_ns) / 1e6;
    const double cpu_user_ms =
        (double)(ru_end.ru_utime.tv_sec - ru_start.ru_utime.tv_sec) * 1000.0 +
        (double)(ru_end.ru_utime.tv_usec - ru_start.ru_utime.tv_usec) / 1000.0;
    const double cpu_sys_ms =
        (double)(ru_end.ru_stime.tv_sec - ru_start.ru_stime.tv_sec) * 1000.0 +
        (double)(ru_end.ru_stime.tv_usec - ru_start.ru_stime.tv_usec) / 1000.0;
    const double cpu_pct =
        wall_ms > 0.0 ? (cpu_user_ms + cpu_sys_ms) / wall_ms * 100.0 : 0.0;
    const double fps =
        wall_ms > 0.0 ? (double)frames * 1000.0 / wall_ms : 0.0;
    const size_t fds_after = count_open_fds();
    const size_t fd_leaks = fds_after > fds_before ? fds_after - fds_before : 0;

    std::string sender_msg;
    {
        std::lock_guard<std::mutex> lock(err_mu);
        sender_msg = sender_error;
    }
    const bool backpressure_ok =
        backpressure_violations == 0 &&
        (opts.hold_frames <= 1 || max_pending <= opts.hold_frames);
    const bool ok =
        !receiver_error && !sender_failed.load(std::memory_order_acquire) &&
        eos_received && mmap_failures == 0 && layout_errors == 0 &&
        verify_failures == 0 && backpressure_ok && fd_leaks == 0 &&
        frames > 0;

    if (receiver_error) {
        std::fprintf(stderr, "error: %s\n", receiver_error_msg.c_str());
    }
    if (sender_failed.load(std::memory_order_acquire)) {
        std::fprintf(stderr, "error: %s\n",
                     sender_msg.empty() ? "sender failed" : sender_msg.c_str());
    }
    if (verify_failures > 0) {
        std::fprintf(stderr,
                     "error: %llu frame(s) failed sampled luma sanity check\n",
                     (unsigned long long)verify_failures);
    }
    if (mmap_failures > 0) {
        std::fprintf(stderr, "error: %llu frame(s) failed mmap\n",
                     (unsigned long long)mmap_failures);
    }
    if (layout_errors > 0) {
        std::fprintf(stderr, "error: %llu frame(s) had invalid layout\n",
                     (unsigned long long)layout_errors);
    }
    if (!backpressure_ok) {
        std::fprintf(stderr,
                     "error: backpressure violation(s)=%llu max_pending=%llu "
                     "hold_frames=%llu\n",
                     (unsigned long long)backpressure_violations,
                     (unsigned long long)max_pending,
                     (unsigned long long)opts.hold_frames);
    }
    if (fd_leaks > 0) {
        std::fprintf(stderr, "error: client leaked %zu fd(s)\n", fd_leaks);
    }

    std::ostream& summary = out_is_stdout ? std::cerr : std::cout;
    summary << std::fixed << std::setprecision(3)
            << "frames=" << frames << "\n"
            << "wall_ms=" << wall_ms << "\n"
            << "fps=" << fps << "\n"
            << "cpu_user_ms=" << cpu_user_ms << "\n"
            << "cpu_sys_ms=" << cpu_sys_ms << "\n"
            << "cpu_pct=" << cpu_pct << "\n"
            << "mmap_ok=" << mmap_ok << "\n"
            << "nonzero_frames=" << nonzero_frames << "\n"
            << "dmabuf_size=" << dmabuf_size << "\n"
            << "stride=" << stride << "\n"
            << "slice_height=" << slice_height << "\n"
            << "fd_leaks=" << fd_leaks << "\n"
            << "frames_released=" << frames_released << "\n"
            << "expected_frames=" << expected_frames << "\n"
            << "max_pending=" << max_pending << "\n"
            << "backpressure_violations=" << backpressure_violations << "\n"
            << "backpressure_ok=" << (backpressure_ok ? 1 : 0) << "\n"
            << "verify_failures=" << verify_failures << "\n"
            << "mmap_failures=" << mmap_failures << "\n"
            << "layout_errors=" << layout_errors << "\n"
            << "eos=" << (eos_received ? 1 : 0) << "\n"
            << "open_stride=" << open_ok.stride << "\n"
            << "open_slice_height=" << open_ok.slice_height << "\n"
            << "max_in_flight=" << open_ok.max_in_flight << "\n"
            << "first_frame_id=" << first_frame_id << "\n"
            << "codec=" << opts.codec << "\n"
            << "ok=" << (ok ? 1 : 0) << "\n";
    return ok ? 0 : 1;
}
