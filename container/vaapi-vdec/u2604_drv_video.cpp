// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// u2604_drv_video.cpp - Clean-room pure-userspace VA-API 1.23 backend driver
// (u2604) bridging Linux container libva callers to the T74 Phase 1
// u2604-vdecd XRING O1 zero-copy DMA-BUF hardware decode bridge.
//
// Exports __vaDriverInit_1_23 and __vaDriverInit_1_22.  All other symbols
// are hidden (-fvisibility=hidden).

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <va/va.h>
#include <va/va_backend.h>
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
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <unistd.h>

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

#ifndef VDEC_OPEN_FLAG_LOW_LATENCY
#define VDEC_OPEN_FLAG_LOW_LATENCY 1u
#endif

namespace {

using namespace u2604;

constexpr int kSyncTimeoutMs = 5000;
constexpr int kEncodeTimeoutMs = 10000;
constexpr uint32_t kMaxPictureDim = 16384u;
constexpr uint32_t kMaxEncodeDim = VENC_MAX_WIDTH;
constexpr size_t kMaxBufferBytes = 64u * 1024u * 1024u;
constexpr uint32_t kLeaseEvictThreshold = 5u;
constexpr uint64_t kPtsBase = 1ull << 32;

inline bool vaapi_trace_enabled();

struct DmaBufSync {
    uint64_t flags;
};

constexpr uint64_t kDmaBufSyncRead = 1ull << 0;
constexpr uint64_t kDmaBufSyncWrite = 2ull << 0;
constexpr uint64_t kDmaBufSyncStart = 0ull << 2;
constexpr uint64_t kDmaBufSyncEnd = 1ull << 2;

// Linux dma-heap allocation ABI (include/uapi/linux/dma-heap.h).
#ifndef DMA_HEAP_IOCTL_ALLOC
struct dma_heap_allocation_data {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define DMA_HEAP_IOCTL_ALLOC \
    _IOWR('H', 0x0, struct dma_heap_allocation_data)
#endif

int dma_buf_sync(int fd, uint64_t flags) {
    if (fd < 0) {
        return -1;
    }
    struct DmaBufSync arg;
    arg.flags = flags;
    return ioctl(fd, _IOW('b', 0, struct DmaBufSync), &arg);
}

int make_memfd(const char* name) {
#ifdef SYS_memfd_create
    const int fd = static_cast<int>(
        syscall(SYS_memfd_create, name, static_cast<unsigned int>(MFD_CLOEXEC)));
    if (fd >= 0) {
        return fd;
    }
#else
    (void)name;
#endif
    return -1;
}

// Allocate a persistent NV12 backing buffer: try /dev/dma_heap/system,
// /dev/dma_heap/system-uncached, then fall back to memfd_create() for PC
// hosts without a dma-heap device.
int alloc_persistent_dmabuf(size_t size, bool* is_dmabuf = nullptr) {
    if (is_dmabuf != nullptr) {
        *is_dmabuf = false;
    }
    if (size == 0 || size > static_cast<size_t>(UINT32_MAX)) {
        return -1;
    }
    static const char* const kHeaps[] = {
        "/dev/dma_heap/system",
        "/dev/dma_heap/system-uncached",
    };
    for (const char* heap : kHeaps) {
        const int heap_fd = open(heap, O_RDONLY | O_CLOEXEC);
        if (heap_fd < 0) {
            continue;
        }
        struct dma_heap_allocation_data data;
        std::memset(&data, 0, sizeof(data));
        data.len = static_cast<uint64_t>(size);
        data.fd_flags = static_cast<uint32_t>(O_RDWR | O_CLOEXEC);
        data.heap_flags = 0;
        const int rc = ioctl(heap_fd, DMA_HEAP_IOCTL_ALLOC, &data);
        close(heap_fd);
        if (rc == 0 && data.fd < 0x80000000u) {
            if (is_dmabuf != nullptr) {
                *is_dmabuf = true;
            }
            return static_cast<int>(data.fd);
        }
    }
    const int fd = make_memfd("u2604-vaapi-surf");
    if (fd < 0) {
        return -1;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

uint32_t align_up_u32(uint32_t value, uint32_t align) {
    if (align == 0) {
        return value;
    }
    return (value + align - 1u) & ~(align - 1u);
}

#ifndef DRM_FORMAT_P010
#define DRM_FORMAT_P010 fourcc_code('P', '0', '1', '0')
#endif
#ifndef DRM_FORMAT_R16
#define DRM_FORMAT_R16 fourcc_code('R', '1', '6', ' ')
#endif
#ifndef DRM_FORMAT_GR1616
#define DRM_FORMAT_GR1616 fourcc_code('G', 'R', '3', '2')
#endif

bool av1_enabled() {
    const char* env = std::getenv("U2604_VAAPI_ENABLE_AV1");
    return env != nullptr && std::strcmp(env, "1") == 0;
}

bool p010_enabled() {
    const char* env = std::getenv("U2604_VAAPI_ENABLE_P010");
    return env != nullptr && std::strcmp(env, "1") == 0;
}

bool venc_kill_switch() {
    const char* env = std::getenv("U2604_VAAPI_ENABLE_ENC");
    return env != nullptr && std::strcmp(env, "0") == 0;
}

std::string venc_socket_path() {
    const char* env = std::getenv("U2604_VENC_SOCK");
    if (env != nullptr && env[0] != '\0') {
        return std::string(env);
    }
    return std::string("/opt/mb-sock/venc.sock");
}

bool venc_available() {
    if (venc_kill_switch()) {
        return false;
    }
    const char* env = std::getenv("U2604_VENC_SOCK");
    if (env != nullptr && env[0] != '\0') {
        return true;
    }
    struct stat st;
    return stat("/opt/mb-sock/venc.sock", &st) == 0;
}

bool encode_profile_supported(VAProfile profile) {
    switch (profile) {
        case VAProfileH264ConstrainedBaseline:
        case VAProfileH264Main:
        case VAProfileH264High:
        case VAProfileHEVCMain:
            return true;
        default:
            return false;
    }
}

bool profile_supported(VAProfile profile) {
    switch (profile) {
        case VAProfileH264ConstrainedBaseline:
        case VAProfileH264Main:
        case VAProfileH264High:
        case VAProfileHEVCMain:
        case VAProfileVP9Profile0:
            return true;
        case VAProfileHEVCMain10:
            return p010_enabled();
        case VAProfileAV1Profile0:
            return av1_enabled();
        default:
            return false;
    }
}

const VAProfile kSupportedProfiles[] = {
    VAProfileH264ConstrainedBaseline,
    VAProfileH264Main,
    VAProfileH264High,
    VAProfileHEVCMain,
    VAProfileHEVCMain10,
    VAProfileVP9Profile0,
    VAProfileAV1Profile0,
};

enum class CodecKind {
    H264,
    HEVC,
    VP9,
    AV1,
};

bool codec_for_profile(VAProfile profile, CodecKind* out) {
    if (out == nullptr) {
        return false;
    }
    switch (profile) {
        case VAProfileH264ConstrainedBaseline:
        case VAProfileH264Main:
        case VAProfileH264High:
            *out = CodecKind::H264;
            return true;
        case VAProfileHEVCMain:
        case VAProfileHEVCMain10:
            *out = CodecKind::HEVC;
            return true;
        case VAProfileVP9Profile0:
            *out = CodecKind::VP9;
            return true;
        case VAProfileAV1Profile0:
            *out = CodecKind::AV1;
            return true;
        default:
            return false;
    }
}

uint32_t vdec_codec_id(CodecKind kind) {
    switch (kind) {
        case CodecKind::H264:
            return VDEC_CODEC_AVC;
        case CodecKind::HEVC:
            return VDEC_CODEC_HEVC;
        case CodecKind::VP9:
            return VDEC_CODEC_VP9;
        case CodecKind::AV1:
            return VDEC_CODEC_AV1;
    }
    return VDEC_CODEC_AVC;
}

// ---------------------------------------------------------------------------
// Driver data structures
// ---------------------------------------------------------------------------

struct Config {
    VAProfile profile = VAProfileNone;
    VAEntrypoint entrypoint = VAEntrypointVLD;
    uint32_t rate_control = VA_RC_VBR;
    std::vector<VAConfigAttrib> attribs;
};

struct Buffer {
    uint32_t id = 0;
    VABufferType type = VABufferType(0);
    unsigned int elem_size = 0;
    unsigned int num_elements = 0;
    std::vector<uint8_t> data;  // CPU-backed storage
    bool derived_image = false;
    int image_fd = -1;
    uint64_t image_size = 0;
    void* mapped_ptr = nullptr;
    size_t mapped_len = 0;
    int map_count = 0;
    bool writable = false;  // derived image mapped read/write (encode input)
    bool coded = false;     // VAEncCodedBufferType
    bool coded_ready = false;
    bool coded_error = false;
    uint64_t coded_pts = 0;
    std::vector<uint8_t> coded_payload;
    std::vector<uint8_t> coded_map_bytes;
    VACodedBufferSegment coded_segment {};
};

struct Image {
    uint32_t id = 0;
    uint32_t buffer_id = 0;
    bool derived = false;
    uint32_t fourcc = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t num_planes = 0;
    uint32_t pitches[3] = {0, 0, 0};
    uint32_t offsets[3] = {0, 0, 0};
    uint32_t data_size = 0;
};

struct Surface {
    VASurfaceID id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;

    bool has_frame = false;
    bool waiting = false;
    bool error = false;
    uint64_t generation = 0;
    uint32_t owner_ctx = 0;

    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    uint32_t stride = 0;
    uint32_t slice_height = 0;
    uint32_t y_offset = 0;
    uint32_t uv_offset = 0;
    uint64_t dmabuf_size = 0;

    int dmabuf_fd = -1;
    uint64_t vdec_frame_id = 0;
    uint64_t lease_seq = 0;
    bool synced = false;
    bool exported = false;

    int local_fd = -1;
    uint64_t local_size = 0;
    int pinned_fd = -1;  // dup of dmabuf_fd after vaSyncSurface

    // Persistent pre-exported CPU/GPU-shared DMA-BUF (Chromium VaapiVideoDecoder
    // exports a DRM_PRIME_2 surface before vaBeginPicture and renders into it).
    int persistent_fd = -1;
    void* persistent_map = nullptr;
    size_t persistent_size = 0;
    uint32_t persistent_stride = 0;
    uint32_t persistent_slice_h = 0;
    bool persistent_is_dmabuf = false;
    bool is_p010 = false;
};

struct PendingPic {
    uint32_t ctx_id = 0;
    uint32_t surface_id = VA_INVALID_SURFACE;
    uint64_t surface_gen = 0;
    uint64_t pts_us = 0;
};

struct Context {
    struct SliceEntry {
        bool has_param = false;
        std::vector<uint8_t> param_raw;
        bool has_data = false;
        std::vector<uint8_t> data;
        uint32_t data_offset = 0;
        uint32_t data_size = 0;
        uint32_t data_flag = 0;
    };

    uint32_t id = 0;
    VAProfile profile = VAProfileNone;
    CodecKind codec = CodecKind::H264;
    uint32_t width = 0;
    uint32_t height = 0;
    int sock_fd = -1;
    std::mutex send_mu;
    std::thread rx_thread;
    bool rx_started = false;
    bool stop = false;
    bool open_sent = false;
    bool open_ok = false;
    bool failed = false;
    bool eos = false;
    bool eos_sent = false;
    uint64_t last_submit_seq = 0;
    uint32_t active_leases = 0;
    uint32_t open_width = 0;
    uint32_t open_height = 0;
    uint32_t open_stride = 0;
    uint32_t open_slice_height = 0;
    std::string error_msg;

    bool in_picture = false;
    VASurfaceID render_target = VA_INVALID_SURFACE;
    uint64_t render_gen = 0;
    bool have_pp = false;
    std::vector<uint8_t> pp_raw;
    bool have_iq = false;
    std::vector<uint8_t> iq_raw;
    std::vector<SliceEntry> slices;

    std::unordered_map<uint64_t, PendingPic> pending;
    std::deque<uint64_t> pending_order;

    bool have_ps = false;
    std::vector<uint8_t> last_csd;
    bool first_picture = true;
    uint64_t next_pts = kPtsBase;

    // ---- Encode state (VAEntrypointEncSlice) -----------------------------
    bool is_encode = false;
    uint32_t enc_rate_control = VA_RC_VBR;
    uint64_t enc_next_pts = 1;
    uint64_t enc_frame_index = 0;
    bool enc_open_sent = false;
    bool enc_open_ok = false;
    bool enc_failed = false;
    std::string enc_error_msg;
    uint32_t enc_open_width = 0;
    uint32_t enc_open_height = 0;
    uint32_t enc_open_stride = 0;
    uint32_t enc_open_slice_height = 0;
    bool enc_first_frame = true;
    bool enc_have_seq = false;
    std::vector<uint8_t> enc_seq_raw;
    bool enc_have_pic = false;
    std::vector<uint8_t> enc_pic_raw;
    bool enc_have_slice = false;
    std::vector<uint8_t> enc_slice_raw;
    bool enc_have_misc_rc = false;
    uint32_t enc_bitrate_bps = 0;
    uint32_t enc_rc_initial_qp = 0;
    bool enc_have_misc_fps = false;
    uint32_t enc_fps_num = 0;
    uint32_t enc_fps_den = 0;
    uint32_t enc_coded_buf = VA_INVALID_ID;
    uint32_t enc_coded_buf_rendered = VA_INVALID_ID;
    std::unordered_map<uint64_t, uint32_t> enc_pending;
};

struct DriverState {
    std::mutex mu;
    std::condition_variable cv;
    uint32_t next_id = 1;
    std::unordered_map<uint32_t, Config> configs;
    std::unordered_map<uint32_t, std::shared_ptr<Context>> contexts;
    std::unordered_map<uint32_t, Surface> surfaces;
    std::unordered_map<uint32_t, Buffer> buffers;
    std::unordered_map<uint32_t, Image> images;
    uint64_t lease_counter = 1;
};

struct ReleaseItem {
    std::shared_ptr<Context> ctx;
    uint64_t frame_id = 0;
};

DriverState* get_state(VADriverContextP ctx) {
    if (ctx == nullptr || ctx->pDriverData == nullptr) {
        return nullptr;
    }
    return static_cast<DriverState*>(ctx->pDriverData);
}

uint32_t alloc_id_locked(DriverState* st) {
    uint32_t id = st->next_id++;
    if (id == 0 || id == VA_INVALID_ID) {
        st->next_id = 2;
        id = 1;
    }
    return id;
}

std::shared_ptr<Context> get_context(DriverState* st, VAContextID id) {
    auto it = st->contexts.find(id);
    if (it == st->contexts.end()) {
        return nullptr;
    }
    return it->second;
}

// ---------------------------------------------------------------------------
// Socket / DMA-BUF helpers
// ---------------------------------------------------------------------------

int connect_vdec_socket() {
    const char* env = std::getenv("U2604_VDEC_SOCKET");
    std::string path = (env != nullptr && env[0] != '\0') ? env : "/opt/mb-sock/vdec.sock";
    if (path.size() >= sizeof(((struct sockaddr_un*)nullptr)->sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const socklen_t addr_len =
        static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + path.size() + 1);
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), addr_len) != 0) {
        const int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int connect_venc_socket() {
    const std::string path = venc_socket_path();
    if (path.size() >= sizeof(((struct sockaddr_un*)nullptr)->sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const socklen_t addr_len =
        static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) +
                               path.size() + 1);
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), addr_len) != 0) {
        const int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

void send_release_frame_ctx(Context* ctx, uint64_t frame_id) {
    if (ctx == nullptr || frame_id == 0 || ctx->sock_fd < 0) {
        return;
    }
    struct u2604_vdec_release_frame_payload rp;
    std::memset(&rp, 0, sizeof(rp));
    rp.frame_id = frame_id;
    char errbuf[128] = {0};
    std::lock_guard<std::mutex> lk(ctx->send_mu);
    (void)vdec_send_msg(ctx->sock_fd, VDEC_MSG_RELEASE_FRAME, &rp,
                        static_cast<uint32_t>(sizeof(rp)), -1, 0, errbuf,
                        sizeof(errbuf));
}

void send_releases(const std::vector<ReleaseItem>& releases) {
    for (const ReleaseItem& item : releases) {
        send_release_frame_ctx(item.ctx.get(), item.frame_id);
    }
}

int copy_fd_to_memfd(int src_fd, uint64_t size) {
    if (src_fd < 0 || size == 0 || size > static_cast<uint64_t>(SIZE_MAX)) {
        return -1;
    }
    const size_t len = static_cast<size_t>(size);
    (void)dma_buf_sync(src_fd, kDmaBufSyncStart | kDmaBufSyncRead);
    void* src = mmap(nullptr, len, PROT_READ, MAP_SHARED, src_fd, 0);
    if (src == MAP_FAILED) {
        (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        return -1;
    }
    const int dst = make_memfd("u2604-vdec-fallback");
    if (dst < 0) {
        munmap(src, len);
        (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        return -1;
    }
    if (ftruncate(dst, static_cast<off_t>(size)) != 0) {
        close(dst);
        munmap(src, len);
        (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        return -1;
    }
    void* dst_map = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, dst, 0);
    if (dst_map == MAP_FAILED) {
        close(dst);
        munmap(src, len);
        (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        return -1;
    }
    std::memcpy(dst_map, src, len);
    munmap(dst_map, len);
    munmap(src, len);
    (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
    return dst;
}

void release_surface_lease_locked(DriverState* st, Surface& surface,
                                  std::vector<ReleaseItem>& releases) {
    if (surface.dmabuf_fd >= 0) {
        close(surface.dmabuf_fd);
        surface.dmabuf_fd = -1;
    }
    if (surface.vdec_frame_id != 0) {
        const uint32_t owner = surface.owner_ctx;
        const uint64_t frame_id = surface.vdec_frame_id;
        surface.vdec_frame_id = 0;
        surface.owner_ctx = 0;
        surface.lease_seq = 0;
        if (owner != 0) {
            auto cit = st->contexts.find(owner);
            if (cit != st->contexts.end()) {
                if (cit->second->active_leases > 0) {
                    --cit->second->active_leases;
                }
                releases.push_back(ReleaseItem{cit->second, frame_id});
            }
        }
    }
    surface.lease_seq = 0;
    surface.owner_ctx = 0;
}

// Evict the oldest active u2604-vdecd lease owned by ctx.  When the surface
// has not been exported, its NV12 bytes are first copied into a local memfd so
// late vaExportSurfaceHandle / vaDeriveImage calls still succeed.
bool evict_one_lease_locked(DriverState* st, const std::shared_ptr<Context>& ctx,
                            std::vector<ReleaseItem>& releases) {
    Surface* victim = nullptr;
    for (auto& kv : st->surfaces) {
        Surface& s = kv.second;
        if (s.owner_ctx != ctx->id || s.vdec_frame_id == 0 || s.dmabuf_fd < 0) {
            continue;
        }
        if (victim == nullptr || s.lease_seq < victim->lease_seq) {
            victim = &s;
        }
    }
    if (victim == nullptr) {
        return false;
    }
    const bool direct_release =
        victim->exported || (victim->synced && victim->pinned_fd >= 0);
    if (!direct_release && victim->local_fd < 0 && victim->dmabuf_fd >= 0) {
        const int fallback_fd = copy_fd_to_memfd(victim->dmabuf_fd, victim->dmabuf_size);
        if (fallback_fd >= 0) {
            victim->local_fd = fallback_fd;
            victim->local_size = victim->dmabuf_size;
        }
    }
    close(victim->dmabuf_fd);
    victim->dmabuf_fd = -1;
    const uint64_t frame_id = victim->vdec_frame_id;
    victim->vdec_frame_id = 0;
    victim->lease_seq = 0;
    victim->owner_ctx = 0;
    if (ctx->active_leases > 0) {
        --ctx->active_leases;
    }
    if (frame_id != 0) {
        releases.push_back(ReleaseItem{ctx, frame_id});
    }
    return true;
}

void clear_picture_state(Context& c) {
    c.in_picture = false;
    c.render_target = VA_INVALID_SURFACE;
    c.render_gen = 0;
    c.have_pp = false;
    c.pp_raw.clear();
    c.have_iq = false;
    c.iq_raw.clear();
    c.slices.clear();
    c.enc_have_pic = false;
    c.enc_pic_raw.clear();
    c.enc_have_slice = false;
    c.enc_slice_raw.clear();
    c.enc_coded_buf = VA_INVALID_ID;
    c.enc_coded_buf_rendered = VA_INVALID_ID;
}

void mark_pending_error_locked(DriverState* st, Context& ctx) {
    for (const auto& kv : ctx.pending) {
        auto sit = st->surfaces.find(kv.second.surface_id);
        if (sit != st->surfaces.end() &&
            sit->second.generation == kv.second.surface_gen) {
            sit->second.waiting = false;
            sit->second.error = true;
        }
    }
    ctx.pending.clear();
    ctx.pending_order.clear();
}

void remove_pending_for_surface_locked(Context& ctx, VASurfaceID surface_id) {
    for (auto it = ctx.pending.begin(); it != ctx.pending.end();) {
        if (it->second.surface_id == surface_id) {
            it = ctx.pending.erase(it);
        } else {
            ++it;
        }
    }
    std::deque<uint64_t> filtered;
    for (uint64_t key : ctx.pending_order) {
        if (ctx.pending.find(key) != ctx.pending.end()) {
            filtered.push_back(key);
        }
    }
    ctx.pending_order.swap(filtered);
}

// Copy decoded NV12 pixels from an incoming u2604-vdecd DMA-BUF into the
// surface's persistent pre-exported buffer, keeping the exported fd stable.
bool copy_frame_to_persistent(Surface& s, int src_fd, uint64_t src_size,
                              uint32_t src_w, uint32_t src_h,
                              uint32_t src_stride, uint32_t src_slice_h,
                              uint32_t src_y_off, uint32_t src_uv_off) {
    (void)src_w;
    if (s.persistent_fd < 0 || s.persistent_map == nullptr ||
        src_fd < 0 || src_stride == 0 || src_slice_h == 0) {
        return false;
    }
    uint64_t map_len = src_size;
    const uint64_t src_y_bytes =
        static_cast<uint64_t>(src_stride) * src_slice_h;
    const uint64_t src_uv_bytes =
        static_cast<uint64_t>(src_stride) * ((src_slice_h + 1u) / 2u);
    if (map_len == 0) {
        map_len = src_y_bytes + src_uv_bytes;
    }
    if (map_len == 0 || map_len > static_cast<uint64_t>(SIZE_MAX)) {
        return false;
    }
    uint32_t src_uv = src_uv_off;
    if (src_uv == 0) {
        src_uv = static_cast<uint32_t>(
            std::min<uint64_t>(src_y_bytes, 0xffffffffull));
    }
    (void)dma_buf_sync(src_fd, kDmaBufSyncStart | kDmaBufSyncRead);
    void* src_map = mmap(nullptr, static_cast<size_t>(map_len), PROT_READ,
                         MAP_SHARED, src_fd, 0);
    if (src_map == MAP_FAILED) {
        (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        return false;
    }
    Nv12CopyParams cp;
    cp.src = static_cast<const uint8_t*>(src_map);
    cp.src_size = static_cast<size_t>(map_len);
    cp.src_h = src_h;
    cp.src_stride = src_stride;
    cp.src_slice_h = src_slice_h;
    cp.src_y_off = src_y_off;
    cp.src_uv_off = src_uv;
    cp.dst = static_cast<uint8_t*>(s.persistent_map);
    cp.dst_size = s.persistent_size;
    cp.dst_stride = s.persistent_stride;
    cp.dst_slice_h = s.persistent_slice_h;

    if (s.persistent_is_dmabuf) {
        (void)dma_buf_sync(s.persistent_fd,
                           kDmaBufSyncStart | kDmaBufSyncWrite);
    }
    const bool ok = (copy_nv12_planes(cp) != Nv12CopyPath::Failed);
    if (s.persistent_is_dmabuf) {
        (void)dma_buf_sync(s.persistent_fd, kDmaBufSyncEnd | kDmaBufSyncWrite);
    }
    munmap(src_map, static_cast<size_t>(map_len));
    (void)dma_buf_sync(src_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
    return ok;
}

bool ensure_persistent_surface(Surface& s) {
    if (s.persistent_fd >= 0) {
        return true;
    }
    if (s.width == 0 || s.height == 0) {
        return false;
    }
    const bool p010 = s.is_p010 || (s.format == VA_RT_FORMAT_YUV420_10);
    const uint32_t bpp = p010 ? 2u : 1u;
    const uint32_t stride = align_up_u32(s.width * bpp, 64u);
    const uint32_t slice_h = align_up_u32(s.height, 16u);
    const uint64_t y_bytes = static_cast<uint64_t>(stride) * slice_h;
    const uint64_t uv_bytes = y_bytes / 2u;
    uint64_t size = y_bytes + uv_bytes;
    if (size == 0) {
        return false;
    }
    size = (size + 4095ull) & ~4095ull;
    if (size > 0xffffffffull || size > static_cast<uint64_t>(SIZE_MAX)) {
        return false;
    }
    bool is_dmabuf = false;
    const int fd = alloc_persistent_dmabuf(static_cast<size_t>(size), &is_dmabuf);
    if (fd < 0) {
        return false;
    }
    void* map = mmap(nullptr, static_cast<size_t>(size),
                     PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return false;
    }
    if (is_dmabuf) {
        (void)dma_buf_sync(fd, kDmaBufSyncStart | kDmaBufSyncWrite);
    }
    if (p010) {
        // 10-bit limited-range black (64 << 6 = 0x1000) and neutral chroma (512 << 6 = 0x8000).
        uint16_t* y16 = static_cast<uint16_t*>(map);
        const size_t y_samples = static_cast<size_t>(y_bytes / 2u);
        for (size_t i = 0; i < y_samples; ++i) {
            y16[i] = 0x1000u;
        }
        uint16_t* uv16 = y16 + y_samples;
        const size_t uv_samples = static_cast<size_t>(uv_bytes / 2u);
        for (size_t i = 0; i < uv_samples; ++i) {
            uv16[i] = 0x8000u;
        }
    } else {
        std::memset(map, 0x10, static_cast<size_t>(y_bytes));
        std::memset(static_cast<uint8_t*>(map) + y_bytes, 0x80,
                    static_cast<size_t>(uv_bytes));
    }
    if (is_dmabuf) {
        (void)dma_buf_sync(fd, kDmaBufSyncEnd | kDmaBufSyncWrite);
    }
    s.persistent_fd = fd;
    s.persistent_map = map;
    s.persistent_size = static_cast<size_t>(size);
    s.persistent_stride = stride;
    s.persistent_slice_h = slice_h;
    s.persistent_is_dmabuf = is_dmabuf;
    s.is_p010 = p010;
    return true;
}

// ---------------------------------------------------------------------------
// Receiver thread
// ---------------------------------------------------------------------------

void handle_frame_message(DriverState* st, const std::shared_ptr<Context>& ctx,
                          const void* payload, uint32_t plen, int rfd) {
    struct u2604_vdec_frame_payload fp;
    std::memset(&fp, 0, sizeof(fp));
    if (payload == nullptr || plen < sizeof(fp) || rfd < 0) {
        if (rfd >= 0) {
            close(rfd);
        }
        return;
    }
    std::memcpy(&fp, payload, sizeof(fp));

    std::vector<ReleaseItem> releases;
    bool close_rfd = false;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (ctx->stop) {
            close_rfd = true;
            if (fp.frame_id != 0) {
                releases.push_back(ReleaseItem{ctx, fp.frame_id});
            }
        } else {
            const uint64_t key = static_cast<uint64_t>(fp.pts_us);
            auto pit = ctx->pending.find(key);
            if (pit != ctx->pending.end()) {
                auto oit = std::find(ctx->pending_order.begin(),
                                     ctx->pending_order.end(), key);
                if (oit != ctx->pending_order.end()) {
                    ctx->pending_order.erase(oit);
                }
            } else if (fp.pts_us > 0 && key >= kPtsBase && key < ctx->next_pts) {
                // A previously issued picture whose surface was overwritten or
                // destroyed: release this stale frame instead of FIFO-matching.
            } else {
                while (!ctx->pending_order.empty()) {
                    const uint64_t fifo_key = ctx->pending_order.front();
                    ctx->pending_order.pop_front();
                    auto fit = ctx->pending.find(fifo_key);
                    if (fit != ctx->pending.end()) {
                        pit = fit;
                        break;
                    }
                }
            }
            if (pit == ctx->pending.end()) {
                close_rfd = true;
                if (fp.frame_id != 0) {
                    releases.push_back(ReleaseItem{ctx, fp.frame_id});
                }
            } else {
                const PendingPic pending = pit->second;
                ctx->pending.erase(pit);
                auto sit = st->surfaces.find(pending.surface_id);
                if (sit == st->surfaces.end() ||
                    sit->second.generation != pending.surface_gen ||
                    !sit->second.waiting) {
                    close_rfd = true;
                    if (fp.frame_id != 0) {
                        releases.push_back(ReleaseItem{ctx, fp.frame_id});
                    }
                } else {
                    Surface& s = sit->second;
                    if (s.dmabuf_fd >= 0) {
                        close(s.dmabuf_fd);
                        s.dmabuf_fd = -1;
                    }
                    if (s.vdec_frame_id != 0) {
                        if (ctx->active_leases > 0) {
                            --ctx->active_leases;
                        }
                        if (fp.frame_id != 0) {
                            releases.push_back(ReleaseItem{ctx, s.vdec_frame_id});
                        }
                    }
                    if (s.local_fd >= 0) {
                        close(s.local_fd);
                        s.local_fd = -1;
                        s.local_size = 0;
                    }
                    if (s.pinned_fd >= 0) {
                        close(s.pinned_fd);
                        s.pinned_fd = -1;
                    }
                    uint32_t fw = fp.width;
                    if (fw == 0) {
                        fw = s.width != 0 ? s.width : ctx->open_width;
                    }
                    uint32_t fh = fp.height;
                    if (fh == 0) {
                        fh = s.height != 0 ? s.height : ctx->open_height;
                    }
                    const bool frame_is_p010 =
                        (fp.frame_flags & VDEC_FRAME_10BIT) != 0u;
                    uint32_t stride = fp.stride;
                    if (stride == 0) {
                        stride = ctx->open_stride != 0
                                     ? ctx->open_stride
                                     : (fw * (frame_is_p010 ? 2u : 1u));
                    }
                    uint32_t slice_h = fp.slice_height;
                    if (slice_h == 0) {
                        slice_h = ctx->open_slice_height != 0 ? ctx->open_slice_height : fh;
                    }
                    const uint64_t y_bytes =
                        static_cast<uint64_t>(stride) * slice_h;
                    uint64_t size = fp.dmabuf_size;
                    if (size == 0) {
                        size = y_bytes +
                               static_cast<uint64_t>(stride) * ((slice_h + 1u) / 2u);
                    }
                    uint32_t uv_off = fp.uv_offset;
                    if (uv_off == 0 && size > y_bytes) {
                        uv_off = static_cast<uint32_t>(y_bytes);
                    }

                    if (s.persistent_fd >= 0) {
                        // Reject P010 <-> NV12 mismatch against the already-exported
                        // persistent buffer layout instead of over-reading or truncating.
                        const bool copied =
                            (frame_is_p010 == s.is_p010) &&
                            copy_frame_to_persistent(
                                s, rfd, size, fw, fh, stride, slice_h,
                                fp.y_offset, uv_off);
                        // Incoming u2604-vdecd lease is consumed immediately;
                        // the persistent surface keeps its own stable DMA-BUF.
                        close_rfd = true;
                        if (fp.frame_id != 0) {
                            releases.push_back(ReleaseItem{ctx, fp.frame_id});
                        }
                        if (s.dmabuf_fd >= 0) {
                            close(s.dmabuf_fd);
                            s.dmabuf_fd = -1;
                        }
                        if (s.vdec_frame_id != 0) {
                            if (ctx->active_leases > 0) {
                                --ctx->active_leases;
                            }
                            releases.push_back(
                                ReleaseItem{ctx, s.vdec_frame_id});
                            s.vdec_frame_id = 0;
                        }
                        if (s.local_fd >= 0) {
                            close(s.local_fd);
                            s.local_fd = -1;
                            s.local_size = 0;
                        }
                        if (s.pinned_fd >= 0) {
                            close(s.pinned_fd);
                            s.pinned_fd = -1;
                        }
                        s.lease_seq = 0;
                        s.owner_ctx = ctx->id;
                        if (copied) {
                            s.has_frame = true;
                            s.waiting = false;
                            s.error = false;
                            s.synced = false;
                            s.exported = false;
                            s.frame_width = s.width != 0 ? s.width : fw;
                            s.frame_height = s.height != 0 ? s.height : fh;
                            s.stride = s.persistent_stride;
                            s.slice_height = s.persistent_slice_h;
                            s.y_offset = 0;
                            const uint64_t pers_y =
                                static_cast<uint64_t>(s.persistent_stride) *
                                s.persistent_slice_h;
                            s.uv_offset = static_cast<uint32_t>(
                                std::min<uint64_t>(pers_y, 0xffffffffull));
                            s.dmabuf_size = s.persistent_size;
                        } else {
                            s.has_frame = false;
                            s.waiting = false;
                            s.error = true;
                        }
                    } else {
                        s.has_frame = true;
                        s.waiting = false;
                        s.error = false;
                        s.synced = false;
                        s.exported = false;
                        s.owner_ctx = ctx->id;
                        s.dmabuf_fd = rfd;
                        s.vdec_frame_id = fp.frame_id;
                        s.lease_seq = st->lease_counter++;
                        ++ctx->active_leases;
                        s.frame_width = fw;
                        s.frame_height = fh;
                        s.stride = stride;
                        s.slice_height = slice_h;
                        s.y_offset = fp.y_offset;
                        s.uv_offset = uv_off;
                        s.dmabuf_size = size;
                        s.is_p010 = frame_is_p010;

                        while (ctx->active_leases >= kLeaseEvictThreshold) {
                            if (!evict_one_lease_locked(st, ctx, releases)) {
                                break;
                            }
                        }
                    }
                }
            }
        }
        st->cv.notify_all();
    }
    if (close_rfd && rfd >= 0) {
        close(rfd);
    }
    send_releases(releases);
}

void context_rx_loop(DriverState* st, std::shared_ptr<Context> ctx) {
    for (;;) {
        struct u2604_vdec_msg_hdr hdr;
        std::memset(&hdr, 0, sizeof(hdr));
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        char errbuf[128] = {0};
        const int rc = vdec_recv_msg_alloc(ctx->sock_fd, &hdr, &payload, &plen,
                                           &rfd, errbuf, sizeof(errbuf));
        if (rc != 0) {
            break;
        }
        if (hdr.type == VDEC_MSG_FRAME) {
            handle_frame_message(st, ctx, payload, plen, rfd);
            vdec_free_msg(payload);
            continue;
        }
        if (rfd >= 0) {
            close(rfd);
            rfd = -1;
        }
        if (hdr.type == VDEC_MSG_OPEN_OK) {
            if (payload != nullptr && plen >= sizeof(struct u2604_vdec_open_ok_payload)) {
                struct u2604_vdec_open_ok_payload ok;
                std::memcpy(&ok, payload, sizeof(ok));
                std::lock_guard<std::mutex> lk(st->mu);
                ctx->open_width = ok.width;
                ctx->open_height = ok.height;
                ctx->open_stride = ok.stride;
                ctx->open_slice_height = ok.slice_height;
                ctx->open_ok = true;
                st->cv.notify_all();
            }
        } else if (hdr.type == VDEC_MSG_ERROR) {
            std::lock_guard<std::mutex> lk(st->mu);
            ctx->failed = true;
            if (payload != nullptr &&
                plen >= sizeof(struct u2604_vdec_error_payload)) {
                struct u2604_vdec_error_payload ep;
                std::memcpy(&ep, payload, sizeof(ep));
                ep.message[sizeof(ep.message) - 1] = '\0';
                ctx->error_msg = ep.message;
            } else if (ctx->error_msg.empty()) {
                ctx->error_msg = "u2604-vdecd reported an error";
            }
            mark_pending_error_locked(st, *ctx);
            st->cv.notify_all();
        } else if (hdr.type == VDEC_MSG_EOS) {
            std::lock_guard<std::mutex> lk(st->mu);
            ctx->eos = true;
            st->cv.notify_all();
        } else if (hdr.type == VDEC_MSG_FLUSH_OK) {
            std::lock_guard<std::mutex> lk(st->mu);
            st->cv.notify_all();
        }
        vdec_free_msg(payload);
    }

    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (!ctx->stop && !ctx->failed) {
            ctx->failed = true;
            if (ctx->error_msg.empty()) {
                ctx->error_msg = "u2604-vdecd connection closed";
            }
            mark_pending_error_locked(st, *ctx);
        }
        st->cv.notify_all();
    }
}

// ---------------------------------------------------------------------------
// Encode receiver thread (u2604-vencd protocol)
// ---------------------------------------------------------------------------

void mark_encode_failed_locked(DriverState* st, Context& ctx,
                               const std::string& msg) {
    if (!ctx.enc_failed) {
        ctx.enc_failed = true;
        if (ctx.enc_error_msg.empty()) {
            ctx.enc_error_msg = msg;
        }
    }
    for (const auto& kv : ctx.enc_pending) {
        auto bit = st->buffers.find(kv.second);
        if (bit != st->buffers.end() && bit->second.coded) {
            bit->second.coded_error = true;
            bit->second.coded_ready = false;
        }
    }
    ctx.enc_pending.clear();
    st->cv.notify_all();
}

void encode_rx_loop(DriverState* st, std::shared_ptr<Context> ctx) {
    for (;;) {
        struct u2604_venc_msg_hdr hdr;
        std::memset(&hdr, 0, sizeof(hdr));
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        char errbuf[128] = {0};
        const int rc = venc_recv_msg_alloc(ctx->sock_fd, &hdr, &payload, &plen,
                                           &rfd, errbuf, sizeof(errbuf));
        if (rc != 0) {
            venc_close_fd(&rfd);
            break;
        }
        if (rfd >= 0) {
            venc_close_fd(&rfd);
            venc_free_msg(payload);
            continue;
        }
        if (hdr.type == VENC_MSG_OK &&
            plen >= sizeof(struct u2604_venc_ok_payload)) {
            struct u2604_venc_ok_payload ok;
            std::memcpy(&ok, payload, sizeof(ok));
            std::lock_guard<std::mutex> lk(st->mu);
            if (ok.ack_type == VENC_OK_OPEN) {
                if (ok.fourcc == VENC_FOURCC_NV12 &&
                    ok.width > 0 && ok.height > 0 &&
                    ok.width <= ctx->width && ok.height <= ctx->height &&
                    ok.stride >= ok.width &&
                    ok.slice_height >= ok.height) {
                    ctx->enc_open_width = ok.width;
                    ctx->enc_open_height = ok.height;
                    ctx->enc_open_stride = ok.stride;
                    ctx->enc_open_slice_height = ok.slice_height;
                    ctx->enc_open_ok = true;
                } else {
                    mark_encode_failed_locked(st, *ctx,
                                              "invalid OPEN_OK payload");
                }
            }
            st->cv.notify_all();
        } else if (hdr.type == VENC_MSG_BITSTREAM &&
                   plen >= sizeof(struct u2604_venc_bitstream_payload)) {
            struct u2604_venc_bitstream_payload bp;
            std::memcpy(&bp, payload, sizeof(bp));
            const size_t data_len = plen - sizeof(bp);
            const uint8_t* data =
                static_cast<const uint8_t*>(payload) + sizeof(bp);
            if (vaapi_trace_enabled()) {
                std::fprintf(stderr,
                             "[u2604_vaapi] enc rx BITSTREAM pts=%llu flags=%u "
                             "len=%zu\n",
                             static_cast<unsigned long long>(bp.pts_us),
                             bp.flags, data_len);
            }
            std::lock_guard<std::mutex> lk(st->mu);
            auto pit = ctx->enc_pending.find(bp.pts_us);
            if (pit != ctx->enc_pending.end()) {
                const uint32_t buf_id = pit->second;
                ctx->enc_pending.erase(pit);
                auto bit = st->buffers.find(buf_id);
                if (bit != st->buffers.end() && bit->second.coded &&
                    data_len > 0) {
                    Buffer& b = bit->second;
                    b.coded_payload.insert(b.coded_payload.end(), data,
                                           data + data_len);
                    b.coded_ready = true;
                    b.coded_error = false;
                    b.coded_map_bytes.clear();
                }
            }
            st->cv.notify_all();
        } else if (hdr.type == VENC_MSG_ERROR) {
            std::string msg = "u2604-vencd reported an error";
            if (plen >= sizeof(struct u2604_venc_error_payload)) {
                struct u2604_venc_error_payload ep;
                std::memcpy(&ep, payload, sizeof(ep));
                ep.message[sizeof(ep.message) - 1] = '\0';
                if (ep.message[0] != '\0') {
                    msg = ep.message;
                }
            }
            std::lock_guard<std::mutex> lk(st->mu);
            mark_encode_failed_locked(st, *ctx, msg);
        } else if (hdr.type == VENC_MSG_EOS) {
            std::lock_guard<std::mutex> lk(st->mu);
            st->cv.notify_all();
        }
        venc_free_msg(payload);
    }

    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (!ctx->stop && !ctx->enc_failed) {
            mark_encode_failed_locked(st, *ctx,
                                      "u2604-vencd connection closed");
        }
        st->cv.notify_all();
    }
}

// ---------------------------------------------------------------------------
// Context teardown / open / send helpers
// ---------------------------------------------------------------------------

void destroy_context_impl(DriverState* st, VAContextID context) {
    std::shared_ptr<Context> ctx;
    std::vector<ReleaseItem> releases;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        auto it = st->contexts.find(context);
        if (it == st->contexts.end()) {
            return;
        }
        ctx = it->second;
        st->contexts.erase(it);
        ctx->stop = true;

        if (ctx->is_encode) {
            for (const auto& kv : ctx->enc_pending) {
                auto bit = st->buffers.find(kv.second);
                if (bit != st->buffers.end() && bit->second.coded) {
                    bit->second.coded_error = true;
                    bit->second.coded_ready = false;
                }
            }
            ctx->enc_pending.clear();
        }

        for (auto& kv : st->surfaces) {
            Surface& s = kv.second;
            if (s.owner_ctx == context) {
                const bool preserved = s.exported || s.synced ||
                                       s.local_fd >= 0 || s.pinned_fd >= 0;
                if (!preserved && s.dmabuf_fd >= 0 && s.dmabuf_size != 0) {
                    const int fallback_fd =
                        copy_fd_to_memfd(s.dmabuf_fd, s.dmabuf_size);
                    if (fallback_fd >= 0) {
                        s.local_fd = fallback_fd;
                        s.local_size = s.dmabuf_size;
                    }
                }
                release_surface_lease_locked(st, s, releases);
            }
        }
        ctx->active_leases = 0;
        for (const auto& kv : ctx->pending) {
            auto sit = st->surfaces.find(kv.second.surface_id);
            if (sit != st->surfaces.end() &&
                sit->second.generation == kv.second.surface_gen) {
                sit->second.waiting = false;
            }
        }
        ctx->pending.clear();
        ctx->pending_order.clear();
        st->cv.notify_all();
    }

    send_releases(releases);
    if (ctx->sock_fd >= 0) {
        (void)shutdown(ctx->sock_fd, SHUT_RDWR);
    }
    if (ctx->rx_thread.joinable()) {
        ctx->rx_thread.join();
    }
    {
        // Release the closure's shared_ptr reference promptly.
        std::thread empty_thread;
        ctx->rx_thread.swap(empty_thread);
    }
    if (ctx->sock_fd >= 0) {
        close(ctx->sock_fd);
        ctx->sock_fd = -1;
    }
    {
        std::lock_guard<std::mutex> lk(st->mu);
        st->cv.notify_all();
    }
}

bool ensure_open(DriverState* st, const std::shared_ptr<Context>& ctx,
                 uint32_t width, uint32_t height,
                 const std::vector<uint8_t>& csd) {
    bool do_send = false;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (ctx->open_ok) {
            return true;
        }
        if (ctx->failed || ctx->stop) {
            return false;
        }
        if (!ctx->open_sent) {
            ctx->open_sent = true;
            do_send = true;
        }
    }
    if (do_send) {
        if (width == 0 || height == 0 || width > kMaxPictureDim ||
            height > kMaxPictureDim || csd.size() > VDEC_MAX_OPEN_CSD_BYTES) {
            std::lock_guard<std::mutex> lk(st->mu);
            ctx->failed = true;
            ctx->error_msg = "invalid OPEN parameters";
            st->cv.notify_all();
            return false;
        }
        struct u2604_vdec_open_payload op;
        std::memset(&op, 0, sizeof(op));
        op.codec_id = vdec_codec_id(ctx->codec);
        op.width = width;
        op.height = height;
        op.low_latency = VDEC_OPEN_FLAG_LOW_LATENCY;
        if (ctx->profile == VAProfileHEVCMain10) {
            op.low_latency |= VDEC_OPEN_FLAG_10BIT;
        }
        op.csd_len = static_cast<uint32_t>(csd.size());
        std::vector<uint8_t> payload(sizeof(op) + csd.size());
        std::memcpy(payload.data(), &op, sizeof(op));
        if (!csd.empty()) {
            std::memcpy(payload.data() + sizeof(op), csd.data(), csd.size());
        }
        char errbuf[128] = {0};
        int rc = 0;
        {
            std::lock_guard<std::mutex> slk(ctx->send_mu);
            rc = vdec_send_msg(ctx->sock_fd, VDEC_MSG_OPEN, payload.data(),
                               static_cast<uint32_t>(payload.size()), -1, 0,
                               errbuf, sizeof(errbuf));
        }
        if (rc != 0) {
            std::lock_guard<std::mutex> lk(st->mu);
            ctx->failed = true;
            ctx->error_msg = std::string("send OPEN failed: ") + errbuf;
            st->cv.notify_all();
            return false;
        }
    }
    std::unique_lock<std::mutex> lk(st->mu);
    st->cv.wait_for(lk, std::chrono::milliseconds(kSyncTimeoutMs), [&] {
        return ctx->open_ok || ctx->failed || ctx->stop;
    });
    return ctx->open_ok && !ctx->failed && !ctx->stop;
}

bool send_packet(DriverState* st, const std::shared_ptr<Context>& ctx,
                 uint64_t pts_us, uint32_t pkt_flags,
                 const std::vector<uint8_t>& bitstream) {
    (void)st;
    const bool is_eos = (pkt_flags & static_cast<uint32_t>(VDEC_PKT_EOS)) != 0u;
    if ((bitstream.empty() && !is_eos) ||
        bitstream.size() > VDEC_MAX_PACKET_BYTES) {
        return false;
    }
    if (sizeof(struct u2604_vdec_packet_payload) + bitstream.size() >
        VDEC_MAX_PAYLOAD_BYTES) {
        return false;
    }
    struct u2604_vdec_packet_payload pp;
    std::memset(&pp, 0, sizeof(pp));
    pp.pts_us = pts_us;
    pp.pkt_flags = pkt_flags;
    std::vector<uint8_t> payload(sizeof(pp) + bitstream.size());
    std::memcpy(payload.data(), &pp, sizeof(pp));
    if (!bitstream.empty()) {
        std::memcpy(payload.data() + sizeof(pp), bitstream.data(), bitstream.size());
    }
    char errbuf[128] = {0};
    std::lock_guard<std::mutex> slk(ctx->send_mu);
    const int rc = vdec_send_msg(ctx->sock_fd, VDEC_MSG_PACKET, payload.data(),
                                 static_cast<uint32_t>(payload.size()), -1, 0,
                                 errbuf, sizeof(errbuf));
    return rc == 0;
}

bool send_eos_packet(DriverState* st, const std::shared_ptr<Context>& ctx) {
    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (!ctx->open_ok || ctx->failed || ctx->stop || ctx->sock_fd < 0) {
            return false;
        }
    }
    const std::vector<uint8_t> empty;
    const bool ok = send_packet(st, ctx, 0, static_cast<uint32_t>(VDEC_PKT_EOS), empty);
    if (!ok) {
        std::lock_guard<std::mutex> lk(st->mu);
        ctx->failed = true;
        if (ctx->error_msg.empty()) {
            ctx->error_msg = "send EOS packet failed";
        }
        mark_pending_error_locked(st, *ctx);
        st->cv.notify_all();
    }
    return ok;
}

bool reconnect_context_after_eos(DriverState* st,
                                 const std::shared_ptr<Context>& ctx) {
    int old_fd = -1;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (ctx->stop) {
            return false;
        }
        old_fd = ctx->sock_fd;
        ctx->stop = true;
        // Old-session pending pictures will never complete on this connection.
        for (const auto& kv : ctx->pending) {
            auto sit = st->surfaces.find(kv.second.surface_id);
            if (sit != st->surfaces.end() &&
                sit->second.generation == kv.second.surface_gen) {
                sit->second.waiting = false;
                sit->second.error = true;
            }
        }
        ctx->pending.clear();
        ctx->pending_order.clear();
        // Detach old-session lease bookkeeping; keep delivered dmabuf fds alive
        // for any surfaces the caller may still export.  The current picture's
        // render target is about to be submitted on the fresh connection and
        // must keep its waiting=true state.
        for (auto& kv : st->surfaces) {
            Surface& sf = kv.second;
            if (sf.owner_ctx != ctx->id) {
                continue;
            }
            const bool is_current_render =
                ctx->in_picture && sf.id == ctx->render_target &&
                sf.generation == ctx->render_gen;
            sf.vdec_frame_id = 0;
            sf.lease_seq = 0;
            if (is_current_render) {
                sf.waiting = true;
                sf.error = false;
                sf.owner_ctx = ctx->id;
            } else {
                sf.owner_ctx = 0;
                if (sf.waiting && !sf.has_frame) {
                    sf.waiting = false;
                    sf.error = true;
                }
            }
        }
        ctx->active_leases = 0;
        ctx->open_sent = false;
        ctx->open_ok = false;
        ctx->failed = false;
        ctx->error_msg.clear();
        ctx->eos = false;
        ctx->eos_sent = false;
        ctx->first_picture = true;
        ctx->have_ps = false;
        ctx->last_csd.clear();
        ctx->open_width = ctx->width;
        ctx->open_height = ctx->height;
        ctx->open_stride = 0;
        ctx->open_slice_height = 0;
        st->cv.notify_all();
    }
    if (old_fd >= 0) {
        (void)shutdown(old_fd, SHUT_RDWR);
    }
    if (ctx->rx_thread.joinable()) {
        ctx->rx_thread.join();
    }
    {
        std::thread empty_thread;
        ctx->rx_thread.swap(empty_thread);
    }
    if (old_fd >= 0) {
        close(old_fd);
    }
    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (ctx->sock_fd == old_fd) {
            ctx->sock_fd = -1;
        }
    }
    const int new_fd = connect_vdec_socket();
    if (new_fd < 0) {
        std::lock_guard<std::mutex> lk(st->mu);
        ctx->failed = true;
        ctx->error_msg = "reconnect after EOS failed";
        ctx->stop = true;
        ctx->sock_fd = -1;
        st->cv.notify_all();
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(st->mu);
        ctx->sock_fd = new_fd;
        ctx->stop = false;
    }
    try {
        ctx->rx_thread = std::thread(context_rx_loop, st, ctx);
    } catch (...) {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            ctx->sock_fd = -1;
            ctx->stop = true;
            ctx->failed = true;
            ctx->error_msg = "reconnect receiver thread failed";
            st->cv.notify_all();
        }
        close(new_fd);
        return false;
    }
    ctx->rx_started = true;
    return true;
}

