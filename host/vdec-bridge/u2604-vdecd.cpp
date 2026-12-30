// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// u2604-vdecd: T74 Phase 1 zero-copy DMA-BUF cross-container hardware video
// decode bridge daemon.
//
// Android build (__ANDROID__):
//   - Uses c2.xring.{avc,hevc,av1,vp9}.decoder with AImageReader
//     (AIMAGE_FORMAT_YUV_420_888, GPU_SAMPLED_IMAGE | CPU_READ_OFTEN,
//     maxImages=10) and passes the linear NV12 DMA-BUF fd to the client via
//     SCM_RIGHTS.
//   - Async MediaCodec callbacks only enqueue into bounded queues; dedicated
//     feeder/output worker threads call the MediaCodec buffer APIs.
//   - At most VDEC_MAX_IN_FLIGHT (6) un-released AImage leases are allowed so
//     the 10-image AImageReader never drops a frame.
//
// Host build (U2604_VDEC_MOCK_BACKEND=1):
//   - Exact same socket/SO_PEERCRED/framing/lease/backpressure/flush state
//     machine, with a memfd_create() mock decoder backend for unit tests.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "u2604_vdec_proto.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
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
#include <memory>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <string>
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
#include <unordered_set>
#include <vector>

#ifndef U2604_VDEC_MOCK_BACKEND
#ifdef __ANDROID__
#define U2604_VDEC_MOCK_BACKEND 0
#else
#define U2604_VDEC_MOCK_BACKEND 1
#endif
#endif

#if U2604_VDEC_MOCK_BACKEND && defined(__ANDROID__)
#error "U2604_VDEC_MOCK_BACKEND is host-only"
#endif

#ifdef __ANDROID__
#include <dlfcn.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#endif

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

#ifdef __ANDROID__
// AHardwareBuffer_getNativeHandle is exported by libandroid.so in NDK r27c
// but is not declared in the public android/hardware_buffer.h header.
// The ABI is the AOSP native_handle_t layout: int version, numFds, numInts,
// followed by numFds file descriptors and numInts opaque ints.
struct NativeHandleCompat {
    int version;
    int numFds;
    int numInts;
    int data[0];
};

extern "C" const NativeHandleCompat* AHardwareBuffer_getNativeHandle(
    const AHardwareBuffer* buffer) __attribute__((weak));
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
    std::fprintf(stderr, "u2604-vdecd: %s\n", buf);
}

constexpr size_t kMaxQueuedPacketBytes = 64u * 1024u * 1024u;
constexpr size_t kInputQueueCapacity = 64u;
constexpr size_t kOutputQueueCapacity = 64u;
constexpr size_t kImageQueueCapacity = 16u;
constexpr size_t kMockFrameQueueCapacity = 4096u;

struct FrameMeta {
    uint64_t pts_us = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t slice_height = 0;
    uint32_t y_offset = 0;
    uint32_t uv_offset = 0;
    uint64_t dmabuf_size = 0;
    uint32_t frame_flags = VDEC_FRAME_ZERO_COPY_DMABUF;
};

struct Packet {
    uint64_t pts_us = 0;
    uint32_t pkt_flags = 0;
    std::vector<uint8_t> data;
};

#if U2604_VDEC_MOCK_BACKEND
struct MockFrame {
    int fd = -1;
    uint64_t dmabuf_size = 0;
    uint64_t seq = 0;
};

struct MockJob {
    uint64_t pts_us = 0;
    uint32_t pkt_flags = 0;
};
#else
struct CodecOutputItem {
    int32_t index = -1;
    AMediaCodecBufferInfo info {};
};

struct ImageItem {
    AImage* image = nullptr;
    int fd = -1;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t slice_height = 0;
    uint32_t y_offset = 0;
    uint32_t uv_offset = 0;
    uint64_t dmabuf_size = 0;
};
#endif

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

class VdecSession {
public:
    VdecSession(int fd, uid_t uid, bool verbose)
        : fd_(fd), uid_(uid), verbose_(verbose) {}

    ~VdecSession() {
        stop_and_cleanup_backend();
        if (fd_ >= 0) {
            (void)close(fd_);
            fd_ = -1;
        }
    }

    VdecSession(const VdecSession&) = delete;
    VdecSession& operator=(const VdecSession&) = delete;

    int fd() const { return fd_; }
    uid_t uid() const { return uid_; }

    void request_stop();
    void run();

private:
    // ---- Common state -----------------------------------------------------
    int fd_ = -1;
    uid_t uid_ = 0;
    bool verbose_ = false;

    std::atomic<bool> stop_ {false};
    std::atomic<bool> failed_ {false};

    std::mutex mu_;
    std::condition_variable cv_;
    std::mutex send_mu_;

    std::string error_msg_;
    bool error_sent_ = false;
    bool open_ = false;

    uint64_t next_frame_id_ = 1;
    uint64_t frames_sent_ = 0;
    uint64_t frames_released_ = 0;
    std::unordered_map<uint64_t, void*> held_images_;
    size_t max_in_flight_ = VDEC_MAX_IN_FLIGHT;

    // Flush coordination between the session thread and worker threads.
    bool flush_requested_ = false;
    int flush_phase_ = 0; /* 0 idle, 1 wait paused, 2 codec flush, 3 done */
    bool flush_codec_done_ = false;
    bool feeder_paused_ = false;
    bool output_paused_ = false;
    uint64_t flush_id_ = 0;

    // ---- Common methods ---------------------------------------------------
    bool send_error_once(uint32_t code, const std::string& msg);
    void fail_session(uint32_t code, const std::string& msg);
#if !U2604_VDEC_MOCK_BACKEND
    void set_async_error(const std::string& msg);
#endif
    void release_frame(uint64_t frame_id);
    void release_all_held();
    bool wait_for_in_flight_slot_locked(std::unique_lock<std::mutex>& lock);
    bool send_open_ok(const struct u2604_vdec_open_ok_payload& ok);
    bool send_frame_and_hold(void* handle, int fd_to_send,
                             const FrameMeta& meta);
    bool send_eos_message();
    bool send_flush_ok(uint64_t flush_id);
    bool handle_flush(uint64_t flush_id);
    void stop_and_cleanup_backend();
    void session_cleanup();

    // ---- Backend interface (implemented once per build) -------------------
    bool backend_open(const struct u2604_vdec_open_payload& op,
                      const uint8_t* csd, uint32_t csd_len,
                      struct u2604_vdec_open_ok_payload* ok,
                      std::string* err);
    bool backend_submit_packet(uint64_t pts_us, uint32_t pkt_flags,
                               const uint8_t* data, size_t len,
                               std::string* err);
    bool backend_do_flush_codec(std::string* err);
    void backend_drop_queued_packets_locked();
    void backend_clear_after_flush_locked(std::vector<void*>* stale_images);
    bool is_p010_ = false;
    void release_backend_handle(void* handle);
    void delete_stale_image(void* handle);
    void backend_teardown();

#if U2604_VDEC_MOCK_BACKEND
    // ---- Mock backend -----------------------------------------------------
    uint32_t mock_width_ = 0;
    uint32_t mock_height_ = 0;
    uint32_t mock_stride_ = 0;
    uint32_t mock_slice_height_ = 0;
    uint64_t mock_uv_offset_ = 0;
    uint64_t mock_dmabuf_size_ = 0;
    uint64_t mock_frame_seq_ = 0;
    bool mock_input_eos_queued_ = false;
    std::deque<Packet> packet_queue_;
    size_t queued_packet_bytes_ = 0;
    std::deque<MockJob> frame_queue_;
    std::thread feeder_thread_;
    std::thread output_thread_;

    void mock_feeder_loop();
    void mock_output_loop();
    MockFrame* mock_make_frame(uint64_t pts_us, std::string* err);
    void mock_teardown();
#else
    // ---- Android backend --------------------------------------------------
    AMediaCodec* codec_ = nullptr;
    bool codec_started_ = false;
    AImageReader* reader_ = nullptr;
    ANativeWindow* window_ = nullptr;
    std::atomic<int32_t> out_width_ {0};
    std::atomic<int32_t> out_height_ {0};
    std::atomic<int32_t> out_stride_ {0};
    std::atomic<int32_t> out_slice_height_ {0};
    bool input_eos_queued_ = false;
    std::deque<int32_t> input_queue_;
    std::deque<CodecOutputItem> output_queue_;
    std::deque<ImageItem> image_queue_;
    std::deque<Packet> packet_queue_;
    size_t queued_packet_bytes_ = 0;
    std::thread feeder_thread_;
    std::thread output_thread_;

    void android_feeder_loop();
    void android_output_loop();
    bool android_flush_codec(std::string* err);
    void android_teardown();

    static void on_async_input_available(AMediaCodec* codec, void* userdata,
                                         int32_t index);
    static void on_async_output_available(AMediaCodec* codec, void* userdata,
                                          int32_t index,
                                          AMediaCodecBufferInfo* info);
    static void on_async_format_changed(AMediaCodec* codec, void* userdata,
                                        AMediaFormat* format);
    static void on_async_error(AMediaCodec* codec, void* userdata,
                               media_status_t error, int32_t action_code,
                               const char* detail);
    static void on_image_available(void* context, AImageReader* reader);
#endif
};

// ---------------------------------------------------------------------------
// Common session helpers
// ---------------------------------------------------------------------------

void VdecSession::request_stop() {
    stop_.store(true, std::memory_order_release);
    if (fd_ >= 0) {
        (void)shutdown(fd_, SHUT_RDWR);
    }
    cv_.notify_all();
}

bool VdecSession::send_error_once(uint32_t code, const std::string& msg) {
    std::lock_guard<std::mutex> send_lock(send_mu_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (error_sent_) {
            return false;
        }
        error_sent_ = true;
    }
    struct u2604_vdec_error_payload ep;
    memset(&ep, 0, sizeof(ep));
    ep.err_code = code;
    const size_t n =
        msg.size() < sizeof(ep.message) - 1 ? msg.size() : sizeof(ep.message) - 1;
    if (n > 0) {
        memcpy(ep.message, msg.data(), n);
    }
    ep.message[n] = '\0';
    char errbuf[128] = {0};
    const int rc = vdec_send_msg(fd_, VDEC_MSG_ERROR, &ep,
                                 (uint32_t)sizeof(ep), -1, 0, errbuf,
                                 sizeof(errbuf));
    if (rc != 0) {
        log_line(verbose_, "fd=%d failed to send ERROR: %s", fd_,
                 errbuf[0] != '\0' ? errbuf : "unknown");
    }
    return rc == 0;
}

void VdecSession::fail_session(uint32_t code, const std::string& msg) {
    bool expected = false;
    if (!failed_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (error_msg_.empty()) {
            error_msg_ = msg;
        }
    }
    log_line(verbose_, "fd=%d session failure: %s", fd_, msg.c_str());
    (void)send_error_once(code, msg);
    request_stop();
}

