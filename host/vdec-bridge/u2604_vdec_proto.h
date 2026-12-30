/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_vdec_proto.h - T74 Phase 1 zero-copy DMA-BUF video decode bridge
 * wire protocol (shared by the Android host daemon and Linux container client).
 *
 * Transport: AF_UNIX SOCK_STREAM, framed with a fixed 16-byte little-endian
 * header followed by payload_len bytes.  FRAME messages additionally carry
 * exactly one DMA-BUF file descriptor via SCM_RIGHTS attached to the header.
 * SOCK_STREAM is used deliberately: compressed 4K keyframes can exceed the
 * 64 KiB SOCK_SEQPACKET message limit, and the framing helpers below handle
 * arbitrary partial reads/writes across stream chunks.
 *
 * Wire ABI: little-endian, same as x86_64 and AArch64 Linux/Android.
 */

#ifndef U2604_VDEC_PROTO_H
#define U2604_VDEC_PROTO_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Protocol constants                                                        */
/* ------------------------------------------------------------------------- */

/* "VDEC" in memory on little-endian hosts: 0x56 0x44 0x45 0x43 -> 0x43454456 */
#define VDEC_PROTO_MAGIC 0x43454456u
#define VDEC_PROTO_VERSION 1u

#define VDEC_MSG_HDR_SIZE 16u

/* Maximum compressed bitstream bytes in one PACKET (16 MiB). */
#define VDEC_MAX_PACKET_BYTES (16u * 1024u * 1024u)
/* Maximum inline Annex-B CSD bytes in OPEN (1 MiB). */
#define VDEC_MAX_OPEN_CSD_BYTES (1u * 1024u * 1024u)
/* Maximum payload_len accepted by the framing helpers. */
#define VDEC_MAX_PAYLOAD_BYTES (VDEC_MAX_PACKET_BYTES + 16u)

/* Backpressure and AImageReader sizing (Phase 0 proven values). */
#define VDEC_MAX_IN_FLIGHT 6u
#define VDEC_IMAGE_READER_MAX_IMAGES 10u

/* "NV12" fourcc in little-endian memory order. */
#define VDEC_FOURCC(a, b, c, d)                                           \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) |             \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))
#define VDEC_FOURCC_NV12 VDEC_FOURCC('N', 'V', '1', '2')
#define VDEC_FOURCC_P010 VDEC_FOURCC('P', '0', '1', '0')

/* ------------------------------------------------------------------------- */
/* Enumerations                                                              */
/* ------------------------------------------------------------------------- */

enum u2604_vdec_msg_type {
    VDEC_MSG_OPEN = 1,          /* client -> host */
    VDEC_MSG_OPEN_OK = 2,       /* host -> client */
    VDEC_MSG_PACKET = 3,        /* client -> host */
    VDEC_MSG_FRAME = 4,         /* host -> client + 1 SCM_RIGHTS fd */
    VDEC_MSG_RELEASE_FRAME = 5, /* client -> host */
    VDEC_MSG_FLUSH = 6,         /* client -> host */
    VDEC_MSG_FLUSH_OK = 7,      /* host -> client */
    VDEC_MSG_EOS = 8,           /* host -> client */
    VDEC_MSG_ERROR = 9          /* host -> client */
};

enum u2604_vdec_codec_id {
    VDEC_CODEC_AVC = 1,
    VDEC_CODEC_HEVC = 2,
    VDEC_CODEC_AV1 = 3,
    VDEC_CODEC_VP9 = 4
};

enum u2604_vdec_open_flags {
    VDEC_OPEN_FLAG_LOW_LATENCY = 1u << 0,
    VDEC_OPEN_FLAG_10BIT = 1u << 1
};

enum u2604_vdec_packet_flags {
    VDEC_PKT_KEYFRAME = 1u << 0,
    VDEC_PKT_CONFIG = 1u << 1,
    VDEC_PKT_EOS = 1u << 2
};

enum u2604_vdec_frame_flags {
    VDEC_FRAME_EOS = 1u << 0,
    VDEC_FRAME_ZERO_COPY_DMABUF = 1u << 1,
    VDEC_FRAME_10BIT = 1u << 2
};