// ---------------------------------------------------------------------------
// Surface wait helpers
// ---------------------------------------------------------------------------

// Wait for a surface to become ready.  Caller must hold st->mu via lk.
// If the surface is still pending after 120 ms and no new packet was submitted
// on its owning context during that window, send an EOS packet so stateful
// hardware decoders flush their internal pipeline (last frame / single-frame
// decode).  EOS is sent at most once per connection and is transparently
// recovered by reconnecting on the next vaEndPicture().
VAStatus wait_surface_locked(DriverState* st, VASurfaceID surface_id,
                             int timeout_ms, bool require_ready,
                             std::unique_lock<std::mutex>& lk, Surface** out) {
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    const auto idle_window = std::chrono::milliseconds(120);
    bool reset_window = true;
    std::chrono::steady_clock::time_point window_start;
    uint64_t window_seq = 0;
    for (;;) {
        auto it = st->surfaces.find(surface_id);
        if (it == st->surfaces.end()) {
            return VA_STATUS_ERROR_INVALID_SURFACE;
        }
        Surface& s = it->second;
        if (s.has_frame) {
            *out = &s;
            return VA_STATUS_SUCCESS;
        }
        if (s.error) {
            return VA_STATUS_ERROR_DECODING_ERROR;
        }
        if (!s.waiting) {
            if (require_ready) {
                return VA_STATUS_ERROR_INVALID_SURFACE;
            }
            *out = nullptr;
            return VA_STATUS_SUCCESS;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return VA_STATUS_ERROR_TIMEDOUT;
        }
        std::shared_ptr<Context> ctx_sp;
        if (s.owner_ctx != 0) {
            auto cit = st->contexts.find(s.owner_ctx);
            if (cit != st->contexts.end()) {
                ctx_sp = cit->second;
            }
        }
        if (reset_window) {
            window_start = now;
            window_seq = ctx_sp ? ctx_sp->last_submit_seq : 0;
            reset_window = false;
        }
        const auto idle_deadline = window_start + idle_window;
        if (ctx_sp && ctx_sp->open_ok && !ctx_sp->failed && !ctx_sp->stop &&
            !ctx_sp->eos_sent && now >= idle_deadline) {
            if (ctx_sp->last_submit_seq == window_seq) {
                ctx_sp->eos_sent = true;
                lk.unlock();
                const bool eos_ok = send_eos_packet(st, ctx_sp);
                lk.lock();
                if (!eos_ok) {
                    return VA_STATUS_ERROR_DECODING_ERROR;
                }
                continue;
            }
            reset_window = true;
            continue;
        }
        auto next_wake = deadline;
        if (ctx_sp && ctx_sp->open_ok && !ctx_sp->failed && !ctx_sp->stop &&
            !ctx_sp->eos_sent && idle_deadline < next_wake) {
            next_wake = idle_deadline;
        }
        st->cv.wait_until(lk, next_wake);
    }
}