#if !U2604_VDEC_MOCK_BACKEND
void VdecSession::set_async_error(const std::string& msg) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!failed_.load(std::memory_order_relaxed)) {
            failed_.store(true, std::memory_order_release);
            error_msg_ = msg;
        }
    }
    cv_.notify_all();
    // Wake the session thread blocked in recv() without preventing it from
    // sending the ERROR message before cleanup.
    if (fd_ >= 0) {
        (void)shutdown(fd_, SHUT_RD);
    }
}
#endif

void VdecSession::release_frame(uint64_t frame_id) {
    void* handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = held_images_.find(frame_id);
        if (it == held_images_.end()) {
            if (verbose_) {
                log_line(true, "fd=%d RELEASE_FRAME unknown frame_id=%llu",
                         fd_, (unsigned long long)frame_id);
            }
            return;
        }
        handle = it->second;
        held_images_.erase(it);
        ++frames_released_;
    }
    release_backend_handle(handle);
    cv_.notify_all();
}

void VdecSession::release_all_held() {
    std::vector<void*> handles;
    {
        // Exclude an in-progress FRAME send: a flush/teardown must not free a
        // lease handle while its fd is still being passed through sendmsg().
        std::lock_guard<std::mutex> send_lock(send_mu_);
        std::lock_guard<std::mutex> lock(mu_);
        handles.reserve(held_images_.size());
        for (const auto& kv : held_images_) {
            handles.push_back(kv.second);
        }
        held_images_.clear();
    }
    for (void* handle : handles) {
        release_backend_handle(handle);
    }
    if (!handles.empty()) {
        cv_.notify_all();
    }
}

bool VdecSession::wait_for_in_flight_slot_locked(
    std::unique_lock<std::mutex>& lock) {
    cv_.wait(lock, [this] {
        return stop_.load(std::memory_order_acquire) ||
               failed_.load(std::memory_order_acquire) || flush_requested_ ||
               held_images_.size() < max_in_flight_;
    });
    if (stop_.load(std::memory_order_acquire) ||
        failed_.load(std::memory_order_acquire) || flush_requested_) {
        return false;
    }
    return held_images_.size() < max_in_flight_;
}

bool VdecSession::send_open_ok(
    const struct u2604_vdec_open_ok_payload& ok) {
    std::lock_guard<std::mutex> send_lock(send_mu_);
    char errbuf[128] = {0};
    const int rc = vdec_send_msg(fd_, VDEC_MSG_OPEN_OK, &ok,
                                 (uint32_t)sizeof(ok), -1, 0, errbuf,
                                 sizeof(errbuf));
    if (rc != 0) {
        log_line(verbose_, "fd=%d failed to send OPEN_OK: %s", fd_, errbuf);
        return false;
    }
    return true;
}

bool VdecSession::send_frame_and_hold(void* handle, int fd_to_send,
                                      const FrameMeta& meta) {
    uint64_t frame_id = 0;
    char errbuf[128] = {0};
    int rc = 0;
    bool still_owned = false;
    {
        // Lock order is send_mu_ -> mu_ everywhere (send_error_once,
        // send_eos_message, release_all_held, send_frame_and_hold).
        // Hold send_mu_ across insertion + send so flush/teardown cannot
        // release the lease handle while its fd is sent via SCM_RIGHTS.
        std::lock_guard<std::mutex> send_lock(send_mu_);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!stop_.load(std::memory_order_acquire) &&
                !failed_.load(std::memory_order_acquire) &&
                !flush_requested_) {
                frame_id = next_frame_id_++;
                held_images_[frame_id] = handle;
                ++frames_sent_;
            }
        }
        if (frame_id != 0) {
            struct u2604_vdec_frame_payload fp;
            memset(&fp, 0, sizeof(fp));
            fp.frame_id = frame_id;
            fp.pts_us = (int64_t)meta.pts_us;
            fp.width = meta.width;
            fp.height = meta.height;
            fp.stride = meta.stride;
            fp.slice_height = meta.slice_height;
            fp.y_offset = meta.y_offset;
            fp.uv_offset = meta.uv_offset;
            fp.dmabuf_size = meta.dmabuf_size;
            fp.frame_flags = meta.frame_flags;

            rc = vdec_send_msg(fd_, VDEC_MSG_FRAME, &fp, (uint32_t)sizeof(fp),
                               fd_to_send, 0, errbuf, sizeof(errbuf));
            if (rc != 0) {
                std::lock_guard<std::mutex> lock(mu_);
                auto it = held_images_.find(frame_id);
                if (it != held_images_.end()) {
                    held_images_.erase(it);
                    still_owned = true;
                    if (frames_sent_ > 0) {
                        --frames_sent_;
                    }
                }
            }
        }
    }
    if (frame_id == 0) {
        // Session is stopping/flushing; caller transferred handle ownership.
        release_backend_handle(handle);
        return false;
    }
    if (rc != 0) {
        if (still_owned) {
            release_backend_handle(handle);
        }
        fail_session(VDEC_ERR_INTERNAL,
                     std::string("send FRAME failed: ") + errbuf);
        return false;
    }
    return true;
}

bool VdecSession::send_eos_message() {
    struct u2604_vdec_eos_payload ep;
    memset(&ep, 0, sizeof(ep));
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_.load(std::memory_order_acquire) ||
            failed_.load(std::memory_order_acquire) || flush_requested_) {
            return true;
        }
        ep.frames_sent = frames_sent_;
        ep.frames_released = frames_released_;
    }
    char errbuf[128] = {0};
    int rc = 0;
    {
        std::lock_guard<std::mutex> send_lock(send_mu_);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire) || flush_requested_) {
                return true;
            }
        }
        rc = vdec_send_msg(fd_, VDEC_MSG_EOS, &ep, (uint32_t)sizeof(ep), -1,
                           0, errbuf, sizeof(errbuf));
    }
    if (rc != 0) {
        fail_session(VDEC_ERR_INTERNAL,
                     std::string("send EOS failed: ") + errbuf);
        return false;
    }
    return true;
}

bool VdecSession::send_flush_ok(uint64_t flush_id) {
    struct u2604_vdec_flush_payload fp;
    memset(&fp, 0, sizeof(fp));
    fp.flush_id = flush_id;
    std::lock_guard<std::mutex> send_lock(send_mu_);
    char errbuf[128] = {0};
    const int rc = vdec_send_msg(fd_, VDEC_MSG_FLUSH_OK, &fp,
                                 (uint32_t)sizeof(fp), -1, 0, errbuf,
                                 sizeof(errbuf));
    if (rc != 0) {
        log_line(verbose_, "fd=%d failed to send FLUSH_OK: %s", fd_, errbuf);
        return false;
    }
    return true;
}

bool VdecSession::handle_flush(uint64_t flush_id) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (flush_requested_) {
            return false;
        }
        flush_requested_ = true;
        flush_id_ = flush_id;
        flush_phase_ = 1;
        flush_codec_done_ = false;
        backend_drop_queued_packets_locked();
    }
    cv_.notify_all();

    // Release leases twice: once now to unblock a waiting output worker, and
    // again after both workers are parked so no late pre-flush frame survives.
    release_all_held();

    {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] {
            return stop_.load(std::memory_order_acquire) ||
                   failed_.load(std::memory_order_acquire) ||
                   (feeder_paused_ && output_paused_);
        });
        if (stop_.load(std::memory_order_acquire) ||
            failed_.load(std::memory_order_acquire)) {
            return false;
        }
    }
    release_all_held();

    {
        std::unique_lock<std::mutex> lock(mu_);
        flush_phase_ = 2;
        cv_.notify_all();
        cv_.wait(lock, [this] {
            return stop_.load(std::memory_order_acquire) ||
                   failed_.load(std::memory_order_acquire) ||
                   flush_codec_done_;
        });
        if (stop_.load(std::memory_order_acquire) ||
            failed_.load(std::memory_order_acquire)) {
            return false;
        }
    }

    std::vector<void*> stale_images;
    {
        std::lock_guard<std::mutex> lock(mu_);
        backend_clear_after_flush_locked(&stale_images);
        flush_phase_ = 3;
    }
    for (void* image : stale_images) {
        delete_stale_image(image);
    }

    // Workers are still parked; send FLUSH_OK before resuming them so no
    // post-flush FRAME can overtake the FLUSH_OK on the wire.
    const bool sent = send_flush_ok(flush_id);
    {
        std::lock_guard<std::mutex> lock(mu_);
        flush_requested_ = false;
        flush_phase_ = 0;
        flush_codec_done_ = false;
    }
    cv_.notify_all();
    return sent;
}

void VdecSession::stop_and_cleanup_backend() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_.store(true, std::memory_order_release);
        flush_requested_ = false;
    }
    cv_.notify_all();
    backend_teardown();
}