enum u2604_vdec_err_code {
    VDEC_ERR_OK = 0,
    VDEC_ERR_BAD_REQUEST = 1,
    VDEC_ERR_UNAUTHORIZED = 2,
    VDEC_ERR_NO_MEMORY = 3,
    VDEC_ERR_UNSUPPORTED = 4,
    VDEC_ERR_CODEC = 5,
    VDEC_ERR_TOO_LARGE = 6,
    VDEC_ERR_BUSY = 7,
    VDEC_ERR_INTERNAL = 8,
    VDEC_ERR_TIMEOUT = 9,
    VDEC_ERR_NOT_OPEN = 10,
    VDEC_ERR_PROTOCOL = 11
};

/* ------------------------------------------------------------------------- */
/* Wire structures                                                           */
/* ------------------------------------------------------------------------- */

struct u2604_vdec_msg_hdr {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t payload_len;
    uint32_t flags;
};

/*
 * OPEN payload, followed by csd_len bytes of inline Annex-B CSD.
 * For AVC the blob should contain SPS (type 7) and PPS (type 8) NAL units
 * separated by Annex-B start codes; for HEVC it should contain VPS/SPS/PPS
 * (types 32/33/34).  The daemon splits these into MediaFormat csd-0/csd-1.
 * For AV1/VP9 csd_len is normally 0.
 */
struct u2604_vdec_open_payload {
    uint32_t codec_id;
    uint32_t width;
    uint32_t height;
    uint32_t low_latency;
    uint32_t csd_len;
};

struct u2604_vdec_open_ok_payload {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t slice_height;
    uint32_t fourcc; /* VDEC_FOURCC_NV12 */
    uint32_t max_in_flight;
};

/* Followed by (payload_len - 16) compressed bitstream bytes. */
struct u2604_vdec_packet_payload {
    uint64_t pts_us;
    uint32_t pkt_flags;
    uint32_t reserved;
};

/* Host -> client with one DMA-BUF fd via SCM_RIGHTS. */
struct u2604_vdec_frame_payload {
    uint64_t frame_id;
    int64_t pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t slice_height;
    uint32_t y_offset;
    uint32_t uv_offset;
    uint64_t dmabuf_size;
    uint32_t frame_flags;
    uint32_t reserved;
};

struct u2604_vdec_release_frame_payload {
    uint64_t frame_id;
};

struct u2604_vdec_flush_payload {
    uint64_t flush_id;
};

/* Optional EOS statistics; client accepts an empty or full payload. */
struct u2604_vdec_eos_payload {
    uint64_t frames_sent;
    uint64_t frames_released;
};

struct u2604_vdec_error_payload {
    uint32_t err_code;
    uint32_t reserved;
    char message[120]; /* NUL-terminated short ASCII message */
};

#if defined(__cplusplus)
#define VDEC_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define VDEC_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#define VDEC_STATIC_ASSERT(cond, msg)
#endif

VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_msg_hdr) == VDEC_MSG_HDR_SIZE,
                   "u2604_vdec_msg_hdr must be 16 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_open_payload) == 20,
                   "u2604_vdec_open_payload must be 20 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_open_ok_payload) == 24,
                   "u2604_vdec_open_ok_payload must be 24 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_packet_payload) == 16,
                   "u2604_vdec_packet_payload must be 16 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_frame_payload) == 56,
                   "u2604_vdec_frame_payload must be 56 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_release_frame_payload) == 8,
                   "u2604_vdec_release_frame_payload must be 8 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_flush_payload) == 8,
                   "u2604_vdec_flush_payload must be 8 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_eos_payload) == 16,
                   "u2604_vdec_eos_payload must be 16 bytes");
VDEC_STATIC_ASSERT(sizeof(struct u2604_vdec_error_payload) == 128,
                   "u2604_vdec_error_payload must be 128 bytes");

/* ------------------------------------------------------------------------- */
/* Framing helpers                                                           */
/* ------------------------------------------------------------------------- */