VAStatus sync_surface_impl(DriverState* st, VASurfaceID surface_id,
                           int timeout_ms) {
    std::unique_lock<std::mutex> lk(st->mu);
    Surface* sp = nullptr;
    const VAStatus wr = wait_surface_locked(st, surface_id, timeout_ms, false,
                                            lk, &sp);
    if (wr == VA_STATUS_SUCCESS && sp != nullptr && sp->has_frame) {
        sp->synced = true;
        if (sp->pinned_fd < 0 && sp->dmabuf_fd >= 0) {
            const int dup_fd = fcntl(sp->dmabuf_fd, F_DUPFD_CLOEXEC, 0);
            if (dup_fd >= 0) {
                sp->pinned_fd = dup_fd;
            }
        }
    }
    return wr;
}

// Waits for a decoded frame and returns with st->mu locked and *out pointing
// at the surface.
VAStatus lock_surface_ready(DriverState* st, VASurfaceID surface_id,
                            int timeout_ms, std::unique_lock<std::mutex>& lk,
                            Surface** out) {
    lk.lock();
    const VAStatus wr =
        wait_surface_locked(st, surface_id, timeout_ms, true, lk, out);
    if (wr != VA_STATUS_SUCCESS) {
        lk.unlock();
    }
    return wr;
}

// ---------------------------------------------------------------------------
// Picture packet builders (called with st->mu held)
// ---------------------------------------------------------------------------

bool read_pp_buffer(const std::vector<uint8_t>& raw, size_t need, void* out) {
    if (raw.size() < need) {
        return false;
    }
    std::memcpy(out, raw.data(), need);
    return true;
}

bool build_h264_packet(Context& c, std::vector<uint8_t>& packet,
                       std::vector<uint8_t>& csd, uint32_t& pkt_flags) {
    VAPictureParameterBufferH264 pp;
    std::memset(&pp, 0, sizeof(pp));
    if (!c.have_pp ||
        !read_pp_buffer(c.pp_raw, sizeof(pp), &pp)) {
        return false;
    }
    VAIQMatrixBufferH264 iq;
    const VAIQMatrixBufferH264* iq_ptr = nullptr;
    if (c.have_iq && c.iq_raw.size() >= sizeof(iq)) {
        std::memcpy(&iq, c.iq_raw.data(), sizeof(iq));
        iq_ptr = &iq;
    }
    std::vector<std::vector<uint8_t>> slices;
    for (const auto& e : c.slices) {
        if (e.has_data && !e.data.empty()) {
            slices.push_back(e.data);
        }
    }
    if (slices.empty()) {
        return false;
    }
    const H264SlicePrefix prefix =
        parse_h264_slice_prefix(slices[0].data(), slices[0].size());
    uint8_t default_l0 = 0;
    uint8_t default_l1 = 0;
    bool have_param = false;
    bool param_i = false;
    for (const auto& e : c.slices) {
        if (!e.has_param || e.param_raw.size() < sizeof(VASliceParameterBufferH264)) {
            continue;
        }
        VASliceParameterBufferH264 sp;
        std::memcpy(&sp, e.param_raw.data(), sizeof(sp));
        if (!have_param) {
            default_l0 = sp.num_ref_idx_l0_active_minus1;
            default_l1 = sp.num_ref_idx_l1_active_minus1;
            have_param = true;
        }
        if (h264_slice_is_intra_type(sp.slice_type)) {
            param_i = true;
        }
    }
    const uint32_t pps_id = prefix.valid ? prefix.pps_id : 0u;
    const H264ParamSets ps = synthesize_h264_ps(
        c.profile, pp, iq_ptr, pps_id, default_l0, default_l1, c.width,
        c.height);
    const bool is_idr = prefix.valid && prefix.nal_unit_type == 5u;
    const bool is_i =
        prefix.valid ? h264_slice_is_intra_type(prefix.slice_type) : param_i;
    const bool ps_changed = !c.have_ps || c.last_csd != ps.annexb;
    const bool include_ps =
        c.first_picture || is_idr || is_i || ps_changed;
    packet = h264_build_access_unit(ps, include_ps, slices);
    csd = ps.annexb;
    c.last_csd = ps.annexb;
    c.have_ps = true;
    c.first_picture = false;
    pkt_flags = (prefix.valid ? is_idr : is_i) ? static_cast<uint32_t>(VDEC_PKT_KEYFRAME) : 0u;
    return !packet.empty();
}

bool build_hevc_packet(Context& c, std::vector<uint8_t>& packet,
                       std::vector<uint8_t>& csd, uint32_t& pkt_flags) {
    VAPictureParameterBufferHEVC pp;
    std::memset(&pp, 0, sizeof(pp));
    if (!c.have_pp ||
        !read_pp_buffer(c.pp_raw, sizeof(pp), &pp)) {
        return false;
    }
    VAIQMatrixBufferHEVC iq;
    const VAIQMatrixBufferHEVC* iq_ptr = nullptr;
    if (c.have_iq && c.iq_raw.size() >= sizeof(iq)) {
        std::memcpy(&iq, c.iq_raw.data(), sizeof(iq));
        iq_ptr = &iq;
    }
    std::vector<std::vector<uint8_t>> slices;
    for (const auto& e : c.slices) {
        if (!e.has_data || e.data.empty()) {
            continue;
        }
        uint32_t slice_byte_offset = 0;
        uint32_t slice_emu_bytes = 0;
        if (e.has_param && e.param_raw.size() >= sizeof(VASliceParameterBufferHEVC)) {
            VASliceParameterBufferHEVC sp;
            std::memcpy(&sp, e.param_raw.data(), sizeof(sp));
            slice_byte_offset = sp.slice_data_byte_offset;
            slice_emu_bytes = sp.slice_data_num_emu_prevn_bytes;
        }
        std::vector<uint8_t> rewritten = hevc_rewrite_slice_inline_rps(
            pp, e.data.data(), e.data.size(), slice_byte_offset, slice_emu_bytes);
        if (rewritten.empty()) {
            rewritten = e.data;
        }
        slices.push_back(std::move(rewritten));
    }
    if (slices.empty()) {
        return false;
    }
    const HevcSlicePrefix prefix =
        parse_hevc_slice_prefix(slices[0].data(), slices[0].size());
    bool param_i = false;
    for (const auto& e : c.slices) {
        if (!e.has_param || e.param_raw.size() < sizeof(VASliceParameterBufferHEVC)) {
            continue;
        }
        VASliceParameterBufferHEVC sp;
        std::memcpy(&sp, e.param_raw.data(), sizeof(sp));
        if ((sp.LongSliceFlags.fields.slice_type & 0x3u) == 2u) {
            param_i = true;
        }
    }
    const uint32_t pps_id = prefix.valid ? prefix.pps_id : 0u;
    const HevcParamSets ps = synthesize_hevc_ps(pp, iq_ptr, pps_id);
    const bool is_irap =
        prefix.valid && hevc_nal_type_is_irap(prefix.nal_type);
    const bool ps_changed = !c.have_ps || c.last_csd != ps.annexb;
    const bool include_ps =
        c.first_picture || is_irap || param_i || ps_changed;
    packet = hevc_build_access_unit(ps, include_ps, slices);
    csd = ps.annexb;
    c.last_csd = ps.annexb;
    c.have_ps = true;
    c.first_picture = false;
    pkt_flags = is_irap ? static_cast<uint32_t>(VDEC_PKT_KEYFRAME) : 0u;
    return !packet.empty();
}

bool build_vp9_packet(Context& c, std::vector<uint8_t>& packet,
                      std::vector<uint8_t>& csd, uint32_t& pkt_flags) {
    VADecPictureParameterBufferVP9 pp;
    std::memset(&pp, 0, sizeof(pp));
    if (!c.have_pp ||
        !read_pp_buffer(c.pp_raw, sizeof(pp), &pp)) {
        return false;
    }
    packet.clear();
    for (const auto& e : c.slices) {
        if (e.has_data && !e.data.empty()) {
            packet.insert(packet.end(), e.data.begin(), e.data.end());
        }
    }
    if (packet.empty()) {
        return false;
    }
    csd.clear();
    const bool is_key = (pp.pic_fields.bits.frame_type & 1u) == 0u;
    pkt_flags = is_key ? static_cast<uint32_t>(VDEC_PKT_KEYFRAME) : 0u;
    c.first_picture = false;
    return true;
}

bool build_av1_packet(Context& c, std::vector<uint8_t>& packet,
                      std::vector<uint8_t>& csd, uint32_t& pkt_flags) {
    VADecPictureParameterBufferAV1 pp;
    std::memset(&pp, 0, sizeof(pp));
    if (!c.have_pp ||
        !read_pp_buffer(c.pp_raw, sizeof(pp), &pp)) {
        return false;
    }
    pp.anchor_frames_list = nullptr;
    std::vector<uint8_t> obus;
    for (const auto& e : c.slices) {
        if (e.has_data && !e.data.empty()) {
            obus.insert(obus.end(), e.data.begin(), e.data.end());
        }
    }
    if (obus.empty()) {
        return false;
    }
    const bool is_key = av1_is_key_frame(pp);
    packet = av1_prepare_packet(pp, obus, c.first_picture || is_key);
    if (packet.empty()) {
        return false;
    }
    csd.clear();
    pkt_flags = is_key ? static_cast<uint32_t>(VDEC_PKT_KEYFRAME) : 0u;
    c.first_picture = false;
    return true;
}

bool build_picture_packet(Context& c, std::vector<uint8_t>& packet,
                          std::vector<uint8_t>& csd, uint32_t& pkt_flags) {
    switch (c.codec) {
        case CodecKind::H264:
            return build_h264_packet(c, packet, csd, pkt_flags);
        case CodecKind::HEVC:
            return build_hevc_packet(c, packet, csd, pkt_flags);
        case CodecKind::VP9:
            return build_vp9_packet(c, packet, csd, pkt_flags);
        case CodecKind::AV1:
            return build_av1_packet(c, packet, csd, pkt_flags);
    }
    return false;
}

// ---------------------------------------------------------------------------
// VA-API vtable implementations
// ---------------------------------------------------------------------------

inline bool vaapi_trace_enabled() {
    static const bool on = []() {
        const char* tr = std::getenv("U2604_VAAPI_TRACE");
        return tr != nullptr && tr[0] == '1';
    }();
    return on;
}

// ---------------------------------------------------------------------------
// Encode helpers (VAEntrypointEncSlice -> u2604-vencd)
// ---------------------------------------------------------------------------

bool venc_inline_mode() {
    const char* env = std::getenv("U2604_VENC_INLINE");
    return env != nullptr && std::strcmp(env, "1") == 0;
}

void parse_enc_misc(Context& c, const std::vector<uint8_t>& raw) {
    if (raw.size() < sizeof(VAEncMiscParameterBuffer)) {
        return;
    }
    VAEncMiscParameterType type = VAEncMiscParameterTypeFrameRate;
    std::memcpy(&type, raw.data(), sizeof(type));
    const uint8_t* payload = raw.data() + sizeof(VAEncMiscParameterBuffer);
    const size_t plen = raw.size() - sizeof(VAEncMiscParameterBuffer);
    if (type == VAEncMiscParameterTypeRateControl &&
        plen >= sizeof(VAEncMiscParameterRateControl)) {
        VAEncMiscParameterRateControl rc;
        std::memcpy(&rc, payload, sizeof(rc));
        c.enc_have_misc_rc = true;
        if (rc.bits_per_second > 0) {
            c.enc_bitrate_bps = rc.bits_per_second;
        }
        if (rc.initial_qp > 0) {
            c.enc_rc_initial_qp = rc.initial_qp;
        }
    } else if (type == VAEncMiscParameterTypeFrameRate &&
               plen >= sizeof(VAEncMiscParameterFrameRate)) {
        VAEncMiscParameterFrameRate fr;
        std::memcpy(&fr, payload, sizeof(fr));
        const uint32_t num = fr.framerate & 0xffffu;
        uint32_t den = (fr.framerate >> 16) & 0xffffu;
        if (den == 0) {
            den = 1;
        }
        if (num > 0) {
            c.enc_fps_num = num;
            c.enc_fps_den = den;
            c.enc_have_misc_fps = true;
        }
    }
}