void VdecSession::run() {
    log_line(verbose_, "fd=%d session start uid=%u", fd_, (unsigned)uid_);
    for (;;) {
        if (stop_.load(std::memory_order_acquire) ||
            failed_.load(std::memory_order_acquire)) {
            break;
        }
        struct u2604_vdec_msg_hdr hdr;
        memset(&hdr, 0, sizeof(hdr));
        void* payload = nullptr;
        uint32_t plen = 0;
        int rfd = -1;
        char errbuf[256] = {0};
        const int rc = vdec_recv_msg_alloc(fd_, &hdr, &payload, &plen, &rfd,
                                           errbuf, sizeof(errbuf));
        if (rc != 0) {
            if (rc == -EMSGSIZE) {
                (void)send_error_once(VDEC_ERR_TOO_LARGE, errbuf);
            } else if (rc == -EPROTO) {
                (void)send_error_once(VDEC_ERR_PROTOCOL, errbuf);
            } else if (rc != -ECONNRESET && verbose_) {
                log_line(true, "fd=%d recv error: %s", fd_,
                         errbuf[0] != '\0' ? errbuf : "unknown");
            }
            vdec_free_msg(payload);
            vdec_close_fd(&rfd);
            break;
        }

        if (rfd >= 0) {
            vdec_close_fd(&rfd);
            (void)send_error_once(
                VDEC_ERR_PROTOCOL,
                "unexpected SCM_RIGHTS fd on client->host message");
            vdec_free_msg(payload);
            break;
        }

        bool close_session = false;
        switch (hdr.type) {
            case VDEC_MSG_OPEN: {
                if (open_) {
                    (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                          "OPEN received on already-open session");
                    close_session = true;
                    break;
                }
                if (plen < sizeof(struct u2604_vdec_open_payload)) {
                    (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                          "OPEN payload too short");
                    close_session = true;
                    break;
                }
                struct u2604_vdec_open_payload op;
                memset(&op, 0, sizeof(op));
                memcpy(&op, payload, sizeof(op));
                const bool codec_ok =
                    op.codec_id >= VDEC_CODEC_AVC &&
                    op.codec_id <= VDEC_CODEC_VP9;
                const bool dims_ok = op.width > 0 && op.height > 0 &&
                                     op.width <= 16384u &&
                                     op.height <= 16384u &&
                                     (uint64_t)op.width * op.height <=
                                         8192ull * 8192ull;
                const bool csd_ok =
                    op.csd_len <= VDEC_MAX_OPEN_CSD_BYTES &&
                    (uint64_t)plen ==
                        (uint64_t)sizeof(op) + (uint64_t)op.csd_len;
                if (!codec_ok || !dims_ok || !csd_ok) {
                    (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                          "invalid OPEN parameters");
                    close_session = true;
                    break;
                }
                const uint8_t* csd = nullptr;
                if (op.csd_len > 0) {
                    csd = static_cast<const uint8_t*>(payload) +
                          sizeof(struct u2604_vdec_open_payload);
                }
                struct u2604_vdec_open_ok_payload ok;
                memset(&ok, 0, sizeof(ok));
                std::string berr;
                if (!backend_open(op, csd, op.csd_len, &ok, &berr)) {
                    (void)send_error_once(VDEC_ERR_CODEC,
                                          berr.empty() ? "backend open failed"
                                                       : berr);
                    close_session = true;
                    break;
                }
                if (!send_open_ok(ok)) {
                    close_session = true;
                    break;
                }
                open_ = true;
                log_line(verbose_,
                         "fd=%d OPEN ok codec=%u %ux%u stride=%u slice_h=%u "
                         "max_in_flight=%u csd=%u",
                         fd_, op.codec_id, ok.width, ok.height, ok.stride,
                         ok.slice_height, ok.max_in_flight, op.csd_len);
                break;
            }
            case VDEC_MSG_PACKET: {
                if (!open_) {
                    (void)send_error_once(VDEC_ERR_NOT_OPEN,
                                          "PACKET before OPEN");
                    close_session = true;
                    break;
                }
                if (plen < sizeof(struct u2604_vdec_packet_payload)) {
                    (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                          "PACKET payload too short");
                    close_session = true;
                    break;
                }
                struct u2604_vdec_packet_payload pp;
                memset(&pp, 0, sizeof(pp));
                memcpy(&pp, payload, sizeof(pp));
                const uint32_t data_len =
                    plen - (uint32_t)sizeof(struct u2604_vdec_packet_payload);
                if (data_len > VDEC_MAX_PACKET_BYTES) {
                    (void)send_error_once(VDEC_ERR_TOO_LARGE,
                                          "PACKET bitstream exceeds 16 MiB cap");
                    close_session = true;
                    break;
                }
                const uint8_t* data = nullptr;
                if (data_len > 0) {
                    data = static_cast<const uint8_t*>(payload) +
                           sizeof(struct u2604_vdec_packet_payload);
                }
                std::string berr;
                if (!backend_submit_packet(pp.pts_us, pp.pkt_flags, data,
                                           data_len, &berr)) {
                    (void)send_error_once(VDEC_ERR_BUSY,
                                          berr.empty() ? "packet queue rejected"
                                                       : berr);
                    close_session = true;
                    break;
                }
                break;
            }
            case VDEC_MSG_RELEASE_FRAME: {
                if (plen < sizeof(struct u2604_vdec_release_frame_payload)) {
                    (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                          "RELEASE_FRAME payload too short");
                    close_session = true;
                    break;
                }
                if (!open_) {
                    (void)send_error_once(VDEC_ERR_NOT_OPEN,
                                          "RELEASE_FRAME before OPEN");
                    close_session = true;
                    break;
                }
                struct u2604_vdec_release_frame_payload rp;
                memset(&rp, 0, sizeof(rp));
                memcpy(&rp, payload, sizeof(rp));
                release_frame(rp.frame_id);
                break;
            }
            case VDEC_MSG_FLUSH: {
                if (!open_) {
                    (void)send_error_once(VDEC_ERR_NOT_OPEN, "FLUSH before OPEN");
                    close_session = true;
                    break;
                }
                uint64_t flush_id = 0;
                if (plen == sizeof(struct u2604_vdec_flush_payload)) {
                    struct u2604_vdec_flush_payload fp;
                    memset(&fp, 0, sizeof(fp));
                    memcpy(&fp, payload, sizeof(fp));
                    flush_id = fp.flush_id;
                } else if (plen != 0) {
                    (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                          "invalid FLUSH payload length");
                    close_session = true;
                    break;
                }
                if (!handle_flush(flush_id)) {
                    close_session = true;
                }
                break;
            }
            default: {
                (void)send_error_once(VDEC_ERR_BAD_REQUEST,
                                      "unknown or unexpected message type");
                close_session = true;
                break;
            }
        }
        vdec_free_msg(payload);
        if (close_session) {
            break;
        }
    }

    if (failed_.load(std::memory_order_acquire)) {
        std::string msg;
        {
            std::lock_guard<std::mutex> lock(mu_);
            msg = error_msg_;
        }
        if (msg.empty()) {
            msg = "decoder failure";
        }
        (void)send_error_once(VDEC_ERR_CODEC, msg);
    }

    stop_and_cleanup_backend();
    uint64_t sent = 0;
    uint64_t released = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        sent = frames_sent_;
        released = frames_released_;
    }
    log_line(verbose_,
             "fd=%d session end frames_sent=%llu frames_released=%llu",
             fd_, (unsigned long long)sent, (unsigned long long)released);
}

// ---------------------------------------------------------------------------
// HEVC Main 10 SPS profile detector (shared by mock & Android backends)
// ---------------------------------------------------------------------------

namespace {

#ifndef AIMAGE_FORMAT_YCBCR_P010
#define AIMAGE_FORMAT_YCBCR_P010 0x36
#endif

// Inspect Annex-B CSD for an HEVC SPS (nal_unit_type == 33) whose
// profile_tier_level indicates Main 10 (general_profile_idc == 2 or
// general_profile_compatibility_flag[2] == 1).
bool detect_hevc_main10_csd(const uint8_t* data, uint32_t len) {
    if (data == nullptr || len < 8u) {
        return false;
    }
    auto find_sc = [&](size_t from, size_t* sc_len) -> size_t {
        for (size_t i = from; i + 2u < len; ++i) {
            if (data[i] == 0u && data[i + 1u] == 0u) {
                if (data[i + 2u] == 1u) {
                    *sc_len = 3u;
                    return i;
                }
                if (i + 3u < len && data[i + 2u] == 0u && data[i + 3u] == 1u) {
                    *sc_len = 4u;
                    return i;
                }
            }
        }
        *sc_len = 0u;
        return len;
    };
    size_t pos = 0;
    while (pos < len) {
        size_t sc_len = 0;
        const size_t sc = find_sc(pos, &sc_len);
        if (sc >= len || sc_len == 0) {
            break;
        }
        const size_t nal_start = sc + sc_len;
        size_t next_sc_len = 0;
        const size_t nal_end = find_sc(nal_start, &next_sc_len);
        if (nal_start + 2u < nal_end) {
            const uint8_t nal_type = (uint8_t)((data[nal_start] >> 1) & 0x3Fu);
            if (nal_type == 33u) {
                // Unescape up to 16 bytes of RBSP after the 2-byte NAL header.
                uint8_t rbsp[16];
                size_t out = 0;
                int zeros = 0;
                for (size_t i = nal_start + 2u; i < nal_end && out < sizeof(rbsp);
                     ++i) {
                    const uint8_t b = data[i];
                    if (zeros == 2 && b == 3u) {
                        zeros = 0;
                        continue;
                    }
                    rbsp[out++] = b;
                    zeros = (b == 0u) ? (zeros + 1) : 0;
                }
                // RBSP layout:
                //   byte 0: vps_id(4) max_sub_layers_m1(3) nesting(1)
                //   byte 1: profile_space(2) tier(1) profile_idc(5)
                //   byte 2..5: profile_compatibility_flag[0..31] (MSB first)
                if (out >= 3u) {
                    const uint8_t profile_idc = rbsp[1] & 0x1Fu;
                    const bool compat_main10 = (rbsp[2] & 0x20u) != 0u;
                    if (profile_idc == 2u || (profile_idc == 0u && compat_main10)) {
                        return true;
                    }
                }
            }
        }
        pos = nal_end;
    }
    return false;
}

bool request_wants_p010(const struct u2604_vdec_open_payload& op,
                        const uint8_t* csd, uint32_t csd_len) {
    if ((op.low_latency & VDEC_OPEN_FLAG_10BIT) != 0u) {
        return true;
    }
    if (op.codec_id == VDEC_CODEC_HEVC && detect_hevc_main10_csd(csd, csd_len)) {
        return true;
    }
    return false;
}

}  // namespace

// ===========================================================================
// Mock backend (host unit tests)
// ===========================================================================
#if U2604_VDEC_MOCK_BACKEND

bool VdecSession::backend_open(const struct u2604_vdec_open_payload& op,
                               const uint8_t* csd, uint32_t csd_len,
                               struct u2604_vdec_open_ok_payload* ok,
                               std::string* err) {
    if (op.codec_id < VDEC_CODEC_AVC || op.codec_id > VDEC_CODEC_VP9) {
        *err = "unsupported codec_id";
        return false;
    }
    if (op.width == 0 || op.height == 0 || op.width > 16384u ||
        op.height > 16384u) {
        *err = "invalid mock dimensions";
        return false;
    }
    const bool want_p010 = request_wants_p010(op, csd, csd_len);
    const uint64_t bpp = want_p010 ? 2ull : 1ull;
    const uint64_t stride = (uint64_t)op.width * bpp;
    const uint64_t slice_height = op.height;
    const uint64_t y_bytes = stride * slice_height;
    const uint64_t uv_height = (slice_height + 1u) / 2u;
    const uint64_t uv_bytes = stride * uv_height;
    if (y_bytes > (uint64_t)UINT32_MAX ||
        uv_bytes > (uint64_t)UINT32_MAX) {
        *err = "mock frame layout exceeds 32-bit offsets";
        return false;
    }
    const uint64_t dmabuf_size = y_bytes + uv_bytes;
    if (dmabuf_size > 512ull * 1024ull * 1024ull) {
        *err = "mock frame size exceeds 512 MiB cap";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        is_p010_ = want_p010;
        mock_width_ = op.width;
        mock_height_ = op.height;
        mock_stride_ = (uint32_t)stride;
        mock_slice_height_ = (uint32_t)slice_height;
        mock_uv_offset_ = y_bytes;
        mock_dmabuf_size_ = dmabuf_size;
        mock_frame_seq_ = 0;
        mock_input_eos_queued_ = false;
        packet_queue_.clear();
        frame_queue_.clear();
        queued_packet_bytes_ = 0;
    }

    try {
        feeder_thread_ = std::thread(&VdecSession::mock_feeder_loop, this);
        output_thread_ = std::thread(&VdecSession::mock_output_loop, this);
    } catch (const std::exception& e) {
        *err = std::string("failed to start mock worker threads: ") + e.what();
        mock_teardown();
        return false;
    }

    memset(ok, 0, sizeof(*ok));
    ok->width = op.width;
    ok->height = op.height;
    ok->stride = (uint32_t)stride;
    ok->slice_height = (uint32_t)slice_height;
    ok->fourcc = want_p010 ? VDEC_FOURCC_P010 : VDEC_FOURCC_NV12;
    ok->max_in_flight = (uint32_t)max_in_flight_;
    return true;
}