static inline int vdec_set_error(char* errbuf, size_t errcap, int ret,
                                 const char* msg) {
    if (errbuf != NULL && errcap > 0) {
        if (msg == NULL) {
            msg = "unknown error";
        }
        (void)snprintf(errbuf, errcap, "%s", msg);
    }
    return ret;
}

static inline void vdec_close_fd(int* fd) {
    if (fd != NULL && *fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

static inline int vdec_parse_cmsgs(struct msghdr* msg, int* fd_io, int* got_fd,
                                   char* errbuf, size_t errcap) {
    if (msg == NULL || fd_io == NULL) {
        return -EINVAL;
    }
    if ((msg->msg_flags & MSG_CTRUNC) != 0) {
        return vdec_set_error(errbuf, errcap, -EPROTO,
                              "SCM_RIGHTS control data truncated");
    }
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(msg); cmsg != NULL;
         cmsg = CMSG_NXTHDR(msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        if (cmsg->cmsg_len < CMSG_LEN(sizeof(int))) {
            return vdec_set_error(errbuf, errcap, -EPROTO,
                                  "malformed SCM_RIGHTS control message");
        }
        const size_t data_len =
            (size_t)(cmsg->cmsg_len - CMSG_LEN(0));
        if (data_len < sizeof(int) || (data_len % sizeof(int)) != 0) {
            return vdec_set_error(errbuf, errcap, -EPROTO,
                                  "malformed SCM_RIGHTS fd count");
        }
        const size_t nfds = data_len / sizeof(int);
        const unsigned char* data =
            (const unsigned char*)CMSG_DATA(cmsg);
        for (size_t i = 0; i < nfds; ++i) {
            int fd = -1;
            memcpy(&fd, data + i * sizeof(int), sizeof(int));
            if (fd < 0) {
                continue;
            }
            if (*fd_io < 0) {
                *fd_io = fd;
                if (got_fd != NULL) {
                    *got_fd = 1;
                }
            } else {
                /* More than one fd in a single message is a protocol error. */
                (void)close(fd);
                return vdec_set_error(
                    errbuf, errcap, -EPROTO,
                    "multiple SCM_RIGHTS fds received in one message");
            }
        }
    }
    return 0;
}

/*
 * Read exactly len bytes.  Any SCM_RIGHTS fd encountered is stored in *fd_io
 * (which starts at -1).  On failure the caller is responsible for closing a
 * fd left in *fd_io via vdec_close_fd().  at_message_start selects whether
 * EOF before any byte is reported as -ECONNRESET (clean disconnect) or
 * -EPROTO (truncated frame).
 */
static inline int vdec_recv_exact(int sock, void* buf, size_t len, int* fd_io,
                                  int at_message_start, char* errbuf,
                                  size_t errcap) {
    if (sock < 0 || (len > 0 && buf == NULL) || fd_io == NULL) {
        return vdec_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_exact arguments");
    }
    size_t got = 0;
    while (got < len) {
        struct iovec iov;
        iov.iov_base = (uint8_t*)buf + got;
        iov.iov_len = len - got;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        union {
            char buf[CMSG_SPACE(sizeof(int) * 2)];
            struct cmsghdr align;
        } ctrl;
        memset(&ctrl, 0, sizeof(ctrl));
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = sizeof(ctrl.buf);

        const ssize_t n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int saved = errno;
            char text[96];
            (void)snprintf(text, sizeof(text), "recvmsg failed: %s",
                           strerror(saved));
            return vdec_set_error(errbuf, errcap, -saved, text);
        }
        if (msg.msg_controllen > 0) {
            const int cmsg_ret =
                vdec_parse_cmsgs(&msg, fd_io, NULL, errbuf, errcap);
            if (cmsg_ret != 0) {
                return cmsg_ret;
            }
        }
        if (n == 0) {
            if (at_message_start && got == 0) {
                return vdec_set_error(errbuf, errcap, -ECONNRESET,
                                      "peer closed connection");
            }
            return vdec_set_error(errbuf, errcap, -EPROTO,
                                  "truncated protocol message");
        }
        got += (size_t)n;
    }
    return 0;
}

static inline int vdec_recv_header(int sock, struct u2604_vdec_msg_hdr* hdr,
                                   int* fd_out, char* errbuf, size_t errcap) {
    if (hdr == NULL || fd_out == NULL) {
        return vdec_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_header arguments");
    }
    *fd_out = -1;
    int ret = vdec_recv_exact(sock, hdr, sizeof(*hdr), fd_out, 1, errbuf,
                              errcap);
    if (ret != 0) {
        vdec_close_fd(fd_out);
        return ret;
    }
    if (hdr->magic != VDEC_PROTO_MAGIC) {
        vdec_close_fd(fd_out);
        return vdec_set_error(errbuf, errcap, -EPROTO,
                              "bad protocol magic");
    }
    if (hdr->version != VDEC_PROTO_VERSION) {
        vdec_close_fd(fd_out);
        return vdec_set_error(errbuf, errcap, -EPROTO,
                              "unsupported protocol version");
    }
    if (hdr->payload_len > VDEC_MAX_PAYLOAD_BYTES) {
        vdec_close_fd(fd_out);
        return vdec_set_error(errbuf, errcap, -EMSGSIZE,
                              "payload_len exceeds 16 MiB protocol cap");
    }
    return 0;
}

/*
 * Send one framed message.  If fd_to_send >= 0 it is attached to the header
 * via SCM_RIGHTS exactly once.  Returns 0 on success, negative errno on error.
 */
static inline int vdec_send_msg(int sock, uint16_t type, const void* payload,
                                uint32_t payload_len, int fd_to_send,
                                uint32_t flags, char* errbuf, size_t errcap) {
    if (sock < 0) {
        return vdec_set_error(errbuf, errcap, -EBADF, "invalid socket fd");
    }
    if (payload_len > 0 && payload == NULL) {
        return vdec_set_error(errbuf, errcap, -EINVAL, "null payload");
    }
    if (payload_len > VDEC_MAX_PAYLOAD_BYTES) {
        return vdec_set_error(errbuf, errcap, -EMSGSIZE,
                              "payload_len exceeds protocol cap");
    }
    struct u2604_vdec_msg_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = VDEC_PROTO_MAGIC;
    hdr.version = (uint16_t)VDEC_PROTO_VERSION;
    hdr.type = type;
    hdr.payload_len = payload_len;
    hdr.flags = flags;

    size_t sent_hdr = 0;
    int fd_sent = (fd_to_send < 0) ? 1 : 0;
    while (sent_hdr < sizeof(hdr)) {
        struct iovec iov;
        iov.iov_base = (uint8_t*)&hdr + sent_hdr;
        iov.iov_len = sizeof(hdr) - sent_hdr;
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        union {
            char buf[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } ctrl;
        const int attach_fd = (fd_to_send >= 0 && !fd_sent);
        if (attach_fd) {
            memset(&ctrl, 0, sizeof(ctrl));
            msg.msg_control = ctrl.buf;
            msg.msg_controllen = sizeof(ctrl.buf);
            struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
            if (cmsg == NULL) {
                return vdec_set_error(errbuf, errcap, -EINVAL,
                                      "failed to build SCM_RIGHTS header");
            }
            cmsg->cmsg_level = SOL_SOCKET;
            cmsg->cmsg_type = SCM_RIGHTS;
            cmsg->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cmsg), &fd_to_send, sizeof(int));
        }

        const ssize_t n = sendmsg(sock, &msg, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int saved = errno;
            char text[96];
            (void)snprintf(text, sizeof(text), "sendmsg failed: %s",
                           strerror(saved));
            return vdec_set_error(errbuf, errcap, -saved, text);
        }
        if (n == 0) {
            return vdec_set_error(errbuf, errcap, -EPIPE,
                                  "sendmsg returned zero");
        }
        if (attach_fd) {
            fd_sent = 1;
        }
        sent_hdr += (size_t)n;
    }

    const uint8_t* ptr = (const uint8_t*)payload;
    size_t sent = 0;
    while (sent < (size_t)payload_len) {
        const ssize_t n =
            send(sock, ptr + sent, (size_t)payload_len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int saved = errno;
            char text[96];
            (void)snprintf(text, sizeof(text), "send failed: %s",
                           strerror(saved));
            return vdec_set_error(errbuf, errcap, -saved, text);
        }
        if (n == 0) {
            return vdec_set_error(errbuf, errcap, -EPIPE,
                                  "send returned zero");
        }
        sent += (size_t)n;
    }
    return 0;
}