bool encode_picture_is_idr(const Context& c) {
    if (c.codec == CodecKind::H264) {
        if (!c.enc_have_pic ||
            c.enc_pic_raw.size() < sizeof(VAEncPictureParameterBufferH264)) {
            return false;
        }
        VAEncPictureParameterBufferH264 pic;
        std::memcpy(&pic, c.enc_pic_raw.data(), sizeof(pic));
        return pic.pic_fields.bits.idr_pic_flag != 0u;
    }
    if (c.codec == CodecKind::HEVC) {
        if (!c.enc_have_pic ||
            c.enc_pic_raw.size() < sizeof(VAEncPictureParameterBufferHEVC)) {
            return false;
        }
        VAEncPictureParameterBufferHEVC pic;
        std::memcpy(&pic, c.enc_pic_raw.data(), sizeof(pic));
        return pic.pic_fields.bits.idr_pic_flag != 0u ||
               pic.pic_fields.bits.coding_type == 1u;
    }
    return false;
}

bool build_encode_open_request(Context& c,
                               struct u2604_venc_open_payload* op) {
    if (op == nullptr) {
        return false;
    }
    std::memset(op, 0, sizeof(*op));
    if (c.codec != CodecKind::H264 && c.codec != CodecKind::HEVC) {
        return false;
    }
    if (c.width == 0 || c.height == 0 || c.width > kMaxEncodeDim ||
        c.height > kMaxEncodeDim || (c.width % VENC_ALIGN) != 0 ||
        (c.height % VENC_ALIGN) != 0) {
        return false;
    }
    op->codec = (c.codec == CodecKind::H264) ? VENC_CODEC_AVC : VENC_CODEC_HEVC;
    op->width = c.width;
    op->height = c.height;

    uint32_t fps_num = 0;
    uint32_t fps_den = 0;
    uint32_t bitrate = c.enc_bitrate_bps;
    uint32_t gop = 0;
    uint32_t profile = 0;
    uint32_t level = 0;
    int32_t qp = -1;

    if (c.codec == CodecKind::H264) {
        VAEncSequenceParameterBufferH264 seq;
        std::memset(&seq, 0, sizeof(seq));
        const bool have_seq =
            c.enc_have_seq &&
            c.enc_seq_raw.size() >= sizeof(VAEncSequenceParameterBufferH264);
        if (have_seq) {
            std::memcpy(&seq, c.enc_seq_raw.data(), sizeof(seq));
            if (bitrate == 0 && seq.bits_per_second > 0) {
                bitrate = seq.bits_per_second;
            }
            if (seq.intra_period > 0) {
                gop = seq.intra_period;
            } else if (seq.intra_idr_period > 0) {
                gop = seq.intra_idr_period;
            }
            level = seq.level_idc;
            if (seq.vui_fields.bits.timing_info_present_flag &&
                seq.num_units_in_tick > 0 && seq.time_scale > 0) {
                fps_num = seq.time_scale;
                fps_den = seq.num_units_in_tick * 2u;
            }
        }
        switch (c.profile) {
            case VAProfileH264ConstrainedBaseline:
                profile = 66;
                break;
            case VAProfileH264Main:
                profile = 77;
                break;
            case VAProfileH264High:
            default:
                profile = 100;
                break;
        }
        int32_t pic_qp = -1;
        if (c.enc_have_pic &&
            c.enc_pic_raw.size() >= sizeof(VAEncPictureParameterBufferH264)) {
            VAEncPictureParameterBufferH264 pic;
            std::memcpy(&pic, c.enc_pic_raw.data(), sizeof(pic));
            if (pic.pic_init_qp > 0) {
                pic_qp = pic.pic_init_qp;
            }
        }
        int32_t slice_delta = 0;
        if (c.enc_have_slice &&
            c.enc_slice_raw.size() >= sizeof(VAEncSliceParameterBufferH264)) {
            VAEncSliceParameterBufferH264 sl;
            std::memcpy(&sl, c.enc_slice_raw.data(), sizeof(sl));
            slice_delta = sl.slice_qp_delta;
        }
        if (pic_qp >= 0) {
            qp = pic_qp + slice_delta;
        }
    } else {
        VAEncSequenceParameterBufferHEVC seq;
        std::memset(&seq, 0, sizeof(seq));
        if (c.enc_have_seq &&
            c.enc_seq_raw.size() >= sizeof(VAEncSequenceParameterBufferHEVC)) {
            std::memcpy(&seq, c.enc_seq_raw.data(), sizeof(seq));
            if (bitrate == 0 && seq.bits_per_second > 0) {
                bitrate = seq.bits_per_second;
            }
            if (seq.intra_period > 0) {
                gop = seq.intra_period;
            } else if (seq.intra_idr_period > 0) {
                gop = seq.intra_idr_period;
            }
            level = seq.general_level_idc;
            profile = seq.general_profile_idc != 0 ? seq.general_profile_idc : 1;
            if (seq.vui_fields.bits.vui_timing_info_present_flag &&
                seq.vui_num_units_in_tick > 0 && seq.vui_time_scale > 0) {
                fps_num = seq.vui_time_scale;
                fps_den = seq.vui_num_units_in_tick;
            }
        } else {
            profile = 1;
        }
        int32_t pic_qp = -1;
        if (c.enc_have_pic &&
            c.enc_pic_raw.size() >= sizeof(VAEncPictureParameterBufferHEVC)) {
            VAEncPictureParameterBufferHEVC pic;
            std::memcpy(&pic, c.enc_pic_raw.data(), sizeof(pic));
            if (pic.pic_init_qp > 0) {
                pic_qp = pic.pic_init_qp;
            }
        }
        int32_t slice_delta = 0;
        if (c.enc_have_slice &&
            c.enc_slice_raw.size() >= sizeof(VAEncSliceParameterBufferHEVC)) {
            VAEncSliceParameterBufferHEVC sl;
            std::memcpy(&sl, c.enc_slice_raw.data(), sizeof(sl));
            slice_delta = sl.slice_qp_delta;
        }
        if (pic_qp >= 0) {
            qp = pic_qp + slice_delta;
        }
    }

    if (c.enc_have_misc_fps && c.enc_fps_num > 0 && c.enc_fps_den > 0) {
        fps_num = c.enc_fps_num;
        fps_den = c.enc_fps_den;
    }
    if (fps_num == 0 || fps_den == 0) {
        fps_num = 30;
        fps_den = 1;
    }
    if (bitrate == 0) {
        bitrate = 4000000u;
    }
    if (bitrate > VENC_MAX_BITRATE_BPS) {
        bitrate = VENC_MAX_BITRATE_BPS;
    }
    if (gop == 0) {
        gop = 60;
    }
    if (gop > VENC_MAX_GOP_SIZE) {
        gop = VENC_MAX_GOP_SIZE;
    }
    if (c.enc_have_misc_rc && c.enc_rc_initial_qp > 0) {
        qp = static_cast<int32_t>(c.enc_rc_initial_qp);
    }
    if (qp < 0) {
        qp = 26;
    }
    if (qp > static_cast<int32_t>(VENC_MAX_QP)) {
        qp = static_cast<int32_t>(VENC_MAX_QP);
    }

    uint32_t rc_mode = VENC_RC_VBR;
    if ((c.enc_rate_control & VA_RC_CQP) != 0) {
        rc_mode = VENC_RC_CQP;
    } else if ((c.enc_rate_control & VA_RC_CBR) != 0) {
        rc_mode = VENC_RC_CBR;
    } else if ((c.enc_rate_control & VA_RC_VBR) != 0) {
        rc_mode = VENC_RC_VBR;
    }

    op->fps_num = fps_num;
    op->fps_den = fps_den;
    op->bitrate_bps = bitrate;
    op->rc_mode = rc_mode;
    op->qp = static_cast<uint32_t>(qp);
    op->gop_size = gop;
    op->profile = profile;
    op->level = level;
    return true;
}

bool venc_ensure_open(DriverState* st, const std::shared_ptr<Context>& ctx,
                      const struct u2604_venc_open_payload& op) {
    bool do_send = false;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        if (ctx->enc_open_ok) {
            return true;
        }
        if (ctx->enc_failed || ctx->stop) {
            return false;
        }
        if (!ctx->enc_open_sent) {
            ctx->enc_open_sent = true;
            do_send = true;
        }
    }
    if (do_send) {
        if (ctx->sock_fd < 0) {
            std::lock_guard<std::mutex> lk(st->mu);
            mark_encode_failed_locked(st, *ctx, "encode socket closed");
            return false;
        }
        char errbuf[128] = {0};
        int rc = 0;
        {
            std::lock_guard<std::mutex> slk(ctx->send_mu);
            rc = venc_send_msg(ctx->sock_fd, VENC_MSG_OPEN, &op,
                               static_cast<uint32_t>(sizeof(op)), -1, 0,
                               errbuf, sizeof(errbuf));
        }
        if (rc != 0) {
            std::lock_guard<std::mutex> lk(st->mu);
            mark_encode_failed_locked(
                st, *ctx, std::string("send OPEN failed: ") + errbuf);
            return false;
        }
        if (vaapi_trace_enabled()) {
            std::fprintf(
                stderr,
                "[u2604_vaapi] venc OPEN codec=%u %ux%u fps=%u/%u bitrate=%u "
                "rc=%u qp=%u gop=%u profile=%u level=%u\n",
                op.codec, op.width, op.height, op.fps_num, op.fps_den,
                op.bitrate_bps, op.rc_mode, op.qp, op.gop_size, op.profile,
                op.level);
        }
    }
    std::unique_lock<std::mutex> lk(st->mu);
    st->cv.wait_for(lk, std::chrono::milliseconds(kSyncTimeoutMs), [&] {
        return ctx->enc_open_ok || ctx->enc_failed || ctx->stop;
    });
    return ctx->enc_open_ok && !ctx->enc_failed && !ctx->stop;
}

VAStatus encode_end_picture_impl(DriverState* st,
                                 const std::shared_ptr<Context>& ctx) {
    struct u2604_venc_open_payload open_op;
    std::memset(&open_op, 0, sizeof(open_op));
    bool need_open = false;
    bool force_idr = false;
    uint64_t pts = 0;
    uint32_t coded_id = VA_INVALID_ID;
    VASurfaceID target = VA_INVALID_SURFACE;
    int persistent_fd = -1;
    void* persistent_map = nullptr;
    size_t persistent_size = 0;
    uint32_t stride = 0;
    uint32_t slice_h = 0;

    {
        std::lock_guard<std::mutex> lk(st->mu);
        Context& c = *ctx;
        if (!c.in_picture) {
            return VA_STATUS_ERROR_INVALID_CONTEXT;
        }
        target = c.render_target;
        auto sit = st->surfaces.find(target);
        if (sit == st->surfaces.end()) {
            clear_picture_state(c);
            return VA_STATUS_ERROR_INVALID_SURFACE;
        }
        Surface& s = sit->second;
        if (!ensure_persistent_surface(s)) {
            clear_picture_state(c);
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
        }
        if (!build_encode_open_request(c, &open_op)) {
            clear_picture_state(c);
            return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
        }
        // The VA-API encode input surface carries the display dimensions
        // (e.g. 1920x1080) while vaCreateContext may use the 16-aligned coded
        // height (1920x1088) for HEVC.  Configure the hardware encoder with
        // the input surface dimensions so its SPS includes the proper
        // conformance window (1088 -> 1080) and decoded output is 1920x1080.
        if (s.width > 0 && s.height > 0 && s.width <= c.width &&
            s.height <= c.height && (s.width % VENC_ALIGN) == 0 &&
            (s.height % VENC_ALIGN) == 0) {
            open_op.width = s.width;
            open_op.height = s.height;
        }
        if (c.width > s.persistent_stride ||
            c.height > s.persistent_slice_h) {
            clear_picture_state(c);
            return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
        }
        uint32_t coded = VA_INVALID_ID;
        if (c.codec == CodecKind::H264 && c.enc_have_pic &&
            c.enc_pic_raw.size() >= sizeof(VAEncPictureParameterBufferH264)) {
            VAEncPictureParameterBufferH264 pic;
            std::memcpy(&pic, c.enc_pic_raw.data(), sizeof(pic));
            if (pic.coded_buf != VA_INVALID_ID) {
                auto bit = st->buffers.find(pic.coded_buf);
                if (bit != st->buffers.end() &&
                    bit->second.type == VAEncCodedBufferType) {
                    coded = pic.coded_buf;
                }
            }
        } else if (c.codec == CodecKind::HEVC && c.enc_have_pic &&
                   c.enc_pic_raw.size() >=
                       sizeof(VAEncPictureParameterBufferHEVC)) {
            VAEncPictureParameterBufferHEVC pic;
            std::memcpy(&pic, c.enc_pic_raw.data(), sizeof(pic));
            if (pic.coded_buf != VA_INVALID_ID) {
                auto bit = st->buffers.find(pic.coded_buf);
                if (bit != st->buffers.end() &&
                    bit->second.type == VAEncCodedBufferType) {
                    coded = pic.coded_buf;
                }
            }
        }
        if (coded == VA_INVALID_ID && c.enc_coded_buf_rendered != VA_INVALID_ID) {
            auto bit = st->buffers.find(c.enc_coded_buf_rendered);
            if (bit != st->buffers.end() &&
                bit->second.type == VAEncCodedBufferType) {
                coded = c.enc_coded_buf_rendered;
            }
        }
        if (vaapi_trace_enabled()) {
            std::fprintf(stderr,
                         "[u2604_vaapi] encode resolve rendered=%u chosen=%u\n",
                         c.enc_coded_buf_rendered, coded);
        }
        need_open = !c.enc_open_ok;
        pts = c.enc_next_pts++;
        force_idr = c.enc_first_frame || encode_picture_is_idr(c);
        c.enc_first_frame = false;
        persistent_fd = s.persistent_fd;
        persistent_map = s.persistent_map;
        persistent_size = s.persistent_size;
        stride = s.persistent_stride;
        slice_h = s.persistent_slice_h;
        if (coded != VA_INVALID_ID) {
            Buffer& cb = st->buffers[coded];
            cb.coded = true;
            cb.coded_ready = false;
            cb.coded_error = false;
            cb.coded_payload.clear();
            cb.coded_map_bytes.clear();
            cb.coded_pts = pts;
            std::memset(&cb.coded_segment, 0, sizeof(cb.coded_segment));
            coded_id = coded;
            c.enc_pending[pts] = coded;
        }
        c.enc_coded_buf = coded;
    }

    if (need_open) {
        if (!venc_ensure_open(st, ctx, open_op)) {
            std::lock_guard<std::mutex> lk(st->mu);
            if (coded_id != VA_INVALID_ID) {
                auto bit = st->buffers.find(coded_id);
                if (bit != st->buffers.end()) {
                    bit->second.coded_error = true;
                }
            }
            ctx->enc_pending.erase(pts);
            clear_picture_state(*ctx);
            st->cv.notify_all();
            return VA_STATUS_ERROR_OPERATION_FAILED;
        }
    }

    const uint32_t width = open_op.width;
    const uint32_t height = open_op.height;
    const uint64_t uv_off = static_cast<uint64_t>(stride) * slice_h;
    const uint64_t uv_end =
        uv_off + static_cast<uint64_t>(stride) * ((height + 1u) / 2u);
    if (stride < width || slice_h < height || uv_end > persistent_size ||
        uv_end > VENC_MAX_FRAME_BYTES) {
        std::lock_guard<std::mutex> lk(st->mu);
        if (coded_id != VA_INVALID_ID) {
            auto bit = st->buffers.find(coded_id);
            if (bit != st->buffers.end()) {
                bit->second.coded_error = true;
            }
        }
        ctx->enc_pending.erase(pts);
        clear_picture_state(*ctx);
        st->cv.notify_all();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }

    struct u2604_venc_encode_frame_payload fp;
    std::memset(&fp, 0, sizeof(fp));
    fp.pts_us = pts;
    fp.width = width;
    fp.height = height;
    fp.y_stride = stride;
    fp.uv_stride = stride;
    fp.uv_offset = static_cast<uint32_t>(uv_off);
    fp.flags = force_idr
                   ? static_cast<uint32_t>(VENC_FRAME_FLAG_FORCE_IDR)
                   : 0u;
    char errbuf[128] = {0};
    int rc = 0;
    const bool use_inline = venc_inline_mode() || persistent_fd < 0;
    if (!use_inline) {
        fp.fd_size = persistent_size;
        fp.inline_size = 0;
        std::lock_guard<std::mutex> slk(ctx->send_mu);
        rc = venc_send_msg(ctx->sock_fd, VENC_MSG_ENCODE_FRAME, &fp,
                           static_cast<uint32_t>(sizeof(fp)), persistent_fd, 0,
                           errbuf, sizeof(errbuf));
    } else {
        if (persistent_map == nullptr || uv_end > persistent_size) {
            std::lock_guard<std::mutex> lk(st->mu);
            if (coded_id != VA_INVALID_ID) {
                auto bit = st->buffers.find(coded_id);
                if (bit != st->buffers.end()) {
                    bit->second.coded_error = true;
                }
            }
            ctx->enc_pending.erase(pts);
            clear_picture_state(*ctx);
            st->cv.notify_all();
            return VA_STATUS_ERROR_OPERATION_FAILED;
        }
        fp.fd_size = 0;
        fp.inline_size = static_cast<uint32_t>(uv_end);
        std::vector<uint8_t> payload(sizeof(fp) + static_cast<size_t>(uv_end));
        std::memcpy(payload.data(), &fp, sizeof(fp));
        std::memcpy(payload.data() + sizeof(fp), persistent_map,
                    static_cast<size_t>(uv_end));
        std::lock_guard<std::mutex> slk(ctx->send_mu);
        rc = venc_send_msg(ctx->sock_fd, VENC_MSG_ENCODE_FRAME, payload.data(),
                           static_cast<uint32_t>(payload.size()), -1, 0,
                           errbuf, sizeof(errbuf));
    }
    if (rc != 0) {
        std::lock_guard<std::mutex> lk(st->mu);
        if (coded_id != VA_INVALID_ID) {
            auto bit = st->buffers.find(coded_id);
            if (bit != st->buffers.end()) {
                bit->second.coded_error = true;
            }
        }
        ctx->enc_pending.erase(pts);
        mark_encode_failed_locked(st, *ctx,
                                  std::string("send ENCODE_FRAME failed: ") +
                                      errbuf);
        clear_picture_state(*ctx);
        st->cv.notify_all();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    {
        std::lock_guard<std::mutex> lk(st->mu);
        ++ctx->enc_frame_index;
        clear_picture_state(*ctx);
    }
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] encode ctx=%u pts=%llu %ux%u idr=%d "
                     "coded=%u inline=%d\n",
                     ctx->id, static_cast<unsigned long long>(pts), width,
                     height, force_idr ? 1 : 0, coded_id,
                     use_inline ? 1 : 0);
    }
    return VA_STATUS_SUCCESS;
}

VAStatus wait_coded_buffer_locked(DriverState* st,
                                  std::unique_lock<std::mutex>& lk, Buffer& b,
                                  int timeout_ms) {
    if (!b.coded) {
        return VA_STATUS_SUCCESS;
    }
    if (b.coded_ready) {
        return VA_STATUS_SUCCESS;
    }
    if (b.coded_error) {
        return VA_STATUS_ERROR_ENCODING_ERROR;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms
                                                                   : 0);
    while (!b.coded_ready && !b.coded_error) {
        if (st->cv.wait_until(lk, deadline) == std::cv_status::timeout) {
            break;
        }
    }
    if (b.coded_ready) {
        return VA_STATUS_SUCCESS;
    }
    if (b.coded_error) {
        return VA_STATUS_ERROR_ENCODING_ERROR;
    }
    return VA_STATUS_ERROR_TIMEDOUT;
}