bool VdecSession::backend_submit_packet(uint64_t pts_us, uint32_t pkt_flags,
                                        const uint8_t* data, size_t len,
                                        std::string* err) {
    std::lock_guard<std::mutex> lock(mu_);
    if (stop_.load(std::memory_order_acquire) ||
        failed_.load(std::memory_order_acquire) || flush_requested_) {
        *err = "session is stopping or flushing";
        return false;
    }
    if (queued_packet_bytes_ + len > kMaxQueuedPacketBytes ||
        packet_queue_.size() >= kMockFrameQueueCapacity) {
        *err = "mock packet queue limit exceeded";
        return false;
    }
    Packet pkt;
    pkt.pts_us = pts_us;
    pkt.pkt_flags = pkt_flags;
    if (len > 0) {
        if (data == nullptr) {
            *err = "null packet data";
            return false;
        }
        pkt.data.assign(data, data + len);
    }
    queued_packet_bytes_ += pkt.data.size();
    packet_queue_.push_back(std::move(pkt));
    cv_.notify_all();
    return true;
}

void VdecSession::backend_drop_queued_packets_locked() {
    packet_queue_.clear();
    queued_packet_bytes_ = 0;
    frame_queue_.clear();
}

void VdecSession::backend_clear_after_flush_locked(
    std::vector<void*>* /*stale_images*/) {
    packet_queue_.clear();
    frame_queue_.clear();
    queued_packet_bytes_ = 0;
    mock_input_eos_queued_ = false;
}

bool VdecSession::backend_do_flush_codec(std::string* /*err*/) {
    return true;
}

void VdecSession::release_backend_handle(void* handle) {
    MockFrame* frame = static_cast<MockFrame*>(handle);
    if (frame == nullptr) {
        return;
    }
    if (frame->fd >= 0) {
        (void)close(frame->fd);
    }
    delete frame;
}

void VdecSession::delete_stale_image(void* /*handle*/) {}

void VdecSession::mock_teardown() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
    if (feeder_thread_.joinable()) {
        feeder_thread_.join();
    }
    if (output_thread_.joinable()) {
        output_thread_.join();
    }
    release_all_held();
    std::deque<MockJob> jobs;
    {
        std::lock_guard<std::mutex> lock(mu_);
        packet_queue_.clear();
        queued_packet_bytes_ = 0;
        jobs.swap(frame_queue_);
    }
    (void)jobs;
}

void VdecSession::backend_teardown() {
    mock_teardown();
}

MockFrame* VdecSession::mock_make_frame(uint64_t pts_us, std::string* err) {
    (void)pts_us;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t slice_height = 0;
    uint64_t uv_offset = 0;
    uint64_t dmabuf_size = 0;
    bool p010 = false;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        p010 = is_p010_;
        width = mock_width_;
        height = mock_height_;
        stride = mock_stride_;
        slice_height = mock_slice_height_;
        uv_offset = mock_uv_offset_;
        dmabuf_size = mock_dmabuf_size_;
        ++mock_frame_seq_;
        seq = mock_frame_seq_;
    }

    const int fd = memfd_create("u2604-vdec-frame", MFD_CLOEXEC);
    if (fd < 0) {
        *err = std::string("memfd_create failed: ") + std::strerror(errno);
        return nullptr;
    }
    if (ftruncate(fd, (off_t)dmabuf_size) != 0) {
        *err = std::string("ftruncate failed: ") + std::strerror(errno);
        (void)close(fd);
        return nullptr;
    }

    const size_t row_bytes = p010 ? (size_t)width * 2u : (size_t)width;
    std::vector<uint8_t> row(row_bytes);
    auto write_row = [&](uint64_t offset, uint32_t row_index,
                         uint8_t base) -> bool {
        if (p010) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint16_t v10 =
                    (uint16_t)(64u + ((base + row_index + x + seq) % 876u));
                const uint16_t sample = (uint16_t)(v10 << 6);
                row[x * 2u] = (uint8_t)(sample & 0xffu);
                row[x * 2u + 1u] = (uint8_t)(sample >> 8);
            }
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                row[x] = (uint8_t)(1u + ((base + row_index + x + seq) % 251u));
            }
        }
        size_t written = 0;
        while (written < row.size()) {
            const ssize_t n = pwrite(fd, row.data() + written,
                                     row.size() - written,
                                     (off_t)(offset + written));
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
    };

    bool write_ok = true;
    const uint64_t y_bytes = (uint64_t)stride * slice_height;
    if (y_bytes <= 256u * 1024u) {
        // Small mock frames: fill the entire Y plane so --out-nv12 tests see
        // a dense non-zero luma plane.
        for (uint32_t y = 0; y < height && write_ok; ++y) {
            write_ok = write_row((uint64_t)y * stride, y, 0x11u);
        }
    } else {
        // Large frames: only touch sampled luma rows to keep memfd sparse.
        std::vector<uint32_t> rows;
        rows.push_back(0);
        rows.push_back(height / 4u);
        rows.push_back(height / 2u);
        rows.push_back((3u * height) / 4u);
        rows.push_back(height > 0 ? height - 1u : 0u);
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        for (uint32_t y : rows) {
            if (y >= height) {
                continue;
            }
            if (!write_row((uint64_t)y * stride, y, 0x11u)) {
                write_ok = false;
                break;
            }
        }
    }

    if (write_ok && uv_offset + row_bytes <= dmabuf_size) {
        // Neutral chroma marker on the first UV row (NV12: 0x80; P010: 0x8000 LE).
        std::vector<uint8_t> uv_row(row_bytes, p010 ? 0x00u : 0x80u);
        if (p010) {
            for (uint32_t i = 1; i < row_bytes; i += 2) {
                uv_row[i] = 0x80u;
            }
        }
        size_t written = 0;
        while (written < uv_row.size()) {
            const ssize_t n = pwrite(fd, uv_row.data() + written,
                                     uv_row.size() - written,
                                     (off_t)(uv_offset + written));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                write_ok = false;
                break;
            }
            if (n == 0) {
                write_ok = false;
                break;
            }
            written += (size_t)n;
        }
    }

    if (!write_ok) {
        *err = std::string("failed to fill mock frame: ") + std::strerror(errno);
        (void)close(fd);
        return nullptr;
    }

    MockFrame* frame = new MockFrame();
    frame->fd = fd;
    frame->dmabuf_size = dmabuf_size;
    frame->seq = seq;
    return frame;
}

void VdecSession::mock_feeder_loop() {
    for (;;) {
        Packet pkt;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] {
                return stop_.load(std::memory_order_acquire) ||
                       failed_.load(std::memory_order_acquire) ||
                       flush_requested_ ||
                       (!packet_queue_.empty() && !mock_input_eos_queued_);
            });
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
            if (flush_requested_) {
                feeder_paused_ = true;
                cv_.notify_all();
                while (flush_requested_ &&
                       !stop_.load(std::memory_order_acquire) &&
                       !failed_.load(std::memory_order_acquire)) {
                    if (flush_phase_ == 2 && !flush_codec_done_) {
                        lock.unlock();
                        std::string ferr;
                        const bool ok = backend_do_flush_codec(&ferr);
                        lock.lock();
                        if (!ok && !failed_.load(std::memory_order_acquire)) {
                            failed_.store(true, std::memory_order_release);
                            error_msg_ = ferr.empty() ? "flush failed" : ferr;
                        }
                        flush_codec_done_ = true;
                        cv_.notify_all();
                    } else {
                        cv_.wait(lock, [this] {
                            return stop_.load(std::memory_order_acquire) ||
                                   failed_.load(std::memory_order_acquire) ||
                                   !flush_requested_ ||
                                   (flush_phase_ == 2 && !flush_codec_done_);
                        });
                    }
                }
                feeder_paused_ = false;
                cv_.notify_all();
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
                continue;
            }
            pkt = std::move(packet_queue_.front());
            packet_queue_.pop_front();
            if (queued_packet_bytes_ >= pkt.data.size()) {
                queued_packet_bytes_ -= pkt.data.size();
            } else {
                queued_packet_bytes_ = 0;
            }
        }

        if ((pkt.pkt_flags & VDEC_PKT_EOS) != 0) {
            std::lock_guard<std::mutex> lock(mu_);
            mock_input_eos_queued_ = true;
            MockJob job;
            job.pts_us = pkt.pts_us;
            job.pkt_flags = VDEC_PKT_EOS;
            frame_queue_.push_back(job);
            cv_.notify_all();
            continue;
        }
        if ((pkt.pkt_flags & VDEC_PKT_CONFIG) != 0 || pkt.data.empty()) {
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (frame_queue_.size() >= kMockFrameQueueCapacity) {
                if (!failed_.load(std::memory_order_acquire)) {
                    failed_.store(true, std::memory_order_release);
                    error_msg_ = "mock frame queue overflow";
                }
                cv_.notify_all();
                return;
            }
            MockJob job;
            job.pts_us = pkt.pts_us;
            job.pkt_flags = pkt.pkt_flags;
            frame_queue_.push_back(job);
            cv_.notify_all();
        }
    }
}

