// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// u2604-venc-client: Linux container client and end-to-end verifier for the
// T86 zero-copy NV12 hardware encode bridge.
//
// Features:
//   - Framed SOCK_STREAM protocol with SCM_RIGHTS NV12 DMA-BUF/memfd input or
//     inline NV12 CPU fallback.
//   - Built-in synthetic NV12 frame generator or raw packed NV12 file input.
//   - Annex-B NALU validation, codec-config self-contained IDR verification,
//     PTS propagation checks, per-frame ack/eos/close flow, fd-leak accounting.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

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
#include <dirent.h>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <set>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

#ifndef VENC_DEFAULT_SOCKET
#define VENC_DEFAULT_SOCKET "/opt/mb-sock/venc.sock"
#endif

namespace {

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

int make_memfd(const char* name) {
#ifdef SYS_memfd_create
    return static_cast<int>(
        syscall(SYS_memfd_create, name, static_cast<unsigned int>(MFD_CLOEXEC)));
#else
    (void)name;
    return -1;
#endif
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
    out->resize(static_cast<size_t>(st.st_size));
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
        got += static_cast<size_t>(n);
    }
    close(fd);
    out->resize(got);
    return got > 0;
}

bool write_all_fd(int fd, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t written = 0;
    while (written < len) {
        const ssize_t n = write(fd, p + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

struct InputPacket {
    uint64_t pts_us = 0;
    uint32_t flags = 0;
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
    if (len < 3) {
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
        nr.data = data.data() + nal_start;
        nr.size = nal_end - nal_start;
        nr.first_byte = data[nal_start];
        nals.push_back(nr);
    }
    return nals;
}

uint32_t nalu_type(uint32_t codec_id, const NalRange& nal) {
    if (nal.size == 0) {
        return 0;
    }
    if (codec_id == VENC_CODEC_AVC) {
        return nal.first_byte & 0x1fu;
    }
    if (nal.size < 2) {
        return 0;
    }
    return (static_cast<uint32_t>(nal.data[0]) >> 1) & 0x3fu;
}

bool has_start_code_prefix(const uint8_t* data, size_t len) {
    if (len >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 &&
        data[3] == 1) {
        return true;
    }
    if (len >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) {
        return true;
    }
    return false;
}

bool contains_required_ps(uint32_t codec_id, const std::vector<NalRange>& nals) {
    bool vps = false;
    bool sps = false;
    bool pps = false;
    for (const NalRange& n : nals) {
        const uint32_t t = nalu_type(codec_id, n);
        if (codec_id == VENC_CODEC_AVC) {
            if (t == 7) {
                sps = true;
            } else if (t == 8) {
                pps = true;
            }
        } else {
            if (t == 32) {
                vps = true;
            } else if (t == 33) {
                sps = true;
            } else if (t == 34) {
                pps = true;
            }
        }
    }
    if (codec_id == VENC_CODEC_AVC) {
        return sps && pps;
    }
    return vps && sps && pps;
}

struct ClientOptions {
    std::string socket_path;
    std::string codec = "avc";
    uint32_t codec_id = VENC_CODEC_AVC;
    uint32_t width = 320;
    uint32_t height = 240;
    uint32_t fps_num = 30;
    uint32_t fps_den = 1;
    uint32_t bitrate_bps = 4000000;
    std::string rc_mode = "vbr";
    uint32_t rc_mode_id = VENC_RC_VBR;
    uint32_t qp = 26;
    uint32_t gop_size = 60;
    uint32_t profile = 100;
    uint32_t level = 41;
    bool profile_set = false;
    bool level_set = false;
    uint64_t frames = 8;
    bool frames_set = false;
    std::string input_path;
    std::string output_path;
    bool have_output = false;
    uint32_t force_idr_every = 0;
    bool inline_mode = false;
    int timeout_ms = 30000;
};

void print_usage(FILE* out) {
    std::fprintf(
        out,
        "u2604-venc-client - T86 NV12 hardware encode bridge client\n"
        "Usage:\n"
        "  u2604-venc-client [--socket PATH] --codec avc|hevc\n"
        "                    --width W --height H --frames N\n"
        "                    [--fps-num N --fps-den D] [--bitrate BPS]\n"
        "                    [--rc-mode cqp|cbr|vbr] [--qp 0..51]\n"
        "                    [--gop-size N] [--profile N] [--level N]\n"
        "                    [--in-nv12 FILE] [--out FILE]\n"
        "                    [--force-idr-every N] [--inline 0|1]\n"
        "                    [--timeout-ms MS]\n"
        "Defaults:\n"
        "  --socket $U2604_VENC_SOCK or " VENC_DEFAULT_SOCKET "\n"
        "  --fps-num 30 --fps-den 1 --bitrate 4000000\n"
        "  --rc-mode vbr --qp 26 --gop-size 60\n"
        "  --profile 100 (avc) / 1 (hevc), --level 41 (avc) / 123 (hevc)\n"
        "  --inline 0 (SCM_RIGHTS memfd/DMA-BUF), 1 = inline NV12\n");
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
    const char* env_sock = std::getenv("U2604_VENC_SOCK");
    if (env_sock != nullptr && env_sock[0] != '\0') {
        opts->socket_path = env_sock;
    } else {
        opts->socket_path = VENC_DEFAULT_SOCKET;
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
        } else if (arg == "--codec") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            if (value == "avc" || value == "h264") {
                opts->codec = "avc";
                opts->codec_id = VENC_CODEC_AVC;
            } else if (value == "hevc" || value == "h265") {
                opts->codec = "hevc";
                opts->codec_id = VENC_CODEC_HEVC;
            } else {
                *error = "invalid --codec (expected avc|hevc)";
                return false;
            }
        } else if (arg == "--width" || arg == "--height") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, VENC_MAX_WIDTH, &parsed) || parsed == 0) {
                *error = "invalid " + arg + " value";
                return false;
            }
            if (arg == "--width") {
                opts->width = static_cast<uint32_t>(parsed);
            } else {
                opts->height = static_cast<uint32_t>(parsed);
            }
        } else if (arg == "--frames") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 1000000, &parsed) || parsed == 0) {
                *error = "invalid --frames value";
                return false;
            }
            opts->frames = parsed;
            opts->frames_set = true;
        } else if (arg == "--fps-num" || arg == "--fps-den") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 1000000, &parsed) || parsed == 0) {
                *error = "invalid " + arg + " value";
                return false;
            }
            if (arg == "--fps-num") {
                opts->fps_num = static_cast<uint32_t>(parsed);
            } else {
                opts->fps_den = static_cast<uint32_t>(parsed);
            }
        } else if (arg == "--bitrate") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, VENC_MAX_BITRATE_BPS, &parsed) ||
                parsed == 0) {
                *error = "invalid --bitrate value";
                return false;
            }
            opts->bitrate_bps = static_cast<uint32_t>(parsed);
        } else if (arg == "--rc-mode") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            if (value == "cqp" || value == "CQP") {
                opts->rc_mode = "cqp";
                opts->rc_mode_id = VENC_RC_CQP;
            } else if (value == "cbr" || value == "CBR") {
                opts->rc_mode = "cbr";
                opts->rc_mode_id = VENC_RC_CBR;
            } else if (value == "vbr" || value == "VBR") {
                opts->rc_mode = "vbr";
                opts->rc_mode_id = VENC_RC_VBR;
            } else {
                *error = "invalid --rc-mode (expected cqp|cbr|vbr)";
                return false;
            }
        } else if (arg == "--qp") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, VENC_MAX_QP, &parsed)) {
                *error = "invalid --qp value";
                return false;
            }
            opts->qp = static_cast<uint32_t>(parsed);
        } else if (arg == "--gop-size") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, VENC_MAX_GOP_SIZE, &parsed)) {
                *error = "invalid --gop-size value";
                return false;
            }
            opts->gop_size = static_cast<uint32_t>(parsed);
        } else if (arg == "--profile") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 255, &parsed)) {
                *error = "invalid --profile value";
                return false;
            }
            opts->profile = static_cast<uint32_t>(parsed);
            opts->profile_set = true;
        } else if (arg == "--level") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 255, &parsed)) {
                *error = "invalid --level value";
                return false;
            }
            opts->level = static_cast<uint32_t>(parsed);
            opts->level_set = true;
        } else if (arg == "--in-nv12") {
            if (!need_value(&opts->input_path)) {
                return false;
            }
        } else if (arg == "--out") {
            if (!need_value(&opts->output_path)) {
                return false;
            }
            opts->have_output = true;
        } else if (arg == "--force-idr-every") {
            std::string value;
            if (!need_value(&value)) {
                return false;
            }
            uint64_t parsed = 0;
            if (!parse_u64(value, 1000000, &parsed)) {
                *error = "invalid --force-idr-every value";
                return false;
            }
            opts->force_idr_every = static_cast<uint32_t>(parsed);
        } else if (arg == "--inline") {
            std::string value;
            if (!need_value(&value) ||
                !parse_bool_flag(value, &opts->inline_mode)) {
                *error = "invalid --inline value";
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
            opts->timeout_ms = static_cast<int>(parsed);
        } else {
            *error = "unknown option: " + arg;
            return false;
        }
    }
    if (opts->socket_path.empty()) {
        *error = "--socket PATH is required";
        return false;
    }
    if ((opts->width % VENC_ALIGN) != 0 || (opts->height % VENC_ALIGN) != 0) {
        *error = "--width/--height must be 2x2 aligned";
        return false;
    }
    if (!opts->profile_set) {
        opts->profile = opts->codec_id == VENC_CODEC_AVC ? 100u : 1u;
    }
    if (!opts->level_set) {
        opts->level = opts->codec_id == VENC_CODEC_AVC ? 41u : 123u;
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

void fill_synthetic_nv12(std::vector<uint8_t>* frame, uint32_t width,
                         uint32_t height, uint64_t index) {
    const size_t y_size = static_cast<size_t>(width) * height;
    const size_t uv_rows = (height + 1u) / 2u;
    frame->resize(y_size + static_cast<size_t>(width) * uv_rows);
    uint8_t* y = frame->data();
    for (uint32_t row = 0; row < height; ++row) {
        for (uint32_t col = 0; col < width; ++col) {
            y[static_cast<size_t>(row) * width + col] =
                static_cast<uint8_t>((col * 3u + row * 5u +
                                      static_cast<uint32_t>(index) * 17u) &
                                     0xffu);
        }
    }
    uint8_t* uv = frame->data() + y_size;
    for (uint32_t row = 0; row < uv_rows; ++row) {
        for (uint32_t col = 0; col < width; ++col) {
            uv[static_cast<size_t>(row) * width + col] =
                static_cast<uint8_t>(0x80u ^
                                     ((col + row * 2u +
                                       static_cast<uint32_t>(index) * 7u) &
                                      0x1fu));
        }
    }
}

bool recv_ok_ack(int sock, uint32_t expected_ack, uint64_t expected_pts,
                 struct u2604_venc_ok_payload* ok_out, std::string* err,
                 bool* got_eos, std::deque<InputPacket>* pending_out) {
    if (got_eos != nullptr) {
        *got_eos = false;
    }
    for (;;) {
        struct u2604_venc_msg_hdr hdr;
        memset(&hdr, 0, sizeof(hdr));
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        char errbuf[192] = {0};
        const int rc = venc_recv_msg_alloc(sock, &hdr, &payload, &plen, &rfd,
                                           errbuf, sizeof(errbuf));
        if (rc != 0) {
            *err = std::string("recvmsg failed: ") + errbuf;
            venc_free_msg(payload);
            venc_close_fd(&rfd);
            return false;
        }
        if (rfd >= 0) {
            venc_close_fd(&rfd);
            *err = "unexpected SCM_RIGHTS fd on reply";
            venc_free_msg(payload);
            return false;
        }
        if (hdr.type == VENC_MSG_OK) {
            struct u2604_venc_ok_payload ok;
            memset(&ok, 0, sizeof(ok));
            if (plen < sizeof(ok)) {
                *err = "OK payload too short";
                venc_free_msg(payload);
                return false;
            }
            memcpy(&ok, payload, sizeof(ok));
            venc_free_msg(payload);
            if (ok.ack_type != expected_ack) {
                if (ok.ack_type == VENC_OK_FRAME && pending_out != nullptr) {
                    // A previous frame was acknowledged while we wait for a
                    // FLUSH/CLOSE ack; keep reading.
                    continue;
                }
                *err = "unexpected OK ack_type=" +
                       std::to_string(ok.ack_type) +
                       " expected=" + std::to_string(expected_ack);
                return false;
            }
            if (expected_ack == VENC_OK_FRAME && ok.pts_us != expected_pts) {
                *err = "FRAME ack pts mismatch";
                return false;
            }
            if (ok_out != nullptr) {
                *ok_out = ok;
            }
            return true;
        }
        if (hdr.type == VENC_MSG_BITSTREAM && pending_out != nullptr) {
            if (plen < sizeof(struct u2604_venc_bitstream_payload)) {
                *err = "BITSTREAM payload too short";
                venc_free_msg(payload);
                return false;
            }
            struct u2604_venc_bitstream_payload bp;
            memcpy(&bp, payload, sizeof(bp));
            InputPacket pkt;
            pkt.pts_us = bp.pts_us;
            pkt.flags = bp.flags;
            const size_t dlen = plen - sizeof(bp);
            const uint8_t* d =
                static_cast<const uint8_t*>(payload) + sizeof(bp);
            pkt.data.assign(d, d + dlen);
            pending_out->push_back(std::move(pkt));
            venc_free_msg(payload);
            continue;
        }
        if (hdr.type == VENC_MSG_EOS) {
            venc_free_msg(payload);
            if (got_eos != nullptr) {
                *got_eos = true;
            }
            if (expected_ack == VENC_OK_FLUSH ||
                expected_ack == VENC_OK_CLOSE) {
                continue;
            }
            *err = "unexpected EOS";
            return false;
        }
        if (hdr.type == VENC_MSG_ERROR) {
            struct u2604_venc_error_payload ep;
            memset(&ep, 0, sizeof(ep));
            const size_t copy_n = plen < sizeof(ep) ? plen : sizeof(ep);
            memcpy(&ep, payload, copy_n);
            ep.message[sizeof(ep.message) - 1] = '\0';
            venc_free_msg(payload);
            *err = "host ERROR code=" + std::to_string(ep.err_code) +
                   " msg=" + ep.message;
            return false;
        }
        venc_free_msg(payload);
        *err = "unexpected message type=" + std::to_string(hdr.type);
        return false;
    }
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

    const size_t y_size = static_cast<size_t>(opts.width) * opts.height;
    const size_t uv_rows = (opts.height + 1u) / 2u;
    const size_t packed_size = y_size + static_cast<size_t>(opts.width) * uv_rows;
    if (packed_size > VENC_MAX_FRAME_BYTES) {
        std::fprintf(stderr, "error: frame size exceeds protocol cap\n");
        return 1;
    }

    std::vector<uint8_t> input_file;
    size_t input_file_frames = 0;
    if (!opts.input_path.empty()) {
        if (!read_whole_file(opts.input_path, &input_file, &error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        if (input_file.size() < packed_size) {
            std::fprintf(stderr,
                         "error: --in-nv12 file too small (%zu < %zu packed "\
                         "NV12 bytes)\n",
                         input_file.size(), packed_size);
            return 1;
        }
        input_file_frames = input_file.size() / packed_size;
        if (!opts.frames_set) {
            opts.frames = std::min<uint64_t>(input_file_frames, 1000000u);
        }
    }

    const int sock = connect_unix_socket(opts.socket_path, opts.timeout_ms,
                                         &error);
    if (sock < 0) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    int out_fd = -1;
    if (opts.have_output) {
        out_fd = open(opts.output_path.c_str(),
                      O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out_fd < 0) {
            std::fprintf(stderr, "error: open(%s) failed: %s\n",
                         opts.output_path.c_str(), std::strerror(errno));
            close(sock);
            return 1;
        }
    }

    int memfd = -1;
    void* mem_map = nullptr;
    if (!opts.inline_mode) {
        memfd = make_memfd("u2604-venc-client");
        if (memfd < 0 ||
            ftruncate(memfd, static_cast<off_t>(packed_size)) != 0) {
            std::fprintf(stderr, "error: memfd_create/ftruncate failed: %s\n",
                         std::strerror(errno));
            if (memfd >= 0) {
                close(memfd);
            }
            close(sock);
            if (out_fd >= 0) {
                close(out_fd);
            }
            return 1;
        }
        mem_map = mmap(nullptr, packed_size, PROT_READ | PROT_WRITE,
                       MAP_SHARED, memfd, 0);
        if (mem_map == MAP_FAILED) {
            std::fprintf(stderr, "error: mmap memfd failed: %s\n",
                         std::strerror(errno));
            close(memfd);
            close(sock);
            if (out_fd >= 0) {
                close(out_fd);
            }
            return 1;
        }
    }

    // ---- OPEN ------------------------------------------------------------
    struct u2604_venc_open_payload op;
    memset(&op, 0, sizeof(op));
    op.codec = opts.codec_id;
    op.width = opts.width;
    op.height = opts.height;
    op.fps_num = opts.fps_num;
    op.fps_den = opts.fps_den;
    op.bitrate_bps = opts.bitrate_bps;
    op.rc_mode = opts.rc_mode_id;
    op.qp = opts.qp;
    op.gop_size = opts.gop_size;
    op.profile = opts.profile;
    op.level = opts.level;
    char errbuf[192] = {0};
    bool ok_proto = venc_send_msg(sock, VENC_MSG_OPEN, &op,
                                  static_cast<uint32_t>(sizeof(op)), -1, 0,
                                  errbuf, sizeof(errbuf)) == 0;
    if (!ok_proto) {
        std::fprintf(stderr, "error: send OPEN failed: %s\n", errbuf);
    }
    struct u2604_venc_ok_payload open_ok;
    memset(&open_ok, 0, sizeof(open_ok));
    bool open_success = false;
    if (ok_proto) {
        std::string perr;
        if (!recv_ok_ack(sock, VENC_OK_OPEN, 0, &open_ok, &perr, nullptr,
                         nullptr)) {
            std::fprintf(stderr, "error: OPEN failed: %s\n", perr.c_str());
        } else if (open_ok.fourcc != VENC_FOURCC_NV12 ||
                   open_ok.width != opts.width ||
                   open_ok.height != opts.height ||
                   open_ok.stride < opts.width ||
                   open_ok.slice_height < opts.height) {
            std::fprintf(stderr, "error: invalid OPEN ack\n");
        } else {
            open_success = true;
        }
    }

    uint64_t frame_acks = 0;
    uint64_t bitstreams = 0;
    uint64_t bytes = 0;
    uint64_t keyframes = 0;
    uint64_t config_flags = 0;
    uint64_t self_contained_keyframes = 0;
    uint64_t missing_ps_keyframes = 0;
    uint64_t bad_messages = 0;
    uint64_t unexpected_pts = 0;
    bool eos_seen = false;
    bool flush_ok = false;
    bool close_ok = false;
    bool recv_failed = false;
    std::string recv_error;
    std::set<uint64_t> submitted_pts;
    std::set<uint64_t> pts_with_output;
    std::deque<InputPacket> collected;

    const uint64_t pts_step = std::max<uint64_t>(
        1, (1000000ull * opts.fps_den) / opts.fps_num);

    auto process_collected = [&]() {
        while (!collected.empty()) {
            InputPacket pkt = std::move(collected.front());
            collected.pop_front();
            if (pkt.data.empty()) {
                ++bad_messages;
                continue;
            }
            if (!has_start_code_prefix(pkt.data.data(), pkt.data.size())) {
                ++bad_messages;
            }
            const std::vector<NalRange> nals = scan_annexb_nals(pkt.data);
            if (nals.empty()) {
                ++bad_messages;
            }
            if (submitted_pts.find(pkt.pts_us) == submitted_pts.end()) {
                ++unexpected_pts;
            } else {
                pts_with_output.insert(pkt.pts_us);
            }
            ++bitstreams;
            bytes += pkt.data.size();
            if ((pkt.flags & VENC_BS_FLAG_CONFIG) != 0) {
                ++config_flags;
            }
            if ((pkt.flags & VENC_BS_FLAG_KEYFRAME) != 0) {
                ++keyframes;
                if (contains_required_ps(opts.codec_id, nals)) {
                    ++self_contained_keyframes;
                } else {
                    ++missing_ps_keyframes;
                }
            }
            if (out_fd >= 0 && !pkt.data.empty()) {
                if (!write_all_fd(out_fd, pkt.data.data(), pkt.data.size())) {
                    recv_failed = true;
                    recv_error = "write --out failed";
                }
            }
        }
    };

    std::vector<uint8_t> synthetic;
    if (open_success) {
        for (uint64_t i = 0; i < opts.frames; ++i) {
            const uint8_t* frame_ptr = nullptr;
            if (!opts.input_path.empty()) {
                const size_t src_idx =
                    static_cast<size_t>(i % input_file_frames);
                frame_ptr = input_file.data() + src_idx * packed_size;
            } else {
                fill_synthetic_nv12(&synthetic, opts.width, opts.height, i);
                frame_ptr = synthetic.data();
            }
            const uint64_t pts = 1000000ull + i * pts_step;
            struct u2604_venc_encode_frame_payload fp;
            memset(&fp, 0, sizeof(fp));
            fp.pts_us = pts;
            fp.width = opts.width;
            fp.height = opts.height;
            fp.y_stride = opts.width;
            fp.uv_stride = opts.width;
            fp.uv_offset = static_cast<uint32_t>(y_size);
            fp.flags = (opts.force_idr_every > 0 &&
                        (i % opts.force_idr_every) == 0)
                           ? VENC_FRAME_FLAG_FORCE_IDR
                           : 0;

            int send_rc = 0;
            if (opts.inline_mode) {
                fp.inline_size = static_cast<uint32_t>(packed_size);
                fp.fd_size = 0;
                std::vector<uint8_t> payload(sizeof(fp) + packed_size);
                memcpy(payload.data(), &fp, sizeof(fp));
                memcpy(payload.data() + sizeof(fp), frame_ptr, packed_size);
                send_rc = venc_send_msg(
                    sock, VENC_MSG_ENCODE_FRAME, payload.data(),
                    static_cast<uint32_t>(payload.size()), -1, 0, errbuf,
                    sizeof(errbuf));
            } else {
                fp.fd_size = packed_size;
                fp.inline_size = 0;
                memcpy(mem_map, frame_ptr, packed_size);
                send_rc = venc_send_msg(
                    sock, VENC_MSG_ENCODE_FRAME, &fp,
                    static_cast<uint32_t>(sizeof(fp)), memfd, 0, errbuf,
                    sizeof(errbuf));
            }
            if (send_rc != 0) {
                recv_failed = true;
                recv_error = std::string("send ENCODE_FRAME failed: ") + errbuf;
                break;
            }
            submitted_pts.insert(pts);
            std::string perr;
            if (!recv_ok_ack(sock, VENC_OK_FRAME, pts, nullptr, &perr, nullptr,
                             &collected)) {
                recv_failed = true;
                recv_error = "frame ack failed: " + perr;
                break;
            }
            ++frame_acks;
            process_collected();
            if (recv_failed) {
                break;
            }
        }
    }

    if (open_success && !recv_failed) {
        if (venc_send_msg(sock, VENC_MSG_FLUSH, nullptr, 0, -1, 0, errbuf,
                          sizeof(errbuf)) != 0) {
            recv_failed = true;
            recv_error = std::string("send FLUSH failed: ") + errbuf;
        } else {
            std::string perr;
            for (;;) {
                struct u2604_venc_msg_hdr hdr;
                memset(&hdr, 0, sizeof(hdr));
                void* payload = nullptr;
                uint32_t plen = 0;
                int rfd = -1;
                char rerr[192] = {0};
                const int rc = venc_recv_msg_alloc(sock, &hdr, &payload, &plen,
                                                   &rfd, rerr, sizeof(rerr));
                if (rc != 0) {
                    recv_failed = true;
                    recv_error = std::string("flush recv failed: ") + rerr;
                    venc_free_msg(payload);
                    venc_close_fd(&rfd);
                    break;
                }
                if (rfd >= 0) {
                    venc_close_fd(&rfd);
                    recv_failed = true;
                    recv_error = "unexpected fd during FLUSH";
                    venc_free_msg(payload);
                    break;
                }
                if (hdr.type == VENC_MSG_BITSTREAM) {
                    if (plen < sizeof(struct u2604_venc_bitstream_payload)) {
                        ++bad_messages;
                    } else {
                        struct u2604_venc_bitstream_payload bp;
                        memcpy(&bp, payload, sizeof(bp));
                        InputPacket pkt;
                        pkt.pts_us = bp.pts_us;
                        pkt.flags = bp.flags;
                        const size_t dlen = plen - sizeof(bp);
                        const uint8_t* d =
                            static_cast<const uint8_t*>(payload) + sizeof(bp);
                        pkt.data.assign(d, d + dlen);
                        collected.push_back(std::move(pkt));
                    }
                    venc_free_msg(payload);
                    continue;
                }
                if (hdr.type == VENC_MSG_OK && plen >= sizeof(struct u2604_venc_ok_payload)) {
                    struct u2604_venc_ok_payload ok;
                    memcpy(&ok, payload, sizeof(ok));
                    venc_free_msg(payload);
                    if (ok.ack_type == VENC_OK_FLUSH) {
                        flush_ok = true;
                    } else if (ok.ack_type != VENC_OK_FRAME) {
                        recv_failed = true;
                        recv_error = "unexpected OK during FLUSH";
                        break;
                    }
                    continue;
                }
                if (hdr.type == VENC_MSG_EOS) {
                    venc_free_msg(payload);
                    eos_seen = true;
                    break;
                }
                if (hdr.type == VENC_MSG_ERROR && plen >= sizeof(uint32_t)) {
                    struct u2604_venc_error_payload ep;
                    memset(&ep, 0, sizeof(ep));
                    const size_t n = plen < sizeof(ep) ? plen : sizeof(ep);
                    memcpy(&ep, payload, n);
                    ep.message[sizeof(ep.message) - 1] = '\0';
                    venc_free_msg(payload);
                    recv_failed = true;
                    recv_error = "host ERROR code=" + std::to_string(ep.err_code) +
                                 " msg=" + ep.message;
                    break;
                }
                venc_free_msg(payload);
                recv_failed = true;
                recv_error = "unexpected message during FLUSH type=" +
                             std::to_string(hdr.type);
                break;
            }
            process_collected();
        }
    }

    if (open_success && !recv_failed) {
        if (venc_send_msg(sock, VENC_MSG_CLOSE, nullptr, 0, -1, 0, errbuf,
                          sizeof(errbuf)) != 0) {
            recv_failed = true;
            recv_error = std::string("send CLOSE failed: ") + errbuf;
        } else {
            std::string perr;
            if (!recv_ok_ack(sock, VENC_OK_CLOSE, 0, nullptr, &perr, nullptr,
                             &collected)) {
                recv_failed = true;
                recv_error = "CLOSE ack failed: " + perr;
            } else {
                close_ok = true;
            }
            process_collected();
        }
    }

    close(sock);
    if (out_fd >= 0) {
        close(out_fd);
    }
    if (mem_map != nullptr) {
        munmap(mem_map, packed_size);
    }
    if (memfd >= 0) {
        close(memfd);
    }
    const size_t fds_after = count_open_fds();
    const size_t fd_leaks = fds_after > fds_before ? fds_after - fds_before : 0;

    const uint64_t frames_with_output = pts_with_output.size();
    const bool ok = open_success && !recv_failed &&
                    frame_acks == opts.frames && eos_seen && flush_ok &&
                    close_ok && fd_leaks == 0 && bad_messages == 0 &&
                    unexpected_pts == 0 && missing_ps_keyframes == 0 &&
                    frames_with_output == opts.frames && bitstreams > 0 &&
                    bytes > 0;
    if (!recv_error.empty()) {
        std::fprintf(stderr, "error: %s\n", recv_error.c_str());
    }
    if (missing_ps_keyframes > 0) {
        std::fprintf(stderr,
                     "error: %llu keyframe(s) missing SPS/PPS/VPS\n",
                     static_cast<unsigned long long>(missing_ps_keyframes));
    }
    if (fd_leaks > 0) {
        std::fprintf(stderr, "error: client leaked %zu fd(s)\n", fd_leaks);
    }

    std::cout << std::fixed << std::setprecision(3)
              << "codec=" << opts.codec << "\n"
              << "width=" << opts.width << "\n"
              << "height=" << opts.height << "\n"
              << "frames=" << opts.frames << "\n"
              << "frame_acks=" << frame_acks << "\n"
              << "frames_with_output=" << frames_with_output << "\n"
              << "bitstreams=" << bitstreams << "\n"
              << "bytes=" << bytes << "\n"
              << "keyframes=" << keyframes << "\n"
              << "config_flags=" << config_flags << "\n"
              << "self_contained_keyframes=" << self_contained_keyframes << "\n"
              << "missing_ps_keyframes=" << missing_ps_keyframes << "\n"
              << "bad_messages=" << bad_messages << "\n"
              << "unexpected_pts=" << unexpected_pts << "\n"
              << "open_stride=" << open_ok.stride << "\n"
              << "open_slice_height=" << open_ok.slice_height << "\n"
              << "input_mode=" << (opts.inline_mode ? "inline" : "fd") << "\n"
              << "eos=" << (eos_seen ? 1 : 0) << "\n"
              << "flush_ok=" << (flush_ok ? 1 : 0) << "\n"
              << "close_ok=" << (close_ok ? 1 : 0) << "\n"
              << "fd_leaks=" << fd_leaks << "\n"
              << "ok=" << (ok ? 1 : 0) << "\n";
    return ok ? 0 : 1;
}