/*
 * Receive one framed message into caller-provided storage.
 * payload_cap must be >= hdr->payload_len (or payload may be NULL when
 * payload_len is 0).  On success *fd_out is -1 when no fd was attached or
 * the received SCM_RIGHTS fd otherwise; the caller owns that fd.
 * Returns 0 on success, negative errno on error.  On -EMSGSIZE for an
 * oversized header no payload bytes are consumed and the caller should send
 * VDEC_MSG_ERROR and close the connection.
 */
static inline int vdec_recv_msg(int sock, struct u2604_vdec_msg_hdr* hdr_out,
                                void* payload, size_t payload_cap, int* fd_out,
                                char* errbuf, size_t errcap) {
    if (hdr_out == NULL || fd_out == NULL) {
        return vdec_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_msg arguments");
    }
    int ret = vdec_recv_header(sock, hdr_out, fd_out, errbuf, errcap);
    if (ret != 0) {
        return ret;
    }
    if ((size_t)hdr_out->payload_len > payload_cap) {
        vdec_close_fd(fd_out);
        return vdec_set_error(errbuf, errcap, -EMSGSIZE,
                              "message payload exceeds buffer capacity");
    }
    if (hdr_out->payload_len > 0) {
        if (payload == NULL) {
            vdec_close_fd(fd_out);
            return vdec_set_error(errbuf, errcap, -EINVAL,
                                  "null payload buffer");
        }
        ret = vdec_recv_exact(sock, payload, (size_t)hdr_out->payload_len,
                              fd_out, 0, errbuf, errcap);
        if (ret != 0) {
            vdec_close_fd(fd_out);
            return ret;
        }
    }
    return 0;
}