void VdecSession::mock_output_loop() {
    for (;;) {
        MockJob job;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] {
                return stop_.load(std::memory_order_acquire) ||
                       failed_.load(std::memory_order_acquire) ||
                       flush_requested_ || !frame_queue_.empty();
            });
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
            if (flush_requested_) {
                output_paused_ = true;
                cv_.notify_all();
                cv_.wait(lock, [this] {
                    return stop_.load(std::memory_order_acquire) ||
                           failed_.load(std::memory_order_acquire) ||
                           !flush_requested_;
                });
                output_paused_ = false;
                cv_.notify_all();
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
                continue;
            }
            job = frame_queue_.front();
            frame_queue_.pop_front();
        }

        if ((job.pkt_flags & VDEC_PKT_EOS) != 0) {
            if (!send_eos_message()) {
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
            }
            continue;
        }

        // Backpressure gate: wait until fewer than max_in_flight un-released
        // frames are held by the client before producing the next frame.
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (!wait_for_in_flight_slot_locked(lock)) {
                continue;
            }
        }

        std::string ferr;
        MockFrame* frame = mock_make_frame(job.pts_us, &ferr);
        if (frame == nullptr) {
            fail_session(VDEC_ERR_INTERNAL, ferr);
            return;
        }
        FrameMeta meta;
        meta.pts_us = job.pts_us;
        {
            std::lock_guard<std::mutex> lock(mu_);
            meta.width = mock_width_;
            meta.height = mock_height_;
            meta.stride = mock_stride_;
            meta.slice_height = mock_slice_height_;
            meta.y_offset = 0;
            meta.uv_offset = (uint32_t)mock_uv_offset_;
            meta.dmabuf_size = mock_dmabuf_size_;
            meta.frame_flags = VDEC_FRAME_ZERO_COPY_DMABUF |
                               (is_p010_ ? static_cast<uint32_t>(VDEC_FRAME_10BIT) : 0u);
        }
        if (!send_frame_and_hold(frame, frame->fd, meta)) {
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
        }
    }
}

// ===========================================================================
// Android backend (XRING O1 / API 35)
// ===========================================================================
#else

namespace {

const char* codec_mime(uint32_t codec_id) {
    switch (codec_id) {
        case VDEC_CODEC_AVC:
            return "video/avc";
        case VDEC_CODEC_HEVC:
            return "video/hevc";
        case VDEC_CODEC_AV1:
            return "video/av01";
        case VDEC_CODEC_VP9:
            return "video/x-vnd.on2.vp9";
        default:
            return nullptr;
    }
}

const char* codec_component_name(uint32_t codec_id) {
    switch (codec_id) {
        case VDEC_CODEC_AVC:
            return "c2.xring.avc.decoder";
        case VDEC_CODEC_HEVC:
            return "c2.xring.hevc.decoder";
        case VDEC_CODEC_AV1:
            return "c2.xring.av1.decoder";
        case VDEC_CODEC_VP9:
            return "c2.xring.vp9.decoder";
        default:
            return nullptr;
    }
}

struct NalRange {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t start_code_size = 0;
    uint8_t type = 0;
};

std::vector<NalRange> scan_annexb_nals(const uint8_t* data, size_t len) {
    std::vector<NalRange> nals;
    if (data == nullptr || len == 0) {
        return nals;
    }
    size_t i = 0;
    while (i + 3 <= len) {
        size_t start_len = 0;
        if (i + 4 <= len && data[i] == 0 && data[i + 1] == 0 &&
            data[i + 2] == 0 && data[i + 3] == 1) {
            start_len = 4;
        } else if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            start_len = 3;
        } else {
            ++i;
            continue;
        }
        const size_t nal_start = i + start_len;
        size_t j = nal_start;
        while (j + 3 <= len) {
            if (data[j] == 0 && data[j + 1] == 0 &&
                (data[j + 2] == 1 ||
                 (j + 3 < len && data[j + 2] == 0 && data[j + 3] == 1))) {
                break;
            }
            ++j;
        }
        if (j > nal_start) {
            NalRange nr;
            nr.data = data + nal_start;
            nr.size = j - nal_start;
            nr.start_code_size = start_len;
            nr.type = data[nal_start];
            nals.push_back(nr);
        }
        i = j;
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

uint64_t query_dmabuf_size(int fd) {
    if (fd < 0) {
        return 0;
    }
    int64_t size = -1;
    const off_t end = lseek(fd, 0, SEEK_END);
    if (end > 0) {
        size = (int64_t)end;
    }
    struct stat st {};
    if (fstat(fd, &st) == 0 && st.st_size > 0 &&
        (int64_t)st.st_size > size) {
        size = (int64_t)st.st_size;
    }
    return size > 0 ? (uint64_t)size : 0;
}

std::string actual_codec_name(AMediaCodec* codec) {
    char* name = nullptr;
    if (AMediaCodec_getName(codec, &name) == AMEDIA_OK && name != nullptr) {
        std::string result(name);
        AMediaCodec_releaseName(codec, name);
        return result;
    }
    return std::string();
}

}  // namespace

bool VdecSession::backend_open(const struct u2604_vdec_open_payload& op,
                               const uint8_t* csd, uint32_t csd_len,
                               struct u2604_vdec_open_ok_payload* ok,
                               std::string* err) {
    const char* mime = codec_mime(op.codec_id);
    const char* component = codec_component_name(op.codec_id);
    if (mime == nullptr || component == nullptr) {
        *err = "unsupported codec_id";
        return false;
    }

    AMediaFormat* format = AMediaFormat_new();
    if (format == nullptr) {
        *err = "AMediaFormat_new failed";
        return false;
    }
    AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH,
                          (int32_t)op.width);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT,
                          (int32_t)op.height);
    if ((op.low_latency & VDEC_OPEN_FLAG_LOW_LATENCY) != 0) {
        AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_LOW_LATENCY, 1);
    }
    bool use_p010 = request_wants_p010(op, csd, csd_len);

    if (csd != nullptr && csd_len > 0) {
        const std::vector<NalRange> nals = scan_annexb_nals(csd, csd_len);
        std::vector<uint8_t> csd0;
        std::vector<uint8_t> csd1;
        bool found_known = false;
        if (op.codec_id == VDEC_CODEC_AVC) {
            bool got_sps = false;
            bool got_pps = false;
            for (const NalRange& nal : nals) {
                const uint8_t nal_type = nal.type & 0x1Fu;
                if (nal_type == 7 && !got_sps) {
                    append_nal(csd0, nal);
                    got_sps = true;
                    found_known = true;
                } else if (nal_type == 8 && !got_pps) {
                    append_nal(csd1, nal);
                    got_pps = true;
                    found_known = true;
                }
            }
        } else if (op.codec_id == VDEC_CODEC_HEVC) {
            for (const NalRange& nal : nals) {
                const uint8_t nal_type = (uint8_t)((nal.type >> 1) & 0x3Fu);
                if (nal_type == 32 || nal_type == 33 || nal_type == 34) {
                    append_nal(csd0, nal);
                    found_known = true;
                }
            }
        }
        if (found_known) {
            if (!csd0.empty()) {
                AMediaFormat_setBuffer(format, AMEDIAFORMAT_KEY_CSD_0,
                                       csd0.data(), csd0.size());
            }
            if (!csd1.empty()) {
                AMediaFormat_setBuffer(format, AMEDIAFORMAT_KEY_CSD_1,
                                       csd1.data(), csd1.size());
            }
        } else if (op.codec_id == VDEC_CODEC_AVC ||
                   op.codec_id == VDEC_CODEC_HEVC) {
            // Raw CSD-0 fallback: pass the blob through unchanged.
            AMediaFormat_setBuffer(format, AMEDIAFORMAT_KEY_CSD_0, csd,
                                   csd_len);
        }
    }

    media_status_t status = AMEDIA_ERROR_UNKNOWN;
    if (use_p010) {
        status = AImageReader_newWithUsage(
            (int32_t)op.width, (int32_t)op.height, AIMAGE_FORMAT_YCBCR_P010,
            (uint64_t)AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                (uint64_t)AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
            (int)VDEC_IMAGE_READER_MAX_IMAGES, &reader_);
        if (status != AMEDIA_OK || reader_ == nullptr) {
            log_line(true,
                     "fd=%d P010 AImageReader unavailable (status=%d), falling back to NV12",
                     fd_, (int)status);
            if (reader_ != nullptr) {
                AImageReader_delete(reader_);
                reader_ = nullptr;
            }
            use_p010 = false;
        }
    }
    if (!use_p010) {
        status = AImageReader_newWithUsage(
            (int32_t)op.width, (int32_t)op.height, AIMAGE_FORMAT_YUV_420_888,
            (uint64_t)AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                (uint64_t)AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
            (int)VDEC_IMAGE_READER_MAX_IMAGES, &reader_);
    }
    is_p010_ = use_p010;
    if (status != AMEDIA_OK || reader_ == nullptr) {
        *err = "AImageReader_newWithUsage failed: " +
               std::to_string((int)status);
        AMediaFormat_delete(format);
        if (reader_ != nullptr) {
            android_teardown();
        }
        return false;
    }
    status = AImageReader_getWindow(reader_, &window_);
    if (status != AMEDIA_OK || window_ == nullptr) {
        *err = "AImageReader_getWindow failed: " + std::to_string((int)status);
        AMediaFormat_delete(format);
        window_ = nullptr;
        android_teardown();
        return false;
    }

    codec_ = AMediaCodec_createCodecByName(component);
    if (codec_ == nullptr) {
        codec_ = AMediaCodec_createDecoderByType(mime);
    }
    if (codec_ == nullptr) {
        *err = std::string("cannot create decoder ") + component + " for " +
               mime;
        AMediaFormat_delete(format);
        android_teardown();
        return false;
    }
    const std::string actual = actual_codec_name(codec_);
    if (verbose_) {
        log_line(true, "fd=%d codec=%s actual=%s %ux%u", fd_, component,
                 actual.empty() ? component : actual.c_str(), op.width,
                 op.height);
    }

    // Rule 2: register async callbacks BEFORE configure.
    AMediaCodecOnAsyncNotifyCallback callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.onAsyncInputAvailable = &VdecSession::on_async_input_available;
    callbacks.onAsyncOutputAvailable = &VdecSession::on_async_output_available;
    callbacks.onAsyncFormatChanged = &VdecSession::on_async_format_changed;
    callbacks.onAsyncError = &VdecSession::on_async_error;
    status = AMediaCodec_setAsyncNotifyCallback(codec_, callbacks, this);
    if (status != AMEDIA_OK) {
        *err = "AMediaCodec_setAsyncNotifyCallback failed: " +
               std::to_string((int)status);
        AMediaFormat_delete(format);
        android_teardown();
        return false;
    }

    status = AMediaCodec_configure(codec_, format, window_, nullptr, 0);
    AMediaFormat_delete(format);
    if (status != AMEDIA_OK) {
        *err = "AMediaCodec_configure failed: " + std::to_string((int)status);
        android_teardown();
        return false;
    }

    int32_t fmt_w = (int32_t)op.width;
    int32_t fmt_h = (int32_t)op.height;
    int32_t fmt_stride = fmt_w;
    int32_t fmt_slice_h = fmt_h;
    AMediaFormat* out_fmt = AMediaCodec_getOutputFormat(codec_);
    if (out_fmt != nullptr) {
        int32_t v = 0;
        if (AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_WIDTH, &v) &&
            v > 0) {
            fmt_w = v;
        }
        if (AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_HEIGHT, &v) &&
            v > 0) {
            fmt_h = v;
        }
        if (AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_STRIDE, &v) &&
            v > 0) {
            fmt_stride = v;
        } else {
            fmt_stride = fmt_w;
        }
        if (AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &v) &&
            v > 0) {
            fmt_slice_h = v;
        } else {
            fmt_slice_h = fmt_h;
        }
        AMediaFormat_delete(out_fmt);
    }
    out_width_.store(fmt_w, std::memory_order_relaxed);
    out_height_.store(fmt_h, std::memory_order_relaxed);
    out_stride_.store(fmt_stride, std::memory_order_relaxed);
    out_slice_height_.store(fmt_slice_h, std::memory_order_relaxed);

    AImageReader_ImageListener listener;
    memset(&listener, 0, sizeof(listener));
    listener.context = this;
    listener.onImageAvailable = &VdecSession::on_image_available;
    status = AImageReader_setImageListener(reader_, &listener);
    if (status != AMEDIA_OK) {
        *err = "AImageReader_setImageListener failed: " +
               std::to_string((int)status);
        android_teardown();
        return false;
    }

    status = AMediaCodec_start(codec_);
    if (status != AMEDIA_OK) {
        *err = "AMediaCodec_start failed: " + std::to_string((int)status);
        android_teardown();
        return false;
    }
    codec_started_ = true;

    try {
        feeder_thread_ = std::thread(&VdecSession::android_feeder_loop, this);
        output_thread_ = std::thread(&VdecSession::android_output_loop, this);
    } catch (const std::exception& e) {
        *err = std::string("failed to start decoder worker threads: ") +
               e.what();
        android_teardown();
        return false;
    }

    memset(ok, 0, sizeof(*ok));
    ok->width = (uint32_t)fmt_w;
    ok->height = (uint32_t)fmt_h;
    // Guard against codecs reporting AMEDIAFORMAT_KEY_STRIDE already in bytes
    // (>= 2 * width) for P010 instead of pixels.
    uint32_t open_byte_stride = (uint32_t)fmt_stride;
    if (is_p010_ && fmt_w > 0 && open_byte_stride < (uint32_t)fmt_w * 2u) {
        open_byte_stride *= 2u;
    }
    ok->stride = open_byte_stride;
    ok->slice_height = (uint32_t)fmt_slice_h;
    ok->fourcc = is_p010_ ? VDEC_FOURCC_P010 : VDEC_FOURCC_NV12;
    ok->max_in_flight = (uint32_t)max_in_flight_;
    return true;
}