VAStatus vtable_vaTerminate(VADriverContextP ctx) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr, "[u2604_vaapi] vaTerminate\n");
    }
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_SUCCESS;
    }
    std::vector<uint32_t> context_ids;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        context_ids.reserve(st->contexts.size());
        for (const auto& kv : st->contexts) {
            context_ids.push_back(kv.first);
        }
    }
    for (uint32_t id : context_ids) {
        destroy_context_impl(st, id);
    }
    {
        std::lock_guard<std::mutex> lk(st->mu);
        for (auto& kv : st->surfaces) {
            Surface& s = kv.second;
            if (s.dmabuf_fd >= 0) {
                close(s.dmabuf_fd);
                s.dmabuf_fd = -1;
            }
            if (s.local_fd >= 0) {
                close(s.local_fd);
                s.local_fd = -1;
            }
            if (s.pinned_fd >= 0) {
                close(s.pinned_fd);
                s.pinned_fd = -1;
            }
            if (s.persistent_map != nullptr) {
                munmap(s.persistent_map, s.persistent_size);
                s.persistent_map = nullptr;
            }
            if (s.persistent_fd >= 0) {
                close(s.persistent_fd);
                s.persistent_fd = -1;
            }
        }
        st->surfaces.clear();
        for (auto& kv : st->buffers) {
            Buffer& b = kv.second;
            if (b.derived_image && b.mapped_ptr != nullptr) {
                munmap(b.mapped_ptr, b.mapped_len);
                b.mapped_ptr = nullptr;
                const uint64_t sync_flag =
                    b.writable ? kDmaBufSyncWrite : kDmaBufSyncRead;
                (void)dma_buf_sync(b.image_fd, kDmaBufSyncEnd | sync_flag);
            }
            if (b.image_fd >= 0) {
                close(b.image_fd);
                b.image_fd = -1;
            }
        }
        st->buffers.clear();
        st->images.clear();
        st->configs.clear();
        st->cv.notify_all();
    }
    delete st;
    ctx->pDriverData = nullptr;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaQueryConfigProfiles(VADriverContextP ctx,
                                      VAProfile* profile_list,
                                      int* num_profiles) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr, "[u2604_vaapi] vaQueryConfigProfiles\n");
    }
    if (get_state(ctx) == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (profile_list == nullptr || num_profiles == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    int out_count = 0;
    const int total = static_cast<int>(sizeof(kSupportedProfiles) /
                                       sizeof(kSupportedProfiles[0]));
    for (int i = 0; i < total; ++i) {
        if (profile_supported(kSupportedProfiles[i])) {
            profile_list[out_count++] = kSupportedProfiles[i];
        }
    }
    *num_profiles = out_count;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaQueryConfigEntrypoints(VADriverContextP ctx,
                                         VAProfile profile,
                                         VAEntrypoint* entrypoint_list,
                                         int* num_entrypoints) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr, "[u2604_vaapi] vaQueryConfigEntrypoints profile=%d\n",
                     static_cast<int>(profile));
    }
    if (get_state(ctx) == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (entrypoint_list == nullptr || num_entrypoints == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (!profile_supported(profile)) {
        *num_entrypoints = 0;
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    }
    int count = 0;
    entrypoint_list[count++] = VAEntrypointVLD;
    if (venc_available() && encode_profile_supported(profile)) {
        entrypoint_list[count++] = VAEntrypointEncSlice;
    }
    *num_entrypoints = count;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaGetConfigAttributes(VADriverContextP ctx, VAProfile profile,
                                      VAEntrypoint entrypoint,
                                      VAConfigAttrib* attrib_list,
                                      int num_attribs) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaGetConfigAttributes profile=%d ep=%d n=%d\n",
                     static_cast<int>(profile), static_cast<int>(entrypoint),
                     num_attribs);
    }
    if (get_state(ctx) == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (!profile_supported(profile)) {
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    }
    if (attrib_list == nullptr || num_attribs < 0) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (entrypoint == VAEntrypointEncSlice) {
        if (!encode_profile_supported(profile) || !venc_available()) {
            return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
        }
        for (int i = 0; i < num_attribs; ++i) {
            switch (attrib_list[i].type) {
                case VAConfigAttribRTFormat:
                    attrib_list[i].value = VA_RT_FORMAT_YUV420;
                    break;
                case VAConfigAttribRateControl:
                    attrib_list[i].value =
                        VA_RC_CQP | VA_RC_CBR | VA_RC_VBR;
                    break;
                case VAConfigAttribEncPackedHeaders:
                    attrib_list[i].value = VA_ENC_PACKED_HEADER_NONE;
                    break;
                case VAConfigAttribEncMaxRefFrames:
                    attrib_list[i].value = 1u;
                    break;
                case VAConfigAttribEncMaxSlices:
                    attrib_list[i].value = 1u;
                    break;
                case VAConfigAttribEncSliceStructure:
                    attrib_list[i].value =
                        VA_ENC_SLICE_STRUCTURE_POWER_OF_TWO_ROWS;
                    break;
                case VAConfigAttribEncInterlaced:
                    attrib_list[i].value = VA_ENC_INTERLACED_NONE;
                    break;
                case VAConfigAttribMaxPictureWidth:
                    attrib_list[i].value = kMaxEncodeDim;
                    break;
                case VAConfigAttribMaxPictureHeight:
                    attrib_list[i].value = kMaxEncodeDim;
                    break;
                default:
                    attrib_list[i].value = VA_ATTRIB_NOT_SUPPORTED;
                    break;
            }
        }
        return VA_STATUS_SUCCESS;
    }
    if (entrypoint != VAEntrypointVLD) {
        return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
    }
    for (int i = 0; i < num_attribs; ++i) {
        switch (attrib_list[i].type) {
            case VAConfigAttribRTFormat:
                attrib_list[i].value =
                    (profile == VAProfileHEVCMain10)
                        ? (VA_RT_FORMAT_YUV420_10 | VA_RT_FORMAT_YUV420)
                        : VA_RT_FORMAT_YUV420;
                break;
            case VAConfigAttribDecSliceMode:
                attrib_list[i].value = VA_DEC_SLICE_MODE_NORMAL;
                break;
            case VAConfigAttribDecProcessing:
                attrib_list[i].value = VA_DEC_PROCESSING_NONE;
                break;
            case VAConfigAttribMaxPictureWidth:
                attrib_list[i].value = kMaxPictureDim;
                break;
            case VAConfigAttribMaxPictureHeight:
                attrib_list[i].value = kMaxPictureDim;
                break;
            case VAConfigAttribDecAV1Features:
                attrib_list[i].value =
                    (profile == VAProfileAV1Profile0) ? 0u : VA_ATTRIB_NOT_SUPPORTED;
                break;
            default:
                attrib_list[i].value = VA_ATTRIB_NOT_SUPPORTED;
                break;
        }
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaCreateConfig(VADriverContextP ctx, VAProfile profile,
                               VAEntrypoint entrypoint,
                               VAConfigAttrib* attrib_list,
                               int num_attribs, VAConfigID* config_id) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaCreateConfig profile=%d ep=%d n=%d\n",
                     static_cast<int>(profile), static_cast<int>(entrypoint),
                     num_attribs);
    }
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (!profile_supported(profile)) {
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    }
    if (entrypoint == VAEntrypointEncSlice) {
        if (!encode_profile_supported(profile) || !venc_available()) {
            return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
        }
    } else if (entrypoint != VAEntrypointVLD) {
        return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
    }
    if (config_id == nullptr || num_attribs < 0 ||
        (num_attribs > 0 && attrib_list == nullptr)) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    Config cfg;
    cfg.profile = profile;
    cfg.entrypoint = entrypoint;
    bool have_rt = false;
    if (entrypoint == VAEntrypointEncSlice) {
        uint32_t rc_bits = 0;
        constexpr uint32_t kSupportedRc =
            VA_RC_CQP | VA_RC_CBR | VA_RC_VBR;
        for (int i = 0; i < num_attribs; ++i) {
            const VAConfigAttrib& in = attrib_list[i];
            if (in.type == VAConfigAttribRTFormat) {
                if (in.value != 0 && (in.value & VA_RT_FORMAT_YUV420) == 0) {
                    return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
                }
                have_rt = true;
            } else if (in.type == VAConfigAttribRateControl) {
                if (in.value != 0) {
                    if ((in.value & ~kSupportedRc) != 0 ||
                        (in.value & kSupportedRc) == 0) {
                        return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
                    }
                    rc_bits = in.value;
                }
            } else if (in.type == VAConfigAttribEncPackedHeaders) {
                if (in.value != VA_ENC_PACKED_HEADER_NONE) {
                    return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
                }
            } else if (in.type == VAConfigAttribEncInterlaced) {
                if (in.value != 0 &&
                    in.value != VA_ENC_INTERLACED_NONE) {
                    return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
                }
            }
        }
        uint32_t selected_rc = VA_RC_VBR;
        if ((rc_bits & VA_RC_CQP) != 0) {
            selected_rc = VA_RC_CQP;
        } else if ((rc_bits & VA_RC_CBR) != 0) {
            selected_rc = VA_RC_CBR;
        } else if ((rc_bits & VA_RC_VBR) != 0) {
            selected_rc = VA_RC_VBR;
        }
        cfg.rate_control = selected_rc;
        auto add_attr = [&cfg](VAConfigAttribType type, uint32_t value) {
            VAConfigAttrib a;
            std::memset(&a, 0, sizeof(a));
            a.type = type;
            a.value = value;
            cfg.attribs.push_back(a);
        };
        add_attr(VAConfigAttribRTFormat, VA_RT_FORMAT_YUV420);
        add_attr(VAConfigAttribRateControl, selected_rc);
        add_attr(VAConfigAttribEncPackedHeaders, VA_ENC_PACKED_HEADER_NONE);
        add_attr(VAConfigAttribEncMaxRefFrames, 1u);
        add_attr(VAConfigAttribEncMaxSlices, 1u);
        add_attr(VAConfigAttribEncSliceStructure,
                 VA_ENC_SLICE_STRUCTURE_POWER_OF_TWO_ROWS);
        add_attr(VAConfigAttribMaxPictureWidth, kMaxEncodeDim);
        add_attr(VAConfigAttribMaxPictureHeight, kMaxEncodeDim);
        std::lock_guard<std::mutex> lk(st->mu);
        const uint32_t id = alloc_id_locked(st);
        st->configs[id] = cfg;
        *config_id = id;
        return VA_STATUS_SUCCESS;
    }
    for (int i = 0; i < num_attribs; ++i) {
        const VAConfigAttrib& in = attrib_list[i];
        if (in.type == VAConfigAttribRTFormat) {
            const uint32_t supported_rt =
                (profile == VAProfileHEVCMain10)
                    ? (VA_RT_FORMAT_YUV420_10 | VA_RT_FORMAT_YUV420)
                    : VA_RT_FORMAT_YUV420;
            if (in.value != 0 && (in.value & supported_rt) == 0) {
                return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
            }
            VAConfigAttrib out = in;
            out.value = (profile == VAProfileHEVCMain10 &&
                         (in.value & VA_RT_FORMAT_YUV420_10) != 0)
                            ? VA_RT_FORMAT_YUV420_10
                            : VA_RT_FORMAT_YUV420;
            cfg.attribs.push_back(out);
            have_rt = true;
        } else if (in.type == VAConfigAttribDecSliceMode) {
            if (in.value != 0 && in.value != VA_DEC_SLICE_MODE_NORMAL) {
                return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
            }
            VAConfigAttrib out = in;
            out.value = VA_DEC_SLICE_MODE_NORMAL;
            cfg.attribs.push_back(out);
        } else if (in.type == VAConfigAttribDecProcessing) {
            if (in.value != 0 && in.value != VA_DEC_PROCESSING_NONE) {
                return VA_STATUS_ERROR_UNSUPPORTED_FILTER;
            }
            VAConfigAttrib out = in;
            out.value = VA_DEC_PROCESSING_NONE;
            cfg.attribs.push_back(out);
        } else {
            // Unknown / read-only attributes are accepted but not stored.
        }
    }
    if (!have_rt) {
        VAConfigAttrib rt;
        std::memset(&rt, 0, sizeof(rt));
        rt.type = VAConfigAttribRTFormat;
        rt.value = VA_RT_FORMAT_YUV420;
        cfg.attribs.push_back(rt);
    }
    {
        VAConfigAttrib sm;
        std::memset(&sm, 0, sizeof(sm));
        sm.type = VAConfigAttribDecSliceMode;
        sm.value = VA_DEC_SLICE_MODE_NORMAL;
        cfg.attribs.push_back(sm);
    }
    {
        VAConfigAttrib mw;
        std::memset(&mw, 0, sizeof(mw));
        mw.type = VAConfigAttribMaxPictureWidth;
        mw.value = kMaxPictureDim;
        cfg.attribs.push_back(mw);
        VAConfigAttrib mh;
        std::memset(&mh, 0, sizeof(mh));
        mh.type = VAConfigAttribMaxPictureHeight;
        mh.value = kMaxPictureDim;
        cfg.attribs.push_back(mh);
    }
    std::lock_guard<std::mutex> lk(st->mu);
    const uint32_t id = alloc_id_locked(st);
    cfg.profile = profile;
    st->configs[id] = cfg;
    *config_id = id;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaDestroyConfig(VADriverContextP ctx, VAConfigID config_id) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->configs.find(config_id);
    if (it == st->configs.end()) {
        return VA_STATUS_ERROR_INVALID_CONFIG;
    }
    st->configs.erase(it);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaQueryConfigAttributes(VADriverContextP ctx,
                                        VAConfigID config_id,
                                        VAProfile* profile,
                                        VAEntrypoint* entrypoint,
                                        VAConfigAttrib* attrib_list,
                                        int* num_attribs) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (profile == nullptr || entrypoint == nullptr || num_attribs == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->configs.find(config_id);
    if (it == st->configs.end()) {
        return VA_STATUS_ERROR_INVALID_CONFIG;
    }
    const Config& cfg = it->second;
    *profile = cfg.profile;
    *entrypoint = cfg.entrypoint;
    const int count = static_cast<int>(cfg.attribs.size());
    if (attrib_list != nullptr) {
        for (int i = 0; i < count; ++i) {
            attrib_list[i] = cfg.attribs[static_cast<size_t>(i)];
        }
    }
    *num_attribs = count;
    return VA_STATUS_SUCCESS;
}

VAStatus create_surfaces_common(DriverState* st, unsigned int format,
                                unsigned int width, unsigned int height,
                                VASurfaceID* surfaces,
                                unsigned int num_surfaces,
                                VASurfaceAttrib* attrib_list,
                                unsigned int num_attribs) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaCreateSurfaces fmt=0x%x %ux%u n=%u nattr=%u\n",
                     format, width, height, num_surfaces, num_attribs);
    }
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (surfaces == nullptr || num_surfaces == 0) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (width == 0 || height == 0) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (width > kMaxPictureDim || height > kMaxPictureDim) {
        return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
    }
    const uint32_t allowed_rt =
        p010_enabled() ? (VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_YUV420_10)
                       : VA_RT_FORMAT_YUV420;
    if (format != 0 && (format & allowed_rt) == 0) {
        return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
    }
    bool req_p010 = (format == VA_RT_FORMAT_YUV420_10);
    if (attrib_list != nullptr) {
        for (unsigned int i = 0; i < num_attribs; ++i) {
            const VASurfaceAttrib& a = attrib_list[i];
            switch (a.type) {
                case VASurfaceAttribPixelFormat: {
                    const uint32_t pf = static_cast<uint32_t>(a.value.value.i);
                    const bool ok_pf =
                        pf == VA_FOURCC_NV12 ||
                        (p010_enabled() && pf == VA_FOURCC_P010);
                    if (!ok_pf) {
                        return VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
                    }
                    req_p010 = (pf == VA_FOURCC_P010);
                    break;
                }
                case VASurfaceAttribMemoryType: {
                    const uint32_t mem =
                        static_cast<uint32_t>(a.value.value.i);
                    if ((mem & (VA_SURFACE_ATTRIB_MEM_TYPE_VA |
                                VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2)) == 0u) {
                        return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
                    }
                    break;
                }
                case VASurfaceAttribExternalBufferDescriptor:
                    return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
                default:
                    break;
            }
        }
    }
    std::lock_guard<std::mutex> lk(st->mu);
    if (num_surfaces > 1024u) {
        return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
    }
    std::vector<VASurfaceID> ids;
    ids.reserve(num_surfaces);
    for (unsigned int i = 0; i < num_surfaces; ++i) {
        const uint32_t id = alloc_id_locked(st);
        Surface s;
        s.id = id;
        s.width = width;
        s.height = height;
        s.format = format;
        s.is_p010 = req_p010;
        st->surfaces[id] = std::move(s);
        ids.push_back(id);
    }
    for (unsigned int i = 0; i < num_surfaces; ++i) {
        surfaces[i] = ids[i];
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaCreateSurfaces(VADriverContextP ctx, int width, int height,
                                 int format, int num_surfaces,
                                 VASurfaceID* surfaces) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (width <= 0 || height <= 0 || num_surfaces <= 0) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    return create_surfaces_common(
        st, format < 0 ? 0u : static_cast<unsigned int>(format),
        static_cast<unsigned int>(width), static_cast<unsigned int>(height),
        surfaces, static_cast<unsigned int>(num_surfaces), nullptr, 0);
}

VAStatus vtable_vaCreateSurfaces2(VADriverContextP ctx, unsigned int format,
                                  unsigned int width, unsigned int height,
                                  VASurfaceID* surfaces,
                                  unsigned int num_surfaces,
                                  VASurfaceAttrib* attrib_list,
                                  unsigned int num_attribs) {
    return create_surfaces_common(get_state(ctx), format, width, height,
                                  surfaces, num_surfaces, attrib_list,
                                  num_attribs);
}

VAStatus vtable_vaDestroySurfaces(VADriverContextP ctx,
                                  VASurfaceID* surface_list,
                                  int num_surfaces) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (surface_list == nullptr || num_surfaces <= 0) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    std::vector<ReleaseItem> releases;
    bool all_valid = true;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        for (int i = 0; i < num_surfaces; ++i) {
            const VASurfaceID id = surface_list[i];
            auto it = st->surfaces.find(id);
            if (it == st->surfaces.end()) {
                all_valid = false;
                continue;
            }
            Surface& s = it->second;
            release_surface_lease_locked(st, s, releases);
            if (s.local_fd >= 0) {
                close(s.local_fd);
                s.local_fd = -1;
            }
            if (s.pinned_fd >= 0) {
                close(s.pinned_fd);
                s.pinned_fd = -1;
            }
            if (s.persistent_map != nullptr) {
                munmap(s.persistent_map, s.persistent_size);
                s.persistent_map = nullptr;
            }
            if (s.persistent_fd >= 0) {
                close(s.persistent_fd);
                s.persistent_fd = -1;
            }
            for (auto& ckv : st->contexts) {
                remove_pending_for_surface_locked(*ckv.second, id);
            }
            st->surfaces.erase(it);
        }
        st->cv.notify_all();
    }
    send_releases(releases);
    return all_valid ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_INVALID_SURFACE;
}