/*
 * Convenience wrapper allocating the payload with malloc().  For zero-length
 * payloads a 1-byte allocation is returned so *payload_out is always non-NULL
 * and can unconditionally be freed with vdec_free_msg().
 */
static inline int vdec_recv_msg_alloc(int sock,
                                      struct u2604_vdec_msg_hdr* hdr_out,
                                      void** payload_out,
                                      uint32_t* payload_len_out, int* fd_out,
                                      char* errbuf, size_t errcap) {
    if (hdr_out == NULL || payload_out == NULL || payload_len_out == NULL ||
        fd_out == NULL) {
        return vdec_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_msg_alloc arguments");
    }
    *payload_out = NULL;
    *payload_len_out = 0;
    int ret = vdec_recv_header(sock, hdr_out, fd_out, errbuf, errcap);
    if (ret != 0) {
        return ret;
    }
    const size_t alloc_size =
        hdr_out->payload_len > 0 ? (size_t)hdr_out->payload_len : 1u;
    void* payload = malloc(alloc_size);
    if (payload == NULL) {
        vdec_close_fd(fd_out);
        return vdec_set_error(errbuf, errcap, -ENOMEM,
                              "out of memory allocating message payload");
    }
    if (hdr_out->payload_len > 0) {
        ret = vdec_recv_exact(sock, payload, (size_t)hdr_out->payload_len,
                              fd_out, 0, errbuf, errcap);
        if (ret != 0) {
            vdec_close_fd(fd_out);
            free(payload);
            return ret;
        }
    }
    *payload_out = payload;
    *payload_len_out = hdr_out->payload_len;
    return 0;
}

static inline void vdec_free_msg(void* payload) {
    free(payload);
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* U2604_VDEC_PROTO_H */