bool VdecSession::backend_submit_packet(uint64_t pts_us, uint32_t pkt_flags,
                                        const uint8_t* data, size_t len,
                                        std::string* err) {
    std::lock_guard<std::mutex> lock(mu_);
    if (stop_.load(std::memory_order_acquire) ||
        failed_.load(std::memory_order_acquire) || flush_requested_) {
        *err = "session is stopping or flushing";
        return false;
    }
    if (queued_packet_bytes_ + len > kMaxQueuedPacketBytes ||
        packet_queue_.size() >= kMockFrameQueueCapacity) {
        *err = "packet queue limit exceeded";
        return false;
    }
    Packet pkt;
    pkt.pts_us = pts_us;
    pkt.pkt_flags = pkt_flags;
    if (len > 0) {
        if (data == nullptr) {
            *err = "null packet data";
            return false;
        }
        pkt.data.assign(data, data + len);
    }
    queued_packet_bytes_ += pkt.data.size();
    packet_queue_.push_back(std::move(pkt));
    cv_.notify_all();
    return true;
}

void VdecSession::backend_drop_queued_packets_locked() {
    packet_queue_.clear();
    queued_packet_bytes_ = 0;
}

void VdecSession::backend_clear_after_flush_locked(
    std::vector<void*>* stale_images) {
    packet_queue_.clear();
    queued_packet_bytes_ = 0;
    input_queue_.clear();
    output_queue_.clear();
    input_eos_queued_ = false;
    while (!image_queue_.empty()) {
        if (stale_images != nullptr) {
            stale_images->push_back(image_queue_.front().image);
        }
        image_queue_.pop_front();
    }
}

bool VdecSession::backend_do_flush_codec(std::string* err) {
    return android_flush_codec(err);
}

bool VdecSession::android_flush_codec(std::string* err) {
    // In asynchronous mode AMediaCodec_flush() requires AMediaCodec_start()
    // afterwards to resume input buffer callbacks (NDK documentation).
    media_status_t status = AMediaCodec_flush(codec_);
    if (status != AMEDIA_OK) {
        *err = "AMediaCodec_flush failed: " + std::to_string((int)status);
        return false;
    }
    status = AMediaCodec_start(codec_);
    if (status != AMEDIA_OK) {
        *err = "AMediaCodec_start after flush failed: " +
               std::to_string((int)status);
        return false;
    }
    return true;
}

void VdecSession::release_backend_handle(void* handle) {
    AImage* image = static_cast<AImage*>(handle);
    if (image != nullptr) {
        AImage_delete(image);
    }
}

void VdecSession::delete_stale_image(void* handle) {
    AImage* image = static_cast<AImage*>(handle);
    if (image != nullptr) {
        AImage_delete(image);
    }
}

void VdecSession::on_async_input_available(AMediaCodec* /*codec*/,
                                           void* userdata, int32_t index) {
    VdecSession* self = static_cast<VdecSession*>(userdata);
    if (self == nullptr || index < 0) {
        return;
    }
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(self->mu_);
        if (self->stop_.load(std::memory_order_acquire) ||
            self->failed_.load(std::memory_order_acquire) ||
            self->flush_requested_) {
            return;
        }
        if (self->input_queue_.size() >= kInputQueueCapacity) {
            overflow = true;
        } else {
            self->input_queue_.push_back(index);
        }
    }
    if (overflow) {
        self->set_async_error("input buffer queue overflow");
        return;
    }
    self->cv_.notify_all();
}

void VdecSession::on_async_output_available(AMediaCodec* /*codec*/,
                                            void* userdata, int32_t index,
                                            AMediaCodecBufferInfo* info) {
    VdecSession* self = static_cast<VdecSession*>(userdata);
    if (self == nullptr || index < 0 || info == nullptr) {
        if (self != nullptr) {
            self->set_async_error("invalid async output callback");
        }
        return;
    }
    bool overflow = false;
    {
        std::lock_guard<std::mutex> lock(self->mu_);
        if (self->stop_.load(std::memory_order_acquire) ||
            self->failed_.load(std::memory_order_acquire) ||
            self->flush_requested_) {
            return;
        }
        if (self->output_queue_.size() >= kOutputQueueCapacity) {
            overflow = true;
        } else {
            CodecOutputItem item;
            item.index = index;
            item.info = *info;
            self->output_queue_.push_back(item);
        }
    }
    if (overflow) {
        self->set_async_error("output buffer queue overflow");
        return;
    }
    self->cv_.notify_all();
}

void VdecSession::on_async_format_changed(AMediaCodec* /*codec*/,
                                          void* userdata,
                                          AMediaFormat* format) {
    VdecSession* self = static_cast<VdecSession*>(userdata);
    if (self == nullptr || format == nullptr) {
        return;
    }
    int32_t value = 0;
    if (AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &value) &&
        value > 0) {
        self->out_width_.store(value, std::memory_order_relaxed);
    }
    if (AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &value) &&
        value > 0) {
        self->out_height_.store(value, std::memory_order_relaxed);
    }
    int32_t stride = 0;
    if (AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_STRIDE, &stride) &&
        stride > 0) {
        self->out_stride_.store(stride, std::memory_order_relaxed);
    } else {
        const int32_t w = self->out_width_.load(std::memory_order_relaxed);
        if (w > 0) {
            self->out_stride_.store(w, std::memory_order_relaxed);
        }
    }
    int32_t slice_h = 0;
    if (AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_SLICE_HEIGHT,
                              &slice_h) &&
        slice_h > 0) {
        self->out_slice_height_.store(slice_h, std::memory_order_relaxed);
    } else {
        const int32_t h = self->out_height_.load(std::memory_order_relaxed);
        if (h > 0) {
            self->out_slice_height_.store(h, std::memory_order_relaxed);
        }
    }
}

void VdecSession::on_async_error(AMediaCodec* /*codec*/, void* userdata,
                                 media_status_t error, int32_t action_code,
                                 const char* detail) {
    VdecSession* self = static_cast<VdecSession*>(userdata);
    if (self == nullptr) {
        return;
    }
    std::string msg = "MediaCodec async error=" +
                      std::to_string((int)error) +
                      " action=" + std::to_string(action_code);
    if (detail != nullptr) {
        msg += " detail=";
        msg += detail;
    }
    self->set_async_error(msg);
}