VAStatus vtable_vaCreateContext(VADriverContextP ctx, VAConfigID config_id,
                                int picture_width, int picture_height,
                                int flag, VASurfaceID* render_targets,
                                int num_render_targets,
                                VAContextID* context) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaCreateContext cfg=%u %dx%d nsurf=%d\n",
                     static_cast<unsigned>(config_id), picture_width,
                     picture_height, num_render_targets);
    }
    (void)flag;
    (void)render_targets;
    (void)num_render_targets;
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (context == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (picture_width <= 0 || picture_height <= 0 ||
        static_cast<uint32_t>(picture_width) > kMaxPictureDim ||
        static_cast<uint32_t>(picture_height) > kMaxPictureDim) {
        return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
    }
    VAProfile profile = VAProfileNone;
    VAEntrypoint cfg_entrypoint = VAEntrypointVLD;
    uint32_t cfg_rate_control = VA_RC_VBR;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        auto cit = st->configs.find(config_id);
        if (cit == st->configs.end()) {
            return VA_STATUS_ERROR_INVALID_CONFIG;
        }
        profile = cit->second.profile;
        cfg_entrypoint = cit->second.entrypoint;
        cfg_rate_control = cit->second.rate_control;
    }
    const bool is_encode = (cfg_entrypoint == VAEntrypointEncSlice);
    if (is_encode) {
        if (!venc_available() || !encode_profile_supported(profile)) {
            return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
        }
        if (picture_width <= 0 || picture_height <= 0 ||
            static_cast<uint32_t>(picture_width) > kMaxEncodeDim ||
            static_cast<uint32_t>(picture_height) > kMaxEncodeDim ||
            (static_cast<uint32_t>(picture_width) % VENC_ALIGN) != 0 ||
            (static_cast<uint32_t>(picture_height) % VENC_ALIGN) != 0) {
            return VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
        }
    }
    CodecKind codec = CodecKind::H264;
    if (!codec_for_profile(profile, &codec)) {
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    }
    const int fd = is_encode ? connect_venc_socket() : connect_vdec_socket();
    if (fd < 0) {
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    auto ctx_sp = std::make_shared<Context>();
    ctx_sp->profile = profile;
    ctx_sp->codec = codec;
    ctx_sp->width = static_cast<uint32_t>(picture_width);
    ctx_sp->height = static_cast<uint32_t>(picture_height);
    ctx_sp->sock_fd = fd;
    ctx_sp->is_encode = is_encode;
    ctx_sp->enc_rate_control = cfg_rate_control;
    ctx_sp->open_width = ctx_sp->width;
    ctx_sp->open_height = ctx_sp->height;
    ctx_sp->enc_open_width = ctx_sp->width;
    ctx_sp->enc_open_height = ctx_sp->height;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        ctx_sp->id = alloc_id_locked(st);
        st->contexts[ctx_sp->id] = ctx_sp;
    }
    try {
        if (ctx_sp->is_encode) {
            ctx_sp->rx_thread = std::thread(encode_rx_loop, st, ctx_sp);
        } else {
            ctx_sp->rx_thread = std::thread(context_rx_loop, st, ctx_sp);
        }
        ctx_sp->rx_started = true;
    } catch (...) {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            st->contexts.erase(ctx_sp->id);
        }
        close(fd);
        ctx_sp->sock_fd = -1;
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    *context = ctx_sp->id;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaDestroyContext(VADriverContextP ctx, VAContextID context) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        found = st->contexts.find(context) != st->contexts.end();
    }
    if (!found) {
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    }
    destroy_context_impl(st, context);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaCreateBuffer(VADriverContextP ctx, VAContextID context,
                               VABufferType type, unsigned int size,
                               unsigned int num_elements, void* data,
                               VABufferID* buf_id) {
    (void)context;
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (buf_id == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (size != 0 &&
        static_cast<size_t>(num_elements) >
            kMaxBufferBytes / static_cast<size_t>(size)) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    const size_t total = static_cast<size_t>(size) * num_elements;
    if (total > kMaxBufferBytes) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    Buffer b;
    b.type = type;
    b.elem_size = size;
    b.num_elements = num_elements;
    if (type == VAEncCodedBufferType) {
        b.coded = true;
        if (vaapi_trace_enabled()) {
            std::fprintf(stderr,
                         "[u2604_vaapi] vaCreateBuffer coded size=%u n=%u\n",
                         size, num_elements);
        }
    } else {
        try {
            b.data.assign(total, 0);
        } catch (...) {
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
        }
        if (data != nullptr && total > 0) {
            std::memcpy(b.data.data(), data, total);
        }
    }
    std::lock_guard<std::mutex> lk(st->mu);
    const uint32_t id = alloc_id_locked(st);
    b.id = id;
    st->buffers[id] = std::move(b);
    if (vaapi_trace_enabled() && type == VAEncCodedBufferType) {
        std::fprintf(stderr, "[u2604_vaapi] coded buffer id=%u\n", id);
    }
    *buf_id = id;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaBufferSetNumElements(VADriverContextP ctx,
                                       VABufferID buf_id,
                                       unsigned int num_elements) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->buffers.find(buf_id);
    if (it == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    Buffer& b = it->second;
    if (b.derived_image) {
        return VA_STATUS_ERROR_UNSUPPORTED_BUFFERTYPE;
    }
    const size_t total = static_cast<size_t>(b.elem_size) * num_elements;
    if (total > kMaxBufferBytes) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    try {
        b.data.resize(total, 0);
    } catch (...) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    b.num_elements = num_elements;
    return VA_STATUS_SUCCESS;
}

void destroy_buffer_locked(DriverState* st, VABufferID buf_id) {
    auto it = st->buffers.find(buf_id);
    if (it == st->buffers.end()) {
        return;
    }
    Buffer& b = it->second;
    if (b.derived_image) {
        if (b.mapped_ptr != nullptr) {
            munmap(b.mapped_ptr, b.mapped_len);
            b.mapped_ptr = nullptr;
            b.mapped_len = 0;
            const uint64_t sync_flag =
                b.writable ? kDmaBufSyncWrite : kDmaBufSyncRead;
            (void)dma_buf_sync(b.image_fd, kDmaBufSyncEnd | sync_flag);
        }
        if (b.image_fd >= 0) {
            close(b.image_fd);
            b.image_fd = -1;
        }
    }
    st->buffers.erase(it);
}

VAStatus vtable_vaBufferInfo(VADriverContextP ctx, VABufferID buf_id,
                             VABufferType* type, unsigned int* size,
                             unsigned int* num_elements) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->buffers.find(buf_id);
    if (it == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    const Buffer& b = it->second;
    if (type != nullptr) {
        *type = b.type;
    }
    if (size != nullptr) {
        *size = b.elem_size;
    }
    if (num_elements != nullptr) {
        *num_elements = b.num_elements;
    }
    return VA_STATUS_SUCCESS;
}

VAStatus map_buffer_impl(DriverState* st, VABufferID buf_id, void** pbuf) {
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (pbuf == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    std::unique_lock<std::mutex> lk(st->mu);
    auto it = st->buffers.find(buf_id);
    if (it == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    Buffer& b = it->second;
    if (b.coded || b.type == VAEncCodedBufferType) {
        b.coded = true;
        if (vaapi_trace_enabled()) {
            std::fprintf(stderr,
                         "[u2604_vaapi] vaMapBuffer coded id=%u ready=%d err=%d\n",
                         buf_id, b.coded_ready ? 1 : 0, b.coded_error ? 1 : 0);
        }
        if (!b.coded_ready && !b.coded_error) {
            const VAStatus w =
                wait_coded_buffer_locked(st, lk, b, kEncodeTimeoutMs);
            if (w != VA_STATUS_SUCCESS) {
                return w;
            }
        }
        if (b.coded_error) {
            return VA_STATUS_ERROR_ENCODING_ERROR;
        }
        if (b.coded_map_bytes.empty() && !b.coded_payload.empty()) {
            b.coded_map_bytes = b.coded_payload;
        }
        VACodedBufferSegment* seg = &b.coded_segment;
        std::memset(seg, 0, sizeof(*seg));
        seg->size = static_cast<uint32_t>(b.coded_map_bytes.size());
        seg->bit_offset = 0;
        seg->status = 0;
        seg->reserved = 0;
        seg->buf =
            b.coded_map_bytes.empty() ? nullptr : b.coded_map_bytes.data();
        seg->next = nullptr;
        ++b.map_count;
        *pbuf = seg;
        return VA_STATUS_SUCCESS;
    }
    if (b.derived_image) {
        if (b.image_fd < 0) {
            return VA_STATUS_ERROR_INVALID_BUFFER;
        }
        if (b.mapped_ptr == nullptr) {
            const uint64_t sync_flag =
                b.writable ? kDmaBufSyncWrite : kDmaBufSyncRead;
            const int prot = PROT_READ | (b.writable ? PROT_WRITE : 0);
            (void)dma_buf_sync(b.image_fd, kDmaBufSyncStart | sync_flag);
            void* p = mmap(nullptr, static_cast<size_t>(b.image_size),
                           prot, MAP_SHARED, b.image_fd, 0);
            if (p == MAP_FAILED) {
                (void)dma_buf_sync(b.image_fd,
                                   kDmaBufSyncEnd | sync_flag);
                return VA_STATUS_ERROR_OPERATION_FAILED;
            }
            b.mapped_ptr = p;
            b.mapped_len = static_cast<size_t>(b.image_size);
            b.map_count = 1;
        } else {
            ++b.map_count;
        }
        *pbuf = b.mapped_ptr;
        return VA_STATUS_SUCCESS;
    }
    ++b.map_count;
    *pbuf = b.data.empty() ? nullptr : b.data.data();
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaMapBuffer(VADriverContextP ctx, VABufferID buf_id,
                            void** pbuf) {
    return map_buffer_impl(get_state(ctx), buf_id, pbuf);
}

VAStatus vtable_vaMapBuffer2(VADriverContextP ctx, VABufferID buf_id,
                             void** pbuf, uint32_t flags) {
    (void)flags;
    return map_buffer_impl(get_state(ctx), buf_id, pbuf);
}

VAStatus vtable_vaUnmapBuffer(VADriverContextP ctx, VABufferID buf_id) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->buffers.find(buf_id);
    if (it == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    Buffer& b = it->second;
    if (b.derived_image) {
        if (b.map_count > 0) {
            --b.map_count;
        }
        if (b.map_count == 0 && b.mapped_ptr != nullptr) {
            munmap(b.mapped_ptr, b.mapped_len);
            b.mapped_ptr = nullptr;
            b.mapped_len = 0;
            const uint64_t sync_flag =
                b.writable ? kDmaBufSyncWrite : kDmaBufSyncRead;
            (void)dma_buf_sync(b.image_fd, kDmaBufSyncEnd | sync_flag);
        }
    } else if (b.map_count > 0) {
        --b.map_count;
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaDestroyBuffer(VADriverContextP ctx, VABufferID buffer_id) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    if (st->buffers.find(buffer_id) == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    destroy_buffer_locked(st, buffer_id);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaBeginPicture(VADriverContextP ctx, VAContextID context,
                               VASurfaceID render_target) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr, "[u2604_vaapi] vaBeginPicture ctx=%u surf=%u\n",
                     static_cast<unsigned>(context),
                     static_cast<unsigned>(render_target));
    }
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::vector<ReleaseItem> releases;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        auto ctx_sp = get_context(st, context);
        if (!ctx_sp) {
            return VA_STATUS_ERROR_INVALID_CONTEXT;
        }
        auto sit = st->surfaces.find(render_target);
        if (sit == st->surfaces.end()) {
            return VA_STATUS_ERROR_INVALID_SURFACE;
        }
        Surface& s = sit->second;
        if (ctx_sp->is_encode) {
            ++s.generation;
            clear_picture_state(*ctx_sp);
            ctx_sp->in_picture = true;
            ctx_sp->render_target = render_target;
            ctx_sp->render_gen = s.generation;
            return VA_STATUS_SUCCESS;
        }
        release_surface_lease_locked(st, s, releases);
        if (s.local_fd >= 0) {
            close(s.local_fd);
            s.local_fd = -1;
            s.local_size = 0;
        }
        if (s.pinned_fd >= 0) {
            close(s.pinned_fd);
            s.pinned_fd = -1;
        }
        s.has_frame = false;
        s.waiting = true;
        s.error = false;
        s.synced = false;
        s.exported = false;
        s.frame_width = 0;
        s.frame_height = 0;
        s.stride = 0;
        s.slice_height = 0;
        s.y_offset = 0;
        s.uv_offset = 0;
        s.dmabuf_size = 0;
        ++s.generation;
        s.owner_ctx = ctx_sp->id;
        remove_pending_for_surface_locked(*ctx_sp, render_target);
        clear_picture_state(*ctx_sp);
        ctx_sp->in_picture = true;
        ctx_sp->render_target = render_target;
        ctx_sp->render_gen = s.generation;
        st->cv.notify_all();
    }
    send_releases(releases);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaRenderPicture(VADriverContextP ctx, VAContextID context,
                                VABufferID* buffers, int num_buffers) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (buffers == nullptr || num_buffers < 0) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto ctx_sp = get_context(st, context);
    if (!ctx_sp) {
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    }
    Context& c = *ctx_sp;
    if (!c.in_picture) {
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    }
    if (c.is_encode) {
        for (int i = 0; i < num_buffers; ++i) {
            auto bit = st->buffers.find(buffers[i]);
            if (bit == st->buffers.end()) {
                return VA_STATUS_ERROR_INVALID_BUFFER;
            }
            Buffer& b = bit->second;
            if (vaapi_trace_enabled()) {
                std::fprintf(stderr,
                             "[u2604_vaapi] enc render buf=%u type=%u size=%zu\n",
                             buffers[i], static_cast<unsigned>(b.type),
                             b.data.size());
            }
            switch (b.type) {
                case VAEncSequenceParameterBufferType:
                    c.enc_seq_raw = b.data;
                    c.enc_have_seq = true;
                    break;
                case VAEncPictureParameterBufferType:
                    c.enc_pic_raw = b.data;
                    c.enc_have_pic = true;
                    break;
                case VAEncSliceParameterBufferType:
                    c.enc_slice_raw = b.data;
                    c.enc_have_slice = true;
                    break;
                case VAEncMiscParameterBufferType:
                    parse_enc_misc(c, b.data);
                    break;
                case VAEncPackedHeaderParameterBufferType:
                case VAEncPackedHeaderDataBufferType:
                    break;
                case VAEncCodedBufferType:
                    c.enc_coded_buf_rendered = buffers[i];
                    b.coded = true;
                    break;
                default:
                    break;
            }
        }
        return VA_STATUS_SUCCESS;
    }
    for (int i = 0; i < num_buffers; ++i) {
        auto bit = st->buffers.find(buffers[i]);
        if (bit == st->buffers.end()) {
            return VA_STATUS_ERROR_INVALID_BUFFER;
        }
        const Buffer& b = bit->second;
        switch (b.type) {
            case VAPictureParameterBufferType:
                c.pp_raw = b.data;
                c.have_pp = true;
                break;
            case VAIQMatrixBufferType:
                c.iq_raw = b.data;
                c.have_iq = true;
                break;
            case VASliceParameterBufferType: {
                const size_t total = b.data.size();
                size_t elem = b.elem_size;
                if (elem == 0 || elem > total) {
                    elem = total;
                }
                if (elem == 0) {
                    break;
                }
                size_t off = 0;
                while (off + elem <= total) {
                    Context::SliceEntry e;
                    e.has_param = true;
                    e.param_raw.assign(b.data.begin() + static_cast<long>(off),
                                       b.data.begin() + static_cast<long>(off + elem));
                    c.slices.push_back(std::move(e));
                    off += elem;
                }
                break;
            }
            case VASliceDataBufferType: {
                const std::vector<uint8_t>& d = b.data;
                size_t idx = c.slices.size();
                if (!c.slices.empty()) {
                    const Context::SliceEntry& last = c.slices.back();
                    if (last.has_param && last.has_data &&
                        (last.data_flag == VA_SLICE_DATA_FLAG_BEGIN ||
                         last.data_flag == VA_SLICE_DATA_FLAG_MIDDLE)) {
                        idx = c.slices.size() - 1;
                    }
                }
                if (idx == c.slices.size()) {
                    for (size_t j = 0; j < c.slices.size(); ++j) {
                        if (c.slices[j].has_param && !c.slices[j].has_data) {
                            idx = j;
                            break;
                        }
                    }
                }
                if (idx == c.slices.size()) {
                    for (size_t j = 0; j < c.slices.size(); ++j) {
                        if (!c.slices[j].has_param && !c.slices[j].has_data) {
                            idx = j;
                            break;
                        }
                    }
                }
                if (idx == c.slices.size()) {
                    c.slices.push_back(Context::SliceEntry{});
                    idx = c.slices.size() - 1;
                }
                Context::SliceEntry& e = c.slices[idx];
                uint32_t offset = 0;
                uint32_t size = 0;
                uint32_t sflag = VA_SLICE_DATA_FLAG_ALL;
                if (e.has_param &&
                    e.param_raw.size() >= sizeof(VASliceParameterBufferBase)) {
                    VASliceParameterBufferBase base;
                    std::memcpy(&base, e.param_raw.data(), sizeof(base));
                    offset = base.slice_data_offset;
                    size = base.slice_data_size;
                    sflag = base.slice_data_flag;
                } else {
                    offset = 0;
                    size = static_cast<uint32_t>(d.size());
                    sflag = VA_SLICE_DATA_FLAG_ALL;
                }
                if (offset > d.size()) {
                    offset = static_cast<uint32_t>(d.size());
                }
                if (size == 0 ||
                    static_cast<uint64_t>(offset) + size > d.size()) {
                    size = static_cast<uint32_t>(d.size() - offset);
                }
                if (!e.has_data) {
                    e.has_data = true;
                    e.data.clear();
                }
                e.data.insert(e.data.end(),
                              d.begin() + static_cast<long>(offset),
                              d.begin() + static_cast<long>(offset + size));
                e.data_offset = offset;
                e.data_size = size;
                e.data_flag = sflag;
                break;
            }
            default:
                break;
        }
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaEndPicture(VADriverContextP ctx, VAContextID context) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr, "[u2604_vaapi] vaEndPicture ctx=%u\n",
                     static_cast<unsigned>(context));
    }
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::shared_ptr<Context> ctx_sp;
    bool need_reconnect = false;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        ctx_sp = get_context(st, context);
        if (!ctx_sp) {
            return VA_STATUS_ERROR_INVALID_CONTEXT;
        }
        if (!ctx_sp->in_picture) {
            return VA_STATUS_ERROR_INVALID_CONTEXT;
        }
        need_reconnect = ctx_sp->eos_sent;
    }
    if (ctx_sp->is_encode) {
        return encode_end_picture_impl(st, ctx_sp);
    }
    if (need_reconnect) {
        if (!reconnect_context_after_eos(st, ctx_sp)) {
            std::lock_guard<std::mutex> lk(st->mu);
            auto sit = st->surfaces.find(ctx_sp->render_target);
            if (sit != st->surfaces.end() &&
                sit->second.generation == ctx_sp->render_gen) {
                sit->second.waiting = false;
                sit->second.error = true;
            }
            clear_picture_state(*ctx_sp);
            st->cv.notify_all();
            return VA_STATUS_ERROR_OPERATION_FAILED;
        }
    }
    std::vector<uint8_t> packet;
    std::vector<uint8_t> csd;
    uint32_t pkt_flags = 0;
    uint64_t pts = 0;
    VASurfaceID target = VA_INVALID_SURFACE;
    uint64_t target_gen = 0;
    bool have_packet = false;
    bool need_open = false;
    uint32_t open_w = 0;
    uint32_t open_h = 0;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        Context& c = *ctx_sp;
        if (!c.in_picture) {
            return VA_STATUS_ERROR_INVALID_CONTEXT;
        }
        target = c.render_target;
        target_gen = c.render_gen;
        auto sit = st->surfaces.find(target);
        if (sit == st->surfaces.end() || sit->second.generation != target_gen) {
            clear_picture_state(c);
            return VA_STATUS_ERROR_INVALID_SURFACE;
        }
        have_packet = build_picture_packet(c, packet, csd, pkt_flags);
        if (!have_packet) {
            if (sit->second.generation == target_gen) {
                sit->second.waiting = false;
                sit->second.owner_ctx = 0;
            }
            clear_picture_state(c);
            st->cv.notify_all();
            return VA_STATUS_SUCCESS;
        }
        if (!c.open_ok) {
            need_open = true;
            open_w = c.width != 0 ? c.width : c.open_width;
            open_h = c.height != 0 ? c.height : c.open_height;
        }
        pts = c.next_pts++;
        PendingPic pp;
        pp.ctx_id = c.id;
        pp.surface_id = target;
        pp.surface_gen = target_gen;
        pp.pts_us = pts;
        c.pending[pts] = pp;
        c.pending_order.push_back(pts);
        clear_picture_state(c);
    }

    if (need_open) {
        if (!ensure_open(st, ctx_sp, open_w, open_h, csd)) {
            std::lock_guard<std::mutex> lk(st->mu);
            ctx_sp->pending.erase(pts);
            auto oit = std::find(ctx_sp->pending_order.begin(),
                                 ctx_sp->pending_order.end(), pts);
            if (oit != ctx_sp->pending_order.end()) {
                ctx_sp->pending_order.erase(oit);
            }
            auto sit = st->surfaces.find(target);
            if (sit != st->surfaces.end() &&
                sit->second.generation == target_gen) {
                sit->second.waiting = false;
                sit->second.error = true;
            }
            st->cv.notify_all();
            return VA_STATUS_ERROR_OPERATION_FAILED;
        }
    }
    if (!send_packet(st, ctx_sp, pts, pkt_flags, packet)) {
        std::lock_guard<std::mutex> lk(st->mu);
        ctx_sp->pending.erase(pts);
        auto oit = std::find(ctx_sp->pending_order.begin(),
                             ctx_sp->pending_order.end(), pts);
        if (oit != ctx_sp->pending_order.end()) {
            ctx_sp->pending_order.erase(oit);
        }
        auto sit = st->surfaces.find(target);
        if (sit != st->surfaces.end() &&
            sit->second.generation == target_gen) {
            sit->second.waiting = false;
            sit->second.error = true;
        }
        st->cv.notify_all();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    {
        std::lock_guard<std::mutex> lk(st->mu);
        ++ctx_sp->last_submit_seq;
        st->cv.notify_all();
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaSyncSurface(VADriverContextP ctx, VASurfaceID render_target) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    return sync_surface_impl(st, render_target, kSyncTimeoutMs);
}

VAStatus vtable_vaSyncSurface2(VADriverContextP ctx, VASurfaceID surface,
                               uint64_t timeout_ns) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    int timeout_ms = 0;
    if (timeout_ns > 0) {
        const uint64_t ms = (timeout_ns + 999999ull) / 1000000ull;
        timeout_ms = static_cast<int>(std::min<uint64_t>(ms, 60000ull));
    }
    return sync_surface_impl(st, surface, timeout_ms);
}

VAStatus vtable_vaQuerySurfaceStatus(VADriverContextP ctx,
                                     VASurfaceID render_target,
                                     VASurfaceStatus* status) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (status == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->surfaces.find(render_target);
    if (it == st->surfaces.end()) {
        return VA_STATUS_ERROR_INVALID_SURFACE;
    }
    const Surface& s = it->second;
    if (s.has_frame) {
        *status = VASurfaceReady;
    } else if (s.waiting) {
        *status = VASurfaceRendering;
    } else {
        *status = VASurfaceReady;
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaQuerySurfaceError(VADriverContextP ctx,
                                    VASurfaceID render_target,
                                    VAStatus error_status, void** error_info) {
    (void)ctx;
    (void)render_target;
    (void)error_status;
    (void)error_info;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaPutSurface(VADriverContextP ctx, VASurfaceID surface,
                             void* draw, short srcx, short srcy,
                             unsigned short srcw, unsigned short srch,
                             short destx, short desty,
                             unsigned short destw, unsigned short desth,
                             VARectangle* cliprects,
                             unsigned int number_cliprects,
                             unsigned int flags) {
    (void)ctx;
    (void)surface;
    (void)draw;
    (void)srcx;
    (void)srcy;
    (void)srcw;
    (void)srch;
    (void)destx;
    (void)desty;
    (void)destw;
    (void)desth;
    (void)cliprects;
    (void)number_cliprects;
    (void)flags;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

void fill_nv12_format(VAImageFormat* fmt) {
    std::memset(fmt, 0, sizeof(*fmt));
    fmt->fourcc = VA_FOURCC_NV12;
    fmt->byte_order = VA_LSB_FIRST;
    fmt->bits_per_pixel = 12;
}

void fill_p010_format(VAImageFormat* fmt) {
    std::memset(fmt, 0, sizeof(*fmt));
    fmt->fourcc = VA_FOURCC_P010;
    fmt->byte_order = VA_LSB_FIRST;
    fmt->bits_per_pixel = 24;
}

// Create a writable derived image backed by the surface's persistent
// NV12/P010 CPU/GPU-shared buffer.  Used by encode input surfaces (uploaded
// through vaDeriveImage + vaMapBuffer instead of vaPutImage).
VAStatus derive_fresh_surface_image_locked(DriverState* st, Surface& s,
                                           VAImage* image) {
    if (!ensure_persistent_surface(s)) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    if (s.persistent_fd < 0 || s.persistent_size == 0) {
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const uint32_t fw = s.width;
    const uint32_t fh = s.height;
    if (fw == 0 || fh == 0 || fw > 65535 || fh > 65535) {
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const bool surf_p010 = s.is_p010;
    const uint32_t stride = s.persistent_stride;
    const uint32_t slice_h = s.persistent_slice_h;
    const uint64_t y_bytes = static_cast<uint64_t>(stride) * slice_h;
    const uint32_t uv_off = static_cast<uint32_t>(
        std::min<uint64_t>(y_bytes, 0xffffffffull));
    const uint64_t size = s.persistent_size;
    if (size == 0 || size > 0xffffffffull) {
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const int dup_fd = fcntl(s.persistent_fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    Buffer b;
    b.type = VAImageBufferType;
    b.elem_size = static_cast<unsigned int>(size);
    b.num_elements = 1;
    b.derived_image = true;
    b.writable = true;
    b.image_fd = dup_fd;
    b.image_size = size;
    const uint32_t buf_id = alloc_id_locked(st);
    b.id = buf_id;
    st->buffers[buf_id] = std::move(b);

    Image img;
    img.id = alloc_id_locked(st);
    img.buffer_id = buf_id;
    img.derived = true;
    img.fourcc = surf_p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
    img.width = fw;
    img.height = fh;
    img.num_planes = 2;
    img.pitches[0] = stride;
    img.pitches[1] = stride;
    img.offsets[0] = 0;
    img.offsets[1] = uv_off;
    img.data_size = static_cast<uint32_t>(size);
    const uint32_t image_id = img.id;
    st->images[image_id] = img;

    std::memset(image, 0, sizeof(*image));
    image->image_id = image_id;
    if (surf_p010) {
        fill_p010_format(&image->format);
    } else {
        fill_nv12_format(&image->format);
    }
    image->buf = buf_id;
    image->width = static_cast<uint16_t>(fw);
    image->height = static_cast<uint16_t>(fh);
    image->data_size = static_cast<uint32_t>(size);
    image->num_planes = 2;
    image->pitches[0] = stride;
    image->pitches[1] = stride;
    image->offsets[0] = 0;
    image->offsets[1] = uv_off;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaQueryImageFormats(VADriverContextP ctx,
                                    VAImageFormat* format_list,
                                    int* num_formats) {
    if (get_state(ctx) == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (num_formats == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    const bool want_p010 = p010_enabled();
    if (format_list != nullptr) {
        fill_nv12_format(&format_list[0]);
        if (want_p010) {
            fill_p010_format(&format_list[1]);
        }
    }
    *num_formats = want_p010 ? 2 : 1;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaCreateImage(VADriverContextP ctx, VAImageFormat* format,
                              int width, int height, VAImage* image) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (format == nullptr || image == nullptr || width <= 0 || height <= 0 ||
        width > static_cast<int>(kMaxPictureDim) ||
        height > static_cast<int>(kMaxPictureDim) ||
        width > 65535 || height > 65535) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    const bool img_p010 = (format->fourcc == VA_FOURCC_P010) && p010_enabled();
    if (format->fourcc != VA_FOURCC_NV12 && !img_p010) {
        return VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
    }
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const uint32_t stride = align_up_u32(w * (img_p010 ? 2u : 1u), 16u);
    const uint64_t y_size = static_cast<uint64_t>(stride) * h;
    const uint64_t uv_size =
        static_cast<uint64_t>(stride) * ((h + 1u) / 2u);
    const uint64_t data_size64 = y_size + uv_size;
    if (data_size64 > 0xffffffffull || data_size64 > kMaxBufferBytes) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    const uint32_t data_size = static_cast<uint32_t>(data_size64);

    std::lock_guard<std::mutex> lk(st->mu);
    Buffer b;
    b.type = VAImageBufferType;
    b.elem_size = data_size;
    b.num_elements = 1;
    try {
        b.data.assign(data_size, 0);
    } catch (...) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    const uint32_t buf_id = alloc_id_locked(st);
    b.id = buf_id;
    st->buffers[buf_id] = std::move(b);

    Image img;
    img.id = alloc_id_locked(st);
    img.buffer_id = buf_id;
    img.derived = false;
    img.fourcc = img_p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
    img.width = w;
    img.height = h;
    img.num_planes = 2;
    img.pitches[0] = stride;
    img.pitches[1] = stride;
    img.offsets[0] = 0;
    img.offsets[1] = static_cast<uint32_t>(y_size);
    img.data_size = data_size;
    const uint32_t image_id = img.id;
    st->images[image_id] = img;

    std::memset(image, 0, sizeof(*image));
    image->image_id = image_id;
    if (img_p010) {
        fill_p010_format(&image->format);
    } else {
        fill_nv12_format(&image->format);
    }
    image->buf = buf_id;
    image->width = static_cast<uint16_t>(w);
    image->height = static_cast<uint16_t>(h);
    image->data_size = data_size;
    image->num_planes = 2;
    image->pitches[0] = stride;
    image->pitches[1] = stride;
    image->offsets[0] = 0;
    image->offsets[1] = static_cast<uint32_t>(y_size);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaDeriveImage(VADriverContextP ctx, VASurfaceID surface,
                              VAImage* image) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (image == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    std::unique_lock<std::mutex> lk(st->mu, std::defer_lock);
    {
        lk.lock();
        auto sit = st->surfaces.find(surface);
        if (sit == st->surfaces.end()) {
            return VA_STATUS_ERROR_INVALID_SURFACE;
        }
        Surface& s = sit->second;
        if (!s.has_frame && !s.waiting) {
            if (vaapi_trace_enabled()) {
                std::fprintf(stderr,
                             "[u2604_vaapi] vaDeriveImage fresh surface=%u "
                             "%ux%u writable\n",
                             static_cast<unsigned>(surface), s.width,
                             s.height);
            }
            const VAStatus r = derive_fresh_surface_image_locked(st, s, image);
            lk.unlock();
            return r;
        }
        lk.unlock();
    }
    Surface* sp = nullptr;
    const VAStatus wr = lock_surface_ready(st, surface, kSyncTimeoutMs, lk, &sp);
    if (wr != VA_STATUS_SUCCESS) {
        return wr;
    }
    Surface& s = *sp;
    const int src_fd = s.persistent_fd >= 0
                           ? s.persistent_fd
                           : (s.dmabuf_fd >= 0
                                  ? s.dmabuf_fd
                                  : (s.pinned_fd >= 0 ? s.pinned_fd : s.local_fd));
    if (src_fd < 0) {
        lk.unlock();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    uint32_t fw = s.frame_width != 0 ? s.frame_width : s.width;
    uint32_t fh = s.frame_height != 0 ? s.frame_height : s.height;
    if (fw == 0 || fh == 0 || fw > 65535 || fh > 65535) {
        lk.unlock();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const bool surf_p010 = s.is_p010;
    uint32_t stride = s.stride != 0 ? s.stride : (fw * (surf_p010 ? 2u : 1u));
    uint32_t slice_h = s.slice_height != 0 ? s.slice_height : fh;
    const uint32_t y_off = s.y_offset;
    uint32_t uv_off = s.uv_offset;
    if (uv_off == 0) {
        uv_off = static_cast<uint32_t>(
            std::min<uint64_t>(static_cast<uint64_t>(stride) * slice_h,
                               0xffffffffull));
    }
    uint64_t size = s.dmabuf_size;
    if (size == 0) {
        const uint64_t y_bytes = static_cast<uint64_t>(stride) * slice_h;
        size = static_cast<uint64_t>(uv_off) + y_bytes;
    }
    if (size == 0 || size > 0xffffffffull) {
        lk.unlock();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const int dup_fd = fcntl(src_fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        lk.unlock();
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }

    Buffer b;
    b.type = VAImageBufferType;
    b.elem_size = static_cast<unsigned int>(size);
    b.num_elements = 1;
    b.derived_image = true;
    b.image_fd = dup_fd;
    b.image_size = size;
    const uint32_t buf_id = alloc_id_locked(st);
    b.id = buf_id;
    st->buffers[buf_id] = std::move(b);

    Image img;
    img.id = alloc_id_locked(st);
    img.buffer_id = buf_id;
    img.derived = true;
    img.fourcc = surf_p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
    img.width = fw;
    img.height = fh;
    img.num_planes = 2;
    img.pitches[0] = stride;
    img.pitches[1] = stride;
    img.offsets[0] = y_off;
    img.offsets[1] = uv_off;
    img.data_size = static_cast<uint32_t>(size);
    const uint32_t image_id = img.id;
    st->images[image_id] = img;

    std::memset(image, 0, sizeof(*image));
    image->image_id = image_id;
    if (surf_p010) {
        fill_p010_format(&image->format);
    } else {
        fill_nv12_format(&image->format);
    }
    image->buf = buf_id;
    image->width = static_cast<uint16_t>(fw);
    image->height = static_cast<uint16_t>(fh);
    image->data_size = static_cast<uint32_t>(size);
    image->num_planes = 2;
    image->pitches[0] = stride;
    image->pitches[1] = stride;
    image->offsets[0] = y_off;
    image->offsets[1] = uv_off;
    lk.unlock();
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaDestroyImage(VADriverContextP ctx, VAImageID image_id) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto it = st->images.find(image_id);
    if (it == st->images.end()) {
        return VA_STATUS_ERROR_INVALID_IMAGE;
    }
    destroy_buffer_locked(st, it->second.buffer_id);
    st->images.erase(it);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaSetImagePalette(VADriverContextP ctx, VAImageID image,
                                  unsigned char* palette) {
    (void)palette;
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    if (st->images.find(image) == st->images.end()) {
        return VA_STATUS_ERROR_INVALID_IMAGE;
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaGetImage(VADriverContextP ctx, VASurfaceID surface, int x,
                           int y, unsigned int width, unsigned int height,
                           VAImageID image) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    std::unique_lock<std::mutex> lk(st->mu, std::defer_lock);
    Surface* sp = nullptr;
    const VAStatus wr = lock_surface_ready(st, surface, kSyncTimeoutMs, lk, &sp);
    if (wr != VA_STATUS_SUCCESS) {
        return wr;
    }
    Surface& s = *sp;
    auto iit = st->images.find(image);
    if (iit == st->images.end()) {
        lk.unlock();
        return VA_STATUS_ERROR_INVALID_IMAGE;
    }
    const Image img = iit->second;
    if (img.derived) {
        lk.unlock();
        return VA_STATUS_ERROR_SURFACE_BUSY;
    }
    auto bit = st->buffers.find(img.buffer_id);
    if (bit == st->buffers.end() || bit->second.derived_image ||
        bit->second.data.empty()) {
        lk.unlock();
        return VA_STATUS_ERROR_INVALID_IMAGE;
    }
    const bool surf_p010 = s.is_p010;
    const bool img_p010 = (img.fourcc == VA_FOURCC_P010);
    if (img_p010 != surf_p010) {
        lk.unlock();
        return VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
    }
    const int src_fd = s.persistent_fd >= 0
                           ? s.persistent_fd
                           : (s.dmabuf_fd >= 0
                                  ? s.dmabuf_fd
                                  : (s.pinned_fd >= 0 ? s.pinned_fd : s.local_fd));
    if (src_fd < 0) {
        lk.unlock();
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const int dup_fd = fcntl(src_fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        lk.unlock();
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    const uint32_t bpp = surf_p010 ? 2u : 1u;
    const uint32_t src_w = s.frame_width != 0 ? s.frame_width : s.width;
    const uint32_t src_h = s.frame_height != 0 ? s.frame_height : s.height;
    const uint32_t src_stride = s.stride != 0 ? s.stride : (src_w * bpp);
    const uint32_t src_slice_h = s.slice_height != 0 ? s.slice_height : src_h;
    const uint32_t src_y_off = s.y_offset;
    uint32_t src_uv_off = s.uv_offset;
    if (src_uv_off == 0) {
        src_uv_off = static_cast<uint32_t>(
            static_cast<uint64_t>(src_stride) * src_slice_h);
    }
    const uint64_t src_size = s.dmabuf_size;
    uint8_t* dst_ptr = bit->second.data.data();
    const size_t dst_size = bit->second.data.size();
    const uint32_t dst_w = img.width;
    const uint32_t dst_h = img.height;
    const uint32_t dst_stride0 = img.pitches[0];
    const uint32_t dst_stride1 = img.pitches[1];
    const uint32_t dst_off0 = img.offsets[0];
    const uint32_t dst_off1 = img.offsets[1];
    lk.unlock();

    uint32_t copy_w = width;
    uint32_t copy_h = height;
    if (copy_w == 0) {
        copy_w = src_w;
    }
    if (copy_h == 0) {
        copy_h = src_h;
    }
    const uint32_t ux = static_cast<uint32_t>(x);
    const uint32_t uy = static_cast<uint32_t>(y);
    if (ux >= src_w || uy >= src_h) {
        close(dup_fd);
        return VA_STATUS_SUCCESS;
    }
    copy_w = std::min<uint32_t>(copy_w, src_w - ux);
    copy_w = std::min<uint32_t>(copy_w, dst_w);
    copy_h = std::min<uint32_t>(copy_h, src_h - uy);
    copy_h = std::min<uint32_t>(copy_h, dst_h);
    if (copy_w == 0 || copy_h == 0) {
        close(dup_fd);
        return VA_STATUS_SUCCESS;
    }

    (void)dma_buf_sync(dup_fd, kDmaBufSyncStart | kDmaBufSyncRead);
    void* src_map = mmap(nullptr, static_cast<size_t>(src_size), PROT_READ,
                         MAP_SHARED, dup_fd, 0);
    if (src_map == MAP_FAILED) {
        (void)dma_buf_sync(dup_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
        close(dup_fd);
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const uint8_t* src = static_cast<const uint8_t*>(src_map);

    const uint32_t ux_b = ux * bpp;
    const uint32_t copy_w_b = copy_w * bpp;
    // Luma plane.
    for (uint32_t row = 0; row < copy_h; ++row) {
        const uint64_t src_row = static_cast<uint64_t>(uy) + row;
        if (src_row >= src_slice_h) {
            break;
        }
        const uint64_t src_off =
            static_cast<uint64_t>(src_y_off) + src_row * src_stride + ux_b;
        const uint64_t dst_off =
            static_cast<uint64_t>(dst_off0) + static_cast<uint64_t>(row) * dst_stride0;
        if (src_off + copy_w_b > src_size || dst_off + copy_w_b > dst_size) {
            continue;
        }
        std::memcpy(dst_ptr + dst_off, src + src_off, copy_w_b);
    }

    // Chroma plane (NV12/P010 interleaved U/V: 2*bpp bytes per 2 luma pixels).
    const uint32_t c_x = ux / 2u;
    const uint32_t c_y = uy / 2u;
    const uint32_t c_w = (copy_w + 1u) / 2u;
    const uint32_t c_h = (copy_h + 1u) / 2u;
    const uint32_t c_row_bytes = std::min<uint32_t>(c_w * 2u * bpp, src_stride);
    for (uint32_t row = 0; row < c_h; ++row) {
        const uint64_t src_row = static_cast<uint64_t>(c_y) + row;
        const uint64_t src_off = static_cast<uint64_t>(src_uv_off) +
                                 src_row * src_stride +
                                 static_cast<uint64_t>(c_x) * 2u * bpp;
        const uint64_t dst_off =
            static_cast<uint64_t>(dst_off1) + static_cast<uint64_t>(row) * dst_stride1;
        if (src_off + c_row_bytes > src_size ||
            dst_off + c_row_bytes > dst_size) {
            continue;
        }
        std::memcpy(dst_ptr + dst_off, src + src_off, c_row_bytes);
    }

    munmap(src_map, static_cast<size_t>(src_size));
    (void)dma_buf_sync(dup_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
    close(dup_fd);
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaPutImage(VADriverContextP ctx, VASurfaceID surface,
                           VAImageID image, int src_x, int src_y,
                           unsigned int src_width, unsigned int src_height,
                           int dest_x, int dest_y, unsigned int dest_width,
                           unsigned int dest_height) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (src_x < 0) {
        src_x = 0;
    }
    if (src_y < 0) {
        src_y = 0;
    }
    if (dest_x < 0) {
        dest_x = 0;
    }
    if (dest_y < 0) {
        dest_y = 0;
    }
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaPutImage surface=%u image=%u "
                     "src=%ux%u@%d,%d dst=%ux%u@%d,%d\n",
                     static_cast<unsigned>(surface),
                     static_cast<unsigned>(image), src_width, src_height,
                     src_x, src_y, dest_width, dest_height, dest_x, dest_y);
    }
    std::lock_guard<std::mutex> lk(st->mu);
    auto sit = st->surfaces.find(surface);
    if (sit == st->surfaces.end()) {
        return VA_STATUS_ERROR_INVALID_SURFACE;
    }
    Surface& s = sit->second;
    if (s.waiting) {
        return VA_STATUS_ERROR_SURFACE_BUSY;
    }
    auto iit = st->images.find(image);
    if (iit == st->images.end()) {
        return VA_STATUS_ERROR_INVALID_IMAGE;
    }
    const Image img = iit->second;
    auto bit = st->buffers.find(img.buffer_id);
    if (bit == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_IMAGE;
    }
    Buffer& sbuf = bit->second;
    const bool img_p010 = (img.fourcc == VA_FOURCC_P010);
    if (img_p010 != s.is_p010) {
        return VA_STATUS_ERROR_INVALID_IMAGE_FORMAT;
    }
    if (!ensure_persistent_surface(s)) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    uint8_t* dst = static_cast<uint8_t*>(s.persistent_map);
    if (dst == nullptr || s.persistent_size == 0) {
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }

    const uint8_t* src = nullptr;
    size_t src_size = 0;
    int tmp_fd = -1;
    void* tmp_map = MAP_FAILED;
    if (sbuf.derived_image) {
        if (sbuf.image_fd < 0 || sbuf.image_size == 0) {
            return VA_STATUS_ERROR_INVALID_IMAGE;
        }
        tmp_fd = fcntl(sbuf.image_fd, F_DUPFD_CLOEXEC, 0);
        if (tmp_fd < 0) {
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
        }
        (void)dma_buf_sync(tmp_fd, kDmaBufSyncStart | kDmaBufSyncRead);
        tmp_map = mmap(nullptr, static_cast<size_t>(sbuf.image_size), PROT_READ,
                       MAP_SHARED, tmp_fd, 0);
        if (tmp_map == MAP_FAILED) {
            (void)dma_buf_sync(tmp_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
            close(tmp_fd);
            return VA_STATUS_ERROR_OPERATION_FAILED;
        }
        src = static_cast<const uint8_t*>(tmp_map);
        src_size = static_cast<size_t>(sbuf.image_size);
    } else {
        if (sbuf.data.empty()) {
            return VA_STATUS_ERROR_INVALID_IMAGE;
        }
        src = sbuf.data.data();
        src_size = sbuf.data.size();
    }
    auto cleanup_src = [&]() {
        if (tmp_map != MAP_FAILED && tmp_map != nullptr) {
            munmap(tmp_map, static_cast<size_t>(sbuf.image_size));
        }
        if (tmp_fd >= 0) {
            (void)dma_buf_sync(tmp_fd, kDmaBufSyncEnd | kDmaBufSyncRead);
            close(tmp_fd);
        }
    };

    const uint32_t bpp = s.is_p010 ? 2u : 1u;
    const uint32_t src_w = img.width;
    const uint32_t src_h = img.height;
    const uint32_t sx = static_cast<uint32_t>(src_x);
    const uint32_t sy = static_cast<uint32_t>(src_y);
    const uint32_t dx = static_cast<uint32_t>(dest_x);
    const uint32_t dy = static_cast<uint32_t>(dest_y);
    if (src_width == 0) {
        src_width = src_w;
    }
    if (src_height == 0) {
        src_height = src_h;
    }
    if (dest_width == 0) {
        dest_width = src_width;
    }
    if (dest_height == 0) {
        dest_height = src_height;
    }
    if (sx >= src_w || sy >= src_h || dx >= s.width || dy >= s.height) {
        cleanup_src();
        return VA_STATUS_SUCCESS;
    }
    const uint32_t sw = std::min<uint32_t>(src_width, src_w - sx);
    const uint32_t sh = std::min<uint32_t>(src_height, src_h - sy);
    const uint32_t dw = std::min<uint32_t>(dest_width, s.width - dx);
    const uint32_t dh = std::min<uint32_t>(dest_height, s.height - dy);
    if (sw == 0 || sh == 0 || dw == 0 || dh == 0) {
        cleanup_src();
        return VA_STATUS_SUCCESS;
    }
    const uint32_t src_stride = img.pitches[0];
    const uint32_t src_stride1 = img.pitches[1];
    const uint32_t src_off0 = img.offsets[0];
    const uint32_t src_off1 = img.offsets[1];
    const uint32_t dst_stride = s.persistent_stride;
    const uint32_t dst_slice_h = s.persistent_slice_h;
    const uint64_t dst_uv_off =
        static_cast<uint64_t>(dst_stride) * dst_slice_h;
    if (s.persistent_fd >= 0) {
        (void)dma_buf_sync(s.persistent_fd,
                           kDmaBufSyncStart | kDmaBufSyncWrite);
    }
    bool ok = true;
    if (sw == dw && sh == dh) {
        const uint32_t row_bytes = sw * bpp;
        for (uint32_t row = 0; row < sh && ok; ++row) {
            const uint64_t so = static_cast<uint64_t>(src_off0) +
                                static_cast<uint64_t>(sy + row) * src_stride +
                                static_cast<uint64_t>(sx) * bpp;
            const uint64_t doff =
                static_cast<uint64_t>(dy + row) * dst_stride +
                static_cast<uint64_t>(dx) * bpp;
            if (so + row_bytes > src_size ||
                doff + row_bytes > s.persistent_size) {
                ok = false;
                break;
            }
            nv12_copy_bytes(dst + doff, src + so, row_bytes);
        }
        if (ok) {
            const uint32_t csx = sx / 2u;
            const uint32_t csy = sy / 2u;
            const uint32_t cdx = dx / 2u;
            const uint32_t cdy = dy / 2u;
            const uint32_t cw = (dw + 1u) / 2u;
            const uint32_t ch = (dh + 1u) / 2u;
            const uint32_t uv_row_bytes = cw * 2u * bpp;
            for (uint32_t row = 0; row < ch && ok; ++row) {
                const uint64_t so = static_cast<uint64_t>(src_off1) +
                                    static_cast<uint64_t>(csy + row) *
                                        src_stride1 +
                                    static_cast<uint64_t>(csx) * 2u * bpp;
                const uint64_t doff =
                    dst_uv_off +
                    static_cast<uint64_t>(cdy + row) * dst_stride +
                    static_cast<uint64_t>(cdx) * 2u * bpp;
                if (so + uv_row_bytes > src_size ||
                    doff + uv_row_bytes > s.persistent_size) {
                    ok = false;
                    break;
                }
                nv12_copy_bytes(dst + doff, src + so, uv_row_bytes);
            }
        }
    } else {
        // Nearest-neighbour scaling fallback (clients normally use 1:1).
        for (uint32_t row = 0; row < dh && ok; ++row) {
            const uint32_t sr = std::min<uint32_t>(
                sy + static_cast<uint32_t>(
                         (static_cast<uint64_t>(row) * sh) / dh),
                src_h - 1u);
            for (uint32_t col = 0; col < dw; ++col) {
                const uint32_t sc = std::min<uint32_t>(
                    sx + static_cast<uint32_t>(
                             (static_cast<uint64_t>(col) * sw) / dw),
                    src_w - 1u);
                const uint64_t so = static_cast<uint64_t>(src_off0) +
                                    static_cast<uint64_t>(sr) * src_stride +
                                    static_cast<uint64_t>(sc) * bpp;
                const uint64_t doff =
                    static_cast<uint64_t>(dy + row) * dst_stride +
                    static_cast<uint64_t>(dx + col) * bpp;
                if (so + bpp > src_size ||
                    doff + bpp > s.persistent_size) {
                    ok = false;
                    break;
                }
                std::memcpy(dst + doff, src + so, bpp);
            }
        }
        const uint32_t c_dw = (dw + 1u) / 2u;
        const uint32_t c_dh = (dh + 1u) / 2u;
        const uint32_t src_cw = (sw + 1u) / 2u;
        const uint32_t src_ch = (sh + 1u) / 2u;
        for (uint32_t row = 0; row < c_dh && ok; ++row) {
            const uint32_t sr =
                (sy / 2u) + std::min<uint32_t>(
                                static_cast<uint32_t>(
                                    (static_cast<uint64_t>(row) * src_ch) /
                                    std::max<uint32_t>(c_dh, 1u)),
                                std::max<uint32_t>(src_ch, 1u) - 1u);
            for (uint32_t col = 0; col < c_dw; ++col) {
                const uint32_t sc =
                    (sx / 2u) + std::min<uint32_t>(
                                    static_cast<uint32_t>(
                                        (static_cast<uint64_t>(col) * src_cw) /
                                        std::max<uint32_t>(c_dw, 1u)),
                                    std::max<uint32_t>(src_cw, 1u) - 1u);
                const uint64_t so = static_cast<uint64_t>(src_off1) +
                                    static_cast<uint64_t>(sr) * src_stride1 +
                                    static_cast<uint64_t>(sc) * 2u * bpp;
                const uint64_t doff =
                    dst_uv_off +
                    static_cast<uint64_t>((dy / 2u) + row) * dst_stride +
                    static_cast<uint64_t>((dx / 2u) + col) * 2u * bpp;
                if (so + 2u * bpp > src_size ||
                    doff + 2u * bpp > s.persistent_size) {
                    ok = false;
                    break;
                }
                std::memcpy(dst + doff, src + so, 2u * bpp);
            }
        }
    }
    if (s.persistent_fd >= 0) {
        (void)dma_buf_sync(s.persistent_fd,
                           kDmaBufSyncEnd | kDmaBufSyncWrite);
    }
    cleanup_src();
    return ok ? VA_STATUS_SUCCESS : VA_STATUS_ERROR_OPERATION_FAILED;
}

VAStatus fill_export_descriptor(Surface& s, bool use_separate,
                                VADRMPRIMESurfaceDescriptor* desc) {
    const bool persistent = s.persistent_fd >= 0;
    int src_fd = -1;
    uint32_t fw = 0;
    uint32_t fh = 0;
    uint32_t stride = 0;
    uint32_t slice_h = 0;
    uint32_t y_off = 0;
    uint32_t uv_off = 0;
    uint64_t size = 0;
    const bool surf_p010 = s.is_p010;
    if (persistent) {
        src_fd = s.persistent_fd;
        fw = s.width != 0 ? s.width : s.frame_width;
        fh = s.height != 0 ? s.height : s.frame_height;
        stride = s.persistent_stride;
        slice_h = s.persistent_slice_h;
        y_off = 0;
        const uint64_t y_bytes =
            static_cast<uint64_t>(stride) * slice_h;
        uv_off = static_cast<uint32_t>(
            std::min<uint64_t>(y_bytes, 0xffffffffull));
        size = s.persistent_size;
    } else {
        src_fd = s.dmabuf_fd >= 0
                     ? s.dmabuf_fd
                     : (s.pinned_fd >= 0 ? s.pinned_fd : s.local_fd);
        fw = s.width != 0 ? s.width : s.frame_width;
        fh = s.height != 0 ? s.height : s.frame_height;
        stride = s.stride != 0
                     ? s.stride
                     : ((s.frame_width != 0 ? s.frame_width : fw) *
                        (surf_p010 ? 2u : 1u));
        slice_h = s.slice_height != 0
                      ? s.slice_height
                      : (s.frame_height != 0 ? s.frame_height : fh);
        y_off = s.y_offset;
        uv_off = s.uv_offset;
        if (uv_off == 0) {
            uv_off = static_cast<uint32_t>(
                static_cast<uint64_t>(stride) * slice_h);
        }
        size = s.dmabuf_size;
        if (size == 0) {
            size = static_cast<uint64_t>(uv_off) +
                   static_cast<uint64_t>(stride) * ((slice_h + 1u) / 2u);
        }
    }
    if (src_fd < 0) {
        return VA_STATUS_ERROR_INVALID_SURFACE;
    }
    if (size == 0 || size > 0xffffffffull) {
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    const int dup_fd = fcntl(src_fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }

    VADRMPRIMESurfaceDescriptor d;
    std::memset(&d, 0, sizeof(d));
    d.fourcc = surf_p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
    d.width = fw;
    d.height = fh;
    d.num_objects = 1;
    d.objects[0].fd = dup_fd;
    d.objects[0].size = static_cast<uint32_t>(size);
    d.objects[0].drm_format_modifier = DRM_FORMAT_MOD_LINEAR;
    if (use_separate) {
        d.num_layers = 2;
        d.layers[0].drm_format = surf_p010 ? DRM_FORMAT_R16 : DRM_FORMAT_R8;
        d.layers[0].num_planes = 1;
        d.layers[0].object_index[0] = 0;
        d.layers[0].offset[0] = y_off;
        d.layers[0].pitch[0] = stride;

        d.layers[1].drm_format =
            surf_p010 ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88;
        d.layers[1].num_planes = 1;
        d.layers[1].object_index[0] = 0;
        d.layers[1].offset[0] = uv_off;
        d.layers[1].pitch[0] = stride;
    } else {
        d.num_layers = 1;
        d.layers[0].drm_format = surf_p010 ? DRM_FORMAT_P010 : DRM_FORMAT_NV12;
        d.layers[0].num_planes = 2;
        d.layers[0].object_index[0] = 0;
        d.layers[0].object_index[1] = 0;
        d.layers[0].offset[0] = y_off;
        d.layers[0].offset[1] = uv_off;
        d.layers[0].pitch[0] = stride;
        d.layers[0].pitch[1] = stride;
    }
    s.exported = true;
    std::memcpy(desc, &d, sizeof(d));
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaExportSurfaceHandle(VADriverContextP ctx,
                                      VASurfaceID surface_id,
                                      uint32_t mem_type, uint32_t flags,
                                      void* descriptor) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaExportSurfaceHandle surf=%u mem=0x%x flags=0x%x\n",
                     static_cast<unsigned>(surface_id), mem_type, flags);
    }
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (descriptor == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    if (mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2) {
        return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
    }
    const bool separate = (flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) != 0;
    const bool composed = (flags & VA_EXPORT_SURFACE_COMPOSED_LAYERS) != 0;
    if (separate && composed) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    const bool use_separate = separate || !composed;

    std::unique_lock<std::mutex> lk(st->mu);
    auto it = st->surfaces.find(surface_id);
    if (it == st->surfaces.end()) {
        return VA_STATUS_ERROR_INVALID_SURFACE;
    }
    Surface& s0 = it->second;
    // Chromium VaapiVideoDecoder exports DRM_PRIME_2 surfaces before
    // vaBeginPicture(): materialize a persistent NV12 buffer and keep the
    // exported fd stable across decode frames.
    if (!s0.has_frame && !s0.waiting && s0.persistent_fd < 0) {
        if (!ensure_persistent_surface(s0)) {
            lk.unlock();
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
        }
    }
    if (!s0.has_frame && s0.waiting) {
        lk.unlock();
        Surface* sp = nullptr;
        const VAStatus wr =
            lock_surface_ready(st, surface_id, kSyncTimeoutMs, lk, &sp);
        if (wr != VA_STATUS_SUCCESS) {
            return wr;
        }
        const VAStatus ers = fill_export_descriptor(*sp, use_separate,
                                                    static_cast<VADRMPRIMESurfaceDescriptor*>(descriptor));
        lk.unlock();
        return ers;
    }
    const VAStatus ers =
        fill_export_descriptor(s0, use_separate,
                               static_cast<VADRMPRIMESurfaceDescriptor*>(descriptor));
    lk.unlock();
    return ers;
}

VAStatus vtable_vaQuerySurfaceAttributes(VADriverContextP ctx,
                                         VAConfigID config,
                                         VASurfaceAttrib* attrib_list,
                                         unsigned int* num_attribs) {
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaQuerySurfaceAttributes cfg=%u list=%p\n",
                     static_cast<unsigned>(config),
                     static_cast<const void*>(attrib_list));
    }
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (num_attribs == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    bool cfg_p010 = false;
    bool cfg_encode = false;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        auto cit = st->configs.find(config);
        if (cit == st->configs.end()) {
            return VA_STATUS_ERROR_INVALID_CONFIG;
        }
        cfg_p010 = (cit->second.profile == VAProfileHEVCMain10) &&
                   p010_enabled();
        cfg_encode = (cit->second.entrypoint == VAEntrypointEncSlice);
    }
    const uint32_t max_dim = cfg_encode ? kMaxEncodeDim : kMaxPictureDim;
    VASurfaceAttrib attrs[6];
    std::memset(attrs, 0, sizeof(attrs));
    attrs[0].type = VASurfaceAttribPixelFormat;
    attrs[0].flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE;
    attrs[0].value.type = VAGenericValueTypeInteger;
    attrs[0].value.value.i = static_cast<int32_t>(
        cfg_p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12);

    attrs[1].type = VASurfaceAttribMinWidth;
    attrs[1].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attrs[1].value.type = VAGenericValueTypeInteger;
    attrs[1].value.value.i = 1;

    attrs[2].type = VASurfaceAttribMaxWidth;
    attrs[2].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attrs[2].value.type = VAGenericValueTypeInteger;
    attrs[2].value.value.i = static_cast<int32_t>(max_dim);

    attrs[3].type = VASurfaceAttribMinHeight;
    attrs[3].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attrs[3].value.type = VAGenericValueTypeInteger;
    attrs[3].value.value.i = 1;

    attrs[4].type = VASurfaceAttribMaxHeight;
    attrs[4].flags = VA_SURFACE_ATTRIB_GETTABLE;
    attrs[4].value.type = VAGenericValueTypeInteger;
    attrs[4].value.value.i = static_cast<int32_t>(max_dim);

    attrs[5].type = VASurfaceAttribMemoryType;
    attrs[5].flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE;
    attrs[5].value.type = VAGenericValueTypeInteger;
    attrs[5].value.value.i =
        VA_SURFACE_ATTRIB_MEM_TYPE_VA | VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;

    const unsigned int count = static_cast<unsigned int>(sizeof(attrs) / sizeof(attrs[0]));
    if (attrib_list == nullptr) {
        *num_attribs = count;
        return VA_STATUS_SUCCESS;
    }
    if (*num_attribs < count) {
        *num_attribs = count;
        return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
    }
    for (unsigned int i = 0; i < count; ++i) {
        attrib_list[i] = attrs[i];
    }
    *num_attribs = count;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaGetSurfaceAttributes(VADriverContextP ctx, VAConfigID config,
                                       VASurfaceAttrib* attrib_list,
                                       unsigned int num_attribs) {
    (void)ctx;
    (void)config;
    (void)attrib_list;
    (void)num_attribs;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaQuerySubpictureFormats(VADriverContextP ctx,
                                         VAImageFormat* format_list,
                                         unsigned int* flags,
                                         unsigned int* num_formats) {
    (void)ctx;
    (void)format_list;
    (void)flags;
    if (num_formats == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    *num_formats = 0;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaCreateSubpicture(VADriverContextP ctx, VAImageID image,
                                   VASubpictureID* subpicture) {
    (void)ctx;
    (void)image;
    (void)subpicture;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaDestroySubpicture(VADriverContextP ctx,
                                    VASubpictureID subpicture) {
    (void)ctx;
    (void)subpicture;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaSetSubpictureImage(VADriverContextP ctx,
                                     VASubpictureID subpicture,
                                     VAImageID image) {
    (void)ctx;
    (void)subpicture;
    (void)image;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaSetSubpictureChromakey(VADriverContextP ctx,
                                         VASubpictureID subpicture,
                                         unsigned int chromakey_min,
                                         unsigned int chromakey_max,
                                         unsigned int chromakey_mask) {
    (void)ctx;
    (void)subpicture;
    (void)chromakey_min;
    (void)chromakey_max;
    (void)chromakey_mask;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaSetSubpictureGlobalAlpha(VADriverContextP ctx,
                                           VASubpictureID subpicture,
                                           float global_alpha) {
    (void)ctx;
    (void)subpicture;
    (void)global_alpha;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaAssociateSubpicture(
    VADriverContextP ctx, VASubpictureID subpicture, VASurfaceID* target_surfaces,
    int num_surfaces, short src_x, short src_y, unsigned short src_width,
    unsigned short src_height, short dest_x, short dest_y,
    unsigned short dest_width, unsigned short dest_height,
    unsigned int flags) {
    (void)ctx;
    (void)subpicture;
    (void)target_surfaces;
    (void)num_surfaces;
    (void)src_x;
    (void)src_y;
    (void)src_width;
    (void)src_height;
    (void)dest_x;
    (void)dest_y;
    (void)dest_width;
    (void)dest_height;
    (void)flags;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaDeassociateSubpicture(VADriverContextP ctx,
                                        VASubpictureID subpicture,
                                        VASurfaceID* target_surfaces,
                                        int num_surfaces) {
    (void)ctx;
    (void)subpicture;
    (void)target_surfaces;
    (void)num_surfaces;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaQueryDisplayAttributes(VADriverContextP ctx,
                                         VADisplayAttribute* attr_list,
                                         int* num_attributes) {
    (void)ctx;
    (void)attr_list;
    if (num_attributes == nullptr) {
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }
    *num_attributes = 0;
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaGetDisplayAttributes(VADriverContextP ctx,
                                       VADisplayAttribute* attr_list,
                                       int num_attributes) {
    (void)ctx;
    (void)attr_list;
    (void)num_attributes;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaSetDisplayAttributes(VADriverContextP ctx,
                                       VADisplayAttribute* attr_list,
                                       int num_attributes) {
    (void)ctx;
    (void)attr_list;
    (void)num_attributes;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaLockSurface(VADriverContextP ctx, VASurfaceID surface,
                              unsigned int* fourcc, unsigned int* luma_stride,
                              unsigned int* chroma_u_stride,
                              unsigned int* chroma_v_stride,
                              unsigned int* luma_offset,
                              unsigned int* chroma_u_offset,
                              unsigned int* chroma_v_offset,
                              unsigned int* buffer_name, void** buffer) {
    (void)ctx;
    (void)surface;
    (void)fourcc;
    (void)luma_stride;
    (void)chroma_u_stride;
    (void)chroma_v_stride;
    (void)luma_offset;
    (void)chroma_u_offset;
    (void)chroma_v_offset;
    (void)buffer_name;
    (void)buffer;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaUnlockSurface(VADriverContextP ctx, VASurfaceID surface) {
    (void)ctx;
    (void)surface;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaAcquireBufferHandle(VADriverContextP ctx, VABufferID buf_id,
                                      VABufferInfo* buf_info) {
    (void)ctx;
    (void)buf_id;
    (void)buf_info;
    return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
}

VAStatus vtable_vaReleaseBufferHandle(VADriverContextP ctx, VABufferID buf_id) {
    (void)ctx;
    (void)buf_id;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaCreateMFContext(VADriverContextP ctx,
                                  VAMFContextID* mfe_context) {
    (void)ctx;
    (void)mfe_context;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaMFAddContext(VADriverContextP ctx, VAMFContextID mf_context,
                               VAContextID context) {
    (void)ctx;
    (void)mf_context;
    (void)context;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaMFReleaseContext(VADriverContextP ctx,
                                   VAMFContextID mf_context,
                                   VAContextID context) {
    (void)ctx;
    (void)mf_context;
    (void)context;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaMFSubmit(VADriverContextP ctx, VAMFContextID mf_context,
                           VAContextID* contexts, int num_contexts) {
    (void)ctx;
    (void)mf_context;
    (void)contexts;
    (void)num_contexts;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaCreateBuffer2(VADriverContextP ctx, VAContextID context,
                                VABufferType type, unsigned int width,
                                unsigned int height, unsigned int* unit_size,
                                unsigned int* pitch, VABufferID* buf_id) {
    (void)ctx;
    (void)context;
    (void)type;
    (void)width;
    (void)height;
    (void)unit_size;
    (void)pitch;
    (void)buf_id;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaQueryProcessingRate(VADriverContextP ctx,
                                      VAConfigID config_id,
                                      VAProcessingRateParameter* proc_buf,
                                      unsigned int* processing_rate) {
    (void)ctx;
    (void)config_id;
    (void)proc_buf;
    (void)processing_rate;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

VAStatus vtable_vaSyncBuffer(VADriverContextP ctx, VABufferID buf_id,
                             uint64_t timeout_ns) {
    DriverState* st = get_state(ctx);
    if (st == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    std::unique_lock<std::mutex> lk(st->mu);
    auto it = st->buffers.find(buf_id);
    if (it == st->buffers.end()) {
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    Buffer& b = it->second;
    if (vaapi_trace_enabled()) {
        std::fprintf(stderr,
                     "[u2604_vaapi] vaSyncBuffer id=%u type=%u coded=%d ready=%d "
                     "err=%d timeout_ns=%llu\n",
                     buf_id, static_cast<unsigned>(b.type), b.coded ? 1 : 0,
                     b.coded_ready ? 1 : 0, b.coded_error ? 1 : 0,
                     static_cast<unsigned long long>(timeout_ns));
    }
    if (b.coded || b.type == VAEncCodedBufferType) {
        int timeout_ms = kEncodeTimeoutMs;
        if (timeout_ns == 0) {
            timeout_ms = 0;
        } else if (timeout_ns >= 60000000000ull) {
            timeout_ms = 60000;
        } else {
            const uint64_t ms = (timeout_ns + 999999ull) / 1000000ull;
            timeout_ms = static_cast<int>(ms);
        }
        return wait_coded_buffer_locked(st, lk, b, timeout_ms);
    }
    return VA_STATUS_SUCCESS;
}

VAStatus vtable_vaCopy(VADriverContextP ctx, VACopyObject* dst,
                       VACopyObject* src, VACopyOption option) {
    (void)ctx;
    (void)dst;
    (void)src;
    (void)option;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

void fill_vtable(VADriverVTable* vt) {
    vt->vaTerminate = vtable_vaTerminate;
    vt->vaQueryConfigProfiles = vtable_vaQueryConfigProfiles;
    vt->vaQueryConfigEntrypoints = vtable_vaQueryConfigEntrypoints;
    vt->vaGetConfigAttributes = vtable_vaGetConfigAttributes;
    vt->vaCreateConfig = vtable_vaCreateConfig;
    vt->vaDestroyConfig = vtable_vaDestroyConfig;
    vt->vaQueryConfigAttributes = vtable_vaQueryConfigAttributes;
    vt->vaCreateSurfaces = vtable_vaCreateSurfaces;
    vt->vaDestroySurfaces = vtable_vaDestroySurfaces;
    vt->vaCreateContext = vtable_vaCreateContext;
    vt->vaDestroyContext = vtable_vaDestroyContext;
    vt->vaCreateBuffer = vtable_vaCreateBuffer;
    vt->vaBufferSetNumElements = vtable_vaBufferSetNumElements;
    vt->vaMapBuffer = vtable_vaMapBuffer;
    vt->vaUnmapBuffer = vtable_vaUnmapBuffer;
    vt->vaDestroyBuffer = vtable_vaDestroyBuffer;
    vt->vaBeginPicture = vtable_vaBeginPicture;
    vt->vaRenderPicture = vtable_vaRenderPicture;
    vt->vaEndPicture = vtable_vaEndPicture;
    vt->vaSyncSurface = vtable_vaSyncSurface;
    vt->vaQuerySurfaceStatus = vtable_vaQuerySurfaceStatus;
    vt->vaQuerySurfaceError = vtable_vaQuerySurfaceError;
    vt->vaPutSurface = vtable_vaPutSurface;
    vt->vaQueryImageFormats = vtable_vaQueryImageFormats;
    vt->vaCreateImage = vtable_vaCreateImage;
    vt->vaDeriveImage = vtable_vaDeriveImage;
    vt->vaDestroyImage = vtable_vaDestroyImage;
    vt->vaSetImagePalette = vtable_vaSetImagePalette;
    vt->vaGetImage = vtable_vaGetImage;
    vt->vaPutImage = vtable_vaPutImage;
    vt->vaQuerySubpictureFormats = vtable_vaQuerySubpictureFormats;
    vt->vaCreateSubpicture = vtable_vaCreateSubpicture;
    vt->vaDestroySubpicture = vtable_vaDestroySubpicture;
    vt->vaSetSubpictureImage = vtable_vaSetSubpictureImage;
    vt->vaSetSubpictureChromakey = vtable_vaSetSubpictureChromakey;
    vt->vaSetSubpictureGlobalAlpha = vtable_vaSetSubpictureGlobalAlpha;
    vt->vaAssociateSubpicture = vtable_vaAssociateSubpicture;
    vt->vaDeassociateSubpicture = vtable_vaDeassociateSubpicture;
    vt->vaQueryDisplayAttributes = vtable_vaQueryDisplayAttributes;
    vt->vaGetDisplayAttributes = vtable_vaGetDisplayAttributes;
    vt->vaSetDisplayAttributes = vtable_vaSetDisplayAttributes;
    vt->vaBufferInfo = vtable_vaBufferInfo;
    vt->vaLockSurface = vtable_vaLockSurface;
    vt->vaUnlockSurface = vtable_vaUnlockSurface;
    vt->vaGetSurfaceAttributes = vtable_vaGetSurfaceAttributes;
    vt->vaCreateSurfaces2 = vtable_vaCreateSurfaces2;
    vt->vaQuerySurfaceAttributes = vtable_vaQuerySurfaceAttributes;
    vt->vaAcquireBufferHandle = vtable_vaAcquireBufferHandle;
    vt->vaReleaseBufferHandle = vtable_vaReleaseBufferHandle;
    vt->vaCreateMFContext = vtable_vaCreateMFContext;
    vt->vaMFAddContext = vtable_vaMFAddContext;
    vt->vaMFReleaseContext = vtable_vaMFReleaseContext;
    vt->vaMFSubmit = vtable_vaMFSubmit;
    vt->vaCreateBuffer2 = vtable_vaCreateBuffer2;
    vt->vaQueryProcessingRate = vtable_vaQueryProcessingRate;
    vt->vaExportSurfaceHandle = vtable_vaExportSurfaceHandle;
    vt->vaSyncSurface2 = vtable_vaSyncSurface2;
    vt->vaSyncBuffer = vtable_vaSyncBuffer;
    vt->vaCopy = vtable_vaCopy;
    vt->vaMapBuffer2 = vtable_vaMapBuffer2;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) VAStatus
__vaDriverInit_1_23(VADriverContextP ctx) {
    if (ctx == nullptr) {
        return VA_STATUS_ERROR_INVALID_DISPLAY;
    }
    if (ctx->vtable == nullptr) {
        ctx->vtable = static_cast<VADriverVTable*>(
            std::calloc(1, sizeof(VADriverVTable)));
        if (ctx->vtable == nullptr) {
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
        }
    }
    fill_vtable(ctx->vtable);

    ctx->max_profiles = static_cast<int>(sizeof(kSupportedProfiles) /
                                         sizeof(kSupportedProfiles[0]));
    ctx->max_entrypoints = 4;
    ctx->max_attributes = 16;
    ctx->max_image_formats = 4;
    ctx->max_subpic_formats = 1;
    ctx->max_display_attributes = 1;
    ctx->str_vendor = "Mesa Gallium driver 26.2.4 for u2604 XRING O1 VPU";
    ctx->version_major = 1;
    ctx->version_minor = 23;

    if (const char* tr = std::getenv("U2604_VAAPI_TRACE");
        tr != nullptr && tr[0] == '1') {
        std::fprintf(stderr, "[u2604_vaapi] __vaDriverInit_1_23 vendor='%s'\n",
                     ctx->str_vendor);
    }

    DriverState* st = new (std::nothrow) DriverState();
    if (st == nullptr) {
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    ctx->pDriverData = st;
    return VA_STATUS_SUCCESS;
}

extern "C" __attribute__((visibility("default"))) VAStatus
__vaDriverInit_1_22(VADriverContextP ctx) {
    return __vaDriverInit_1_23(ctx);
}