void VdecSession::on_image_available(void* context, AImageReader* reader) {
    VdecSession* self = static_cast<VdecSession*>(context);
    if (self == nullptr || reader == nullptr) {
        return;
    }
    for (;;) {
        AImage* image = nullptr;
        const media_status_t acq = AImageReader_acquireNextImage(reader, &image);
        if (acq == AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE ||
            acq == AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED) {
            break;
        }
        if (acq != AMEDIA_OK || image == nullptr) {
            self->set_async_error("AImageReader_acquireNextImage failed: " +
                                  std::to_string((int)acq));
            break;
        }

        if (self->stop_.load(std::memory_order_acquire) ||
            self->failed_.load(std::memory_order_acquire)) {
            AImage_delete(image);
            break;
        }
        bool flushing = false;
        {
            std::lock_guard<std::mutex> lock(self->mu_);
            flushing = self->flush_requested_;
        }
        if (flushing) {
            // Drop images produced while a flush is being coordinated.
            AImage_delete(image);
            continue;
        }

        AHardwareBuffer* ahb = nullptr;
        const media_status_t hb_status =
            AImage_getHardwareBuffer(image, &ahb);
        if (hb_status != AMEDIA_OK || ahb == nullptr) {
            AImage_delete(image);
            self->set_async_error("AImage_getHardwareBuffer failed: " +
                                  std::to_string((int)hb_status));
            break;
        }
        AHardwareBuffer_Desc desc;
        memset(&desc, 0, sizeof(desc));
        AHardwareBuffer_describe(ahb, &desc);

        int dmabuf_fd = -1;
        if (AHardwareBuffer_getNativeHandle != nullptr) {
            const NativeHandleCompat* handle =
                AHardwareBuffer_getNativeHandle(ahb);
            if (handle != nullptr && handle->numFds > 0) {
                dmabuf_fd = handle->data[0];
            }
        }
        if (dmabuf_fd < 0) {
            AImage_delete(image);
            self->set_async_error("hardware buffer has no DMA-BUF fd");
            break;
        }

        const uint32_t width =
            desc.width > 0 ? (uint32_t)desc.width
                           : (uint32_t)self->out_width_.load(
                                 std::memory_order_relaxed);
        const uint32_t height =
            desc.height > 0 ? (uint32_t)desc.height
                            : (uint32_t)self->out_height_.load(
                                  std::memory_order_relaxed);
        const uint32_t bpp = self->is_p010_ ? 2u : 1u;
        uint32_t stride = 0;
        if (desc.stride > 0) {
            // AHardwareBuffer_Desc.stride is always in pixels.
            stride = (uint32_t)desc.stride * bpp;
        } else {
            const uint32_t fmt_s =
                (uint32_t)self->out_stride_.load(std::memory_order_relaxed);
            if (fmt_s > 0) {
                stride = (self->is_p010_ && fmt_s < width * 2u) ? (fmt_s * 2u)
                                                                : fmt_s;
            } else {
                stride = width * bpp;
            }
        }
        uint32_t slice_height = height;
        if (slice_height == 0) {
            slice_height = (uint32_t)self->out_slice_height_.load(
                std::memory_order_relaxed);
        }
        if (width == 0 || height == 0 || stride == 0 || slice_height == 0) {
            AImage_delete(image);
            self->set_async_error("hardware buffer has invalid dimensions");
            break;
        }
        const uint64_t uv_offset64 = (uint64_t)stride * slice_height;
        if (uv_offset64 > (uint64_t)UINT32_MAX) {
            AImage_delete(image);
            self->set_async_error("hardware buffer offset overflow");
            break;
        }
        uint64_t dmabuf_size = query_dmabuf_size(dmabuf_fd);
        const uint64_t uv_height = ((uint64_t)slice_height + 1u) / 2u;
        const uint64_t computed_size =
            uv_offset64 + (uint64_t)stride * uv_height;
        if (dmabuf_size == 0) {
            dmabuf_size = computed_size;
        }
        if (dmabuf_size == 0 || uv_offset64 >= dmabuf_size) {
            AImage_delete(image);
            self->set_async_error("hardware buffer size/offset invalid");
            break;
        }

        ImageItem item;
        item.image = image;
        item.fd = dmabuf_fd;
        item.width = width;
        item.height = height;
        item.stride = stride;
        item.slice_height = slice_height;
        item.y_offset = 0;
        item.uv_offset = (uint32_t)uv_offset64;
        item.dmabuf_size = dmabuf_size;

        bool overflow = false;
        bool discard = false;
        {
            std::lock_guard<std::mutex> lock(self->mu_);
            if (self->stop_.load(std::memory_order_acquire) ||
                self->failed_.load(std::memory_order_acquire)) {
                discard = true;
            } else if (self->flush_requested_) {
                discard = true;
            } else if (self->image_queue_.size() >= kImageQueueCapacity) {
                overflow = true;
            } else {
                self->image_queue_.push_back(item);
            }
        }
        if (discard) {
            AImage_delete(image);
            if (self->stop_.load(std::memory_order_acquire) ||
                self->failed_.load(std::memory_order_acquire)) {
                break;
            }
            continue;
        }
        if (overflow) {
            AImage_delete(image);
            self->set_async_error("image queue overflow");
            break;
        }
        self->cv_.notify_all();
    }
}

void VdecSession::android_feeder_loop() {
    bool have_packet = false;
    Packet cur;
    size_t cur_offset = 0;

    for (;;) {
        int32_t input_index = -1;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this, have_packet] {
                return stop_.load(std::memory_order_acquire) ||
                       failed_.load(std::memory_order_acquire) ||
                       flush_requested_ ||
                       (!packet_queue_.empty() && !input_eos_queued_ &&
                        !input_queue_.empty()) ||
                       (have_packet && !input_queue_.empty());
            });
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
            if (flush_requested_) {
                have_packet = false;
                cur = Packet();
                cur_offset = 0;
                feeder_paused_ = true;
                cv_.notify_all();
                while (flush_requested_ &&
                       !stop_.load(std::memory_order_acquire) &&
                       !failed_.load(std::memory_order_acquire)) {
                    if (flush_phase_ == 2 && !flush_codec_done_) {
                        lock.unlock();
                        std::string ferr;
                        const bool ok = backend_do_flush_codec(&ferr);
                        lock.lock();
                        if (!ok && !failed_.load(std::memory_order_acquire)) {
                            failed_.store(true, std::memory_order_release);
                            error_msg_ = ferr.empty() ? "flush failed" : ferr;
                        }
                        flush_codec_done_ = true;
                        cv_.notify_all();
                    } else {
                        cv_.wait(lock, [this] {
                            return stop_.load(std::memory_order_acquire) ||
                                   failed_.load(std::memory_order_acquire) ||
                                   !flush_requested_ ||
                                   (flush_phase_ == 2 && !flush_codec_done_);
                        });
                    }
                }
                feeder_paused_ = false;
                cv_.notify_all();
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
                continue;
            }

            if (!have_packet) {
                cur = std::move(packet_queue_.front());
                packet_queue_.pop_front();
                if (queued_packet_bytes_ >= cur.data.size()) {
                    queued_packet_bytes_ -= cur.data.size();
                } else {
                    queued_packet_bytes_ = 0;
                }
                cur_offset = 0;
                have_packet = true;
            }

            // Empty non-EOS packets carry no bitstream and consume no input
            // buffer index.
            if ((cur.pkt_flags & VDEC_PKT_EOS) == 0 && cur.data.empty()) {
                have_packet = false;
                continue;
            }

            if (input_queue_.empty()) {
                cv_.wait(lock, [this] {
                    return stop_.load(std::memory_order_acquire) ||
                           failed_.load(std::memory_order_acquire) ||
                           flush_requested_ || !input_queue_.empty();
                });
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
                if (flush_requested_) {
                    have_packet = false;
                    cur = Packet();
                    cur_offset = 0;
                    continue;
                }
            }
            input_index = input_queue_.front();
            input_queue_.pop_front();
        }

        if ((cur.pkt_flags & VDEC_PKT_EOS) != 0) {
            const media_status_t qst = AMediaCodec_queueInputBuffer(
                codec_, (size_t)input_index, 0, 0, cur.pts_us,
                AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
            if (qst != AMEDIA_OK) {
                fail_session(VDEC_ERR_CODEC,
                             "queueInputBuffer(EOS) failed: " +
                                 std::to_string((int)qst));
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                input_eos_queued_ = true;
                have_packet = false;
            }
            continue;
        }

        size_t capacity = 0;
        uint8_t* buffer =
            AMediaCodec_getInputBuffer(codec_, (size_t)input_index, &capacity);
        if (buffer == nullptr || capacity == 0) {
            fail_session(VDEC_ERR_CODEC,
                         "AMediaCodec_getInputBuffer returned null/empty");
            return;
        }
        const size_t remaining = cur.data.size() - cur_offset;
        const size_t chunk = remaining < capacity ? remaining : capacity;
        memcpy(buffer, cur.data.data() + cur_offset, chunk);
        uint32_t flags = 0;
        if (cur_offset == 0) {
            if ((cur.pkt_flags & VDEC_PKT_KEYFRAME) != 0) {
                flags |= AMEDIACODEC_BUFFER_FLAG_KEY_FRAME;
            }
            if ((cur.pkt_flags & VDEC_PKT_CONFIG) != 0) {
                flags |= AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
            }
        }
        const bool last = (cur_offset + chunk >= cur.data.size());
        if (!last) {
            flags |= AMEDIACODEC_BUFFER_FLAG_PARTIAL_FRAME;
        }
        const media_status_t qst = AMediaCodec_queueInputBuffer(
            codec_, (size_t)input_index, 0, chunk, cur.pts_us, flags);
        if (qst != AMEDIA_OK) {
            fail_session(VDEC_ERR_CODEC,
                         "AMediaCodec_queueInputBuffer failed: " +
                             std::to_string((int)qst));
            return;
        }
        cur_offset += chunk;
        if (last) {
            std::lock_guard<std::mutex> lock(mu_);
            have_packet = false;
            cur = Packet();
            cur_offset = 0;
        }
    }
}

void VdecSession::android_output_loop() {
    for (;;) {
        CodecOutputItem item;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] {
                return stop_.load(std::memory_order_acquire) ||
                       failed_.load(std::memory_order_acquire) ||
                       flush_requested_ || !output_queue_.empty();
            });
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
            if (flush_requested_) {
                output_paused_ = true;
                cv_.notify_all();
                cv_.wait(lock, [this] {
                    return stop_.load(std::memory_order_acquire) ||
                           failed_.load(std::memory_order_acquire) ||
                           !flush_requested_;
                });
                output_paused_ = false;
                cv_.notify_all();
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
                continue;
            }
            item = output_queue_.front();
            output_queue_.pop_front();
        }

        const bool is_eos =
            (item.info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        const bool is_config =
            (item.info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) != 0;
        const bool eos_only = is_eos && item.info.size == 0;

        if (eos_only || is_config) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire) ||
                    flush_requested_) {
                    continue;
                }
            }
            const media_status_t st = AMediaCodec_releaseOutputBuffer(
                codec_, (size_t)item.index, false);
            if (st != AMEDIA_OK) {
                fail_session(VDEC_ERR_CODEC,
                             "releaseOutputBuffer(render=false) failed: " +
                                 std::to_string((int)st));
                return;
            }
            if (is_eos) {
                if (!send_eos_message()) {
                    if (stop_.load(std::memory_order_acquire) ||
                        failed_.load(std::memory_order_acquire)) {
                        return;
                    }
                }
            }
            continue;
        }

        // Backpressure: wait for a free lease slot BEFORE asking MediaCodec to
        // render into the AImageReader surface.  This guarantees the
        // maxImages=10 ImageReader never overflows even if the client stalls.
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (!wait_for_in_flight_slot_locked(lock)) {
                continue;
            }
        }

        media_status_t st = AMediaCodec_releaseOutputBuffer(
            codec_, (size_t)item.index, true);
        if (st != AMEDIA_OK) {
            fail_session(VDEC_ERR_CODEC,
                         "releaseOutputBuffer(render=true) failed: " +
                             std::to_string((int)st));
            return;
        }

        ImageItem image;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] {
                return stop_.load(std::memory_order_acquire) ||
                       failed_.load(std::memory_order_acquire) ||
                       flush_requested_ || !image_queue_.empty();
            });
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
            if (flush_requested_) {
                // Image may arrive later and be drained by the flush path.
                continue;
            }
            image = image_queue_.front();
            image_queue_.pop_front();
        }

        FrameMeta meta;
        meta.pts_us = item.info.presentationTimeUs >= 0
                          ? (uint64_t)item.info.presentationTimeUs
                          : 0;
        meta.width = image.width;
        meta.height = image.height;
        meta.stride = image.stride;
        meta.slice_height = image.slice_height;
        meta.y_offset = image.y_offset;
        meta.uv_offset = image.uv_offset;
        meta.dmabuf_size = image.dmabuf_size;
        meta.frame_flags = VDEC_FRAME_ZERO_COPY_DMABUF |
                           (is_p010_ ? static_cast<uint32_t>(VDEC_FRAME_10BIT) : 0u);

        if (!send_frame_and_hold(image.image, image.fd, meta)) {
            if (stop_.load(std::memory_order_acquire) ||
                failed_.load(std::memory_order_acquire)) {
                return;
            }
            continue;
        }

        if (is_eos) {
            if (!send_eos_message()) {
                if (stop_.load(std::memory_order_acquire) ||
                    failed_.load(std::memory_order_acquire)) {
                    return;
                }
            }
        }
    }
}

void VdecSession::android_teardown() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
    if (feeder_thread_.joinable()) {
        feeder_thread_.join();
    }
    if (output_thread_.joinable()) {
        output_thread_.join();
    }
    if (codec_ != nullptr) {
        AMediaCodecOnAsyncNotifyCallback empty_cb;
        memset(&empty_cb, 0, sizeof(empty_cb));
        (void)AMediaCodec_setAsyncNotifyCallback(codec_, empty_cb, nullptr);
        if (codec_started_) {
            (void)AMediaCodec_stop(codec_);
            codec_started_ = false;
        }
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
    }
    if (reader_ != nullptr) {
        (void)AImageReader_setImageListener(reader_, nullptr);
    }
    // Release all held leases and any queued images before deleting reader.
    release_all_held();
    std::deque<ImageItem> images;
    std::deque<Packet> packets;
    {
        std::lock_guard<std::mutex> lock(mu_);
        images.swap(image_queue_);
        packets.swap(packet_queue_);
        queued_packet_bytes_ = 0;
        input_queue_.clear();
        output_queue_.clear();
    }
    for (ImageItem& item : images) {
        if (item.image != nullptr) {
            AImage_delete(item.image);
            item.image = nullptr;
        }
    }
    (void)packets;
    if (reader_ != nullptr) {
        AImageReader_delete(reader_);
        reader_ = nullptr;
    }
    window_ = nullptr;
}

void VdecSession::backend_teardown() {
    android_teardown();
}

#endif  // U2604_VDEC_MOCK_BACKEND

// ---------------------------------------------------------------------------
// CLI and daemon main loop
// ---------------------------------------------------------------------------

struct DaemonOptions {
    std::string socket_path;
    std::string pidfile_path;
    std::vector<uid_t> allowed_uids;
    size_t max_sessions = 4;
    mode_t socket_mode = 0666;
    bool verbose = false;
    bool mock_backend = (U2604_VDEC_MOCK_BACKEND != 0);
#ifdef __ANDROID__
    bool isolate = true;
#else
    bool isolate = false;
#endif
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
        "u2604-vdecd - T74 Phase 1 zero-copy DMA-BUF video decode daemon\n"
        "Usage:\n"
        "  u2604-vdecd --socket PATH [--max-sessions N]\n"
        "              [--allow-uid UID[,UID...]] [--pidfile PATH]\n"
        "              [--socket-mode OCTAL] [--world-rw] [--mock-backend]\n"
        "              [--isolate 0|1] [--worker-fd FD] [--verbose]\n"
        "Defaults:\n"
        "  --max-sessions 4\n"
        "  --allow-uid 0,1000\n"
        "  --socket-mode 0666\n"
#ifdef __ANDROID__
        "  --isolate 1\n");
#else
        "  --isolate 0\n");
#endif
}

bool parse_u64(const std::string& text, uint64_t max_value, uint64_t* out) {
    if (text.empty() || out == nullptr) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = strtoull(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0') {
        return false;
    }
    if (value > max_value) {
        return false;
    }
    *out = (uint64_t)value;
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
        if (!parse_u64(token, (uint64_t)UINT32_MAX, &value)) {
            return false;
        }
        out->push_back((uid_t)value);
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
    if (errno != 0 || end == text.c_str() || *end != '\0' ||
        value > 0777ul) {
        return false;
    }
    *out = (mode_t)value;
    return true;
}

bool parse_cli(int argc, char* argv[], DaemonOptions* opts,
               std::string* error) {
    opts->allowed_uids = {0, 1000};
#ifdef __ANDROID__
    opts->isolate = true;
#else
    opts->isolate = false;
#endif
    opts->have_worker_fd = false;
    opts->worker_fd = -1;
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
            opts->max_sessions = (size_t)parsed;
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
            if (!need_value(&value)) {
                return false;
            }
            if (!parse_octal_mode(value, &opts->socket_mode)) {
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
            if (!parse_u64(value, (uint64_t)INT_MAX, &parsed)) {
                *error = "invalid --worker-fd value";
                return false;
            }
            opts->worker_fd = (int)parsed;
            opts->have_worker_fd = true;
        } else if (arg == "--mock-backend") {
#if U2604_VDEC_MOCK_BACKEND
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
    if (!opts->have_worker_fd &&
        (!opts->have_socket || opts->socket_path.empty())) {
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
    const int fd = (int)g_worker_cfd;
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
    const int n = snprintf(buf, sizeof(buf), "%ld\n", (long)pid);
    if (n <= 0) {
        close(fd);
        *err = "pidfile formatting failed";
        return false;
    }
    size_t written = 0;
    while (written < (size_t)n) {
        const ssize_t w = write(fd, buf + written, (size_t)n - written);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            *err = "write pidfile failed: " + std::string(std::strerror(errno));
            close(fd);
            return false;
        }
        written += (size_t)w;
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
    auto start_tp = reinterpret_cast<void (*)()>(
        dlsym(bh, "ABinderProcess_startThreadPool"));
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
    std::unordered_map<int, std::shared_ptr<VdecSession>> active;
    bool stopping = false;
};

void send_reject_and_close(int cfd, uint32_t code, const char* message) {
    struct u2604_vdec_error_payload ep;
    memset(&ep, 0, sizeof(ep));
    ep.err_code = code;
    if (message != nullptr) {
        (void)snprintf(ep.message, sizeof(ep.message), "%s", message);
    }
    char errbuf[128] = {0};
    (void)vdec_send_msg(cfd, VDEC_MSG_ERROR, &ep, (uint32_t)sizeof(ep), -1, 0,
                        errbuf, sizeof(errbuf));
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
        log_line(true, "reaped worker pid=%d exit=%d", (int)pid,
                 WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        log_line(true, "reaped worker pid=%d signal=%d", (int)pid,
                 WTERMSIG(status));
    } else {
        log_line(true, "reaped worker pid=%d status=0x%x", (int)pid,
                 (unsigned)status);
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
        break; /* ECHILD or other error */
    }
}

pid_t spawn_isolated_worker(int cfd, const DaemonOptions& opts) {
    constexpr int kWorkerClientFd = 3;
    const std::string fd_str = std::to_string(kWorkerClientFd);
    std::vector<std::string> args;
    args.push_back(g_argv0.empty() ? std::string("u2604-vdecd") : g_argv0);
    args.push_back("--worker-fd");
    args.push_back(fd_str);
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
        /* Child: move client socket to fd 3 (clearing FD_CLOEXEC) and close
         * every fd >= 4 so the worker inherits strictly stdio + cfd regardless
         * of caller-leaked non-CLOEXEC fds.  Parent is single-threaded here. */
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
        cr_rc = syscall(SYS_close_range, (unsigned int)(kWorkerClientFd + 1),
                        ~0U, 0U);
#endif
        if (cr_rc != 0) {
            long max_fd = sysconf(_SC_OPEN_MAX);
            if (max_fd < 256 || max_fd > 65536) {
                max_fd = 4096;
            }
            for (int fd = kWorkerClientFd + 1; fd < (int)max_fd; ++fd) {
                (void)close(fd);
            }
        }
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGCHLD, SIG_DFL);
        (void)execv("/proc/self/exe", argv.data());
        const char* fallback =
            g_argv0.empty() ? "u2604-vdecd" : g_argv0.c_str();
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
                     (unsigned)cred.uid, (int)cred.pid);
            send_reject_and_close(cfd, VDEC_ERR_UNAUTHORIZED,
                                  "peer uid is not allowed");
            continue;
        }

        /* Reap just-exited workers before enforcing max_sessions so a stale
         * zombie never causes a false VDEC_ERR_BUSY rejection. */
        reap_workers(workers, opts.verbose);
        if (workers->size() >= opts.max_sessions) {
            log_line(opts.verbose,
                     "rejecting peer uid=%u: max sessions (%zu) reached",
                     (unsigned)cred.uid, opts.max_sessions);
            send_reject_and_close(cfd, VDEC_ERR_BUSY,
                                  "max sessions reached");
            continue;
        }

        const pid_t pid = spawn_isolated_worker(cfd, opts);
        if (pid < 0) {
            send_reject_and_close(cfd, VDEC_ERR_INTERNAL,
                                  "failed to start worker process");
            continue;
        }
        close(cfd);
        workers->push_back(pid);
        log_line(opts.verbose,
                 "spawned worker pid=%d uid=%u active=%zu",
                 (int)pid, (unsigned)cred.uid, workers->size());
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
    g_worker_cfd = (sig_atomic_t)cfd;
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
    log_line(opts.verbose, "worker start fd=%d uid=%u", cfd, (unsigned)uid);
    {
        VdecSession session(cfd, uid, opts.verbose);
        session.run();
    }
    log_line(opts.verbose, "worker exit fd=%d stop=%d", cfd,
             (int)g_worker_stop);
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
                     (unsigned)cred.uid, (int)cred.pid);
            send_reject_and_close(cfd, VDEC_ERR_UNAUTHORIZED,
                                  "peer uid is not allowed");
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(state->clients_mu);
            if (state->stopping ||
                state->active.size() >= opts.max_sessions) {
                log_line(opts.verbose,
                         "rejecting peer uid=%u: max sessions (%zu) reached",
                         (unsigned)cred.uid, opts.max_sessions);
                send_reject_and_close(cfd, VDEC_ERR_BUSY,
                                      "max sessions reached");
                continue;
            }
            std::shared_ptr<VdecSession> session =
                std::make_shared<VdecSession>(cfd, cred.uid, opts.verbose);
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
                send_reject_and_close(cfd, VDEC_ERR_INTERNAL,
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
            std::fprintf(stderr, "error: socket path exists and is not a "
                                 "socket: %s\n",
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
             opts.socket_path.c_str(), (unsigned)opts.socket_mode,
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
        std::vector<std::shared_ptr<VdecSession>> sessions;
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
    g_argv0 = (argc > 0 && argv[0] != nullptr) ? argv[0] : "u2604-vdecd";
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
