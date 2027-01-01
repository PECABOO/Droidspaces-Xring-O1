/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_venc_proto.h - T86 zero-copy video encode bridge wire protocol
 * (shared by the Android/Linux host daemon and the container VA-API driver
 * / command line client).
 *
 * Transport: AF_UNIX SOCK_STREAM, framed with a fixed 16-byte little-endian
 * header followed by payload_len bytes.  VENC_MSG_ENCODE_FRAME may carry one
 * NV12 DMA-BUF/memfd fd via SCM_RIGHTS attached to the header; when no fd is
 * attached the payload is followed by inline NV12 bytes (CPU copy fallback).
 *
 * Wire ABI: little-endian, same as x86_64 and AArch64 Linux/Android.
 */

#ifndef U2604_VENC_PROTO_H
#define U2604_VENC_PROTO_H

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

/* "VENC" in memory on little-endian hosts: 0x56 0x45 0x4e 0x43 -> 0x434e4556 */
#define VENC_PROTO_MAGIC 0x434e4556u
#define VENC_PROTO_VERSION 1u

#define VENC_MSG_HDR_SIZE 16u

/* Hardware XRING O1 encoder constraints (c2.xring.{avc,hevc}.encoder). */
#define VENC_MAX_WIDTH 8192u
#define VENC_MAX_HEIGHT 8192u
#define VENC_ALIGN 2u
#define VENC_MAX_BITRATE_BPS 240000000u
#define VENC_MAX_QP 51u
#define VENC_MAX_GOP_SIZE (1u << 20)

/* Maximum inline NV12 bytes accepted in one frame (112 MiB cap). */
#define VENC_MAX_PAYLOAD_BYTES (112u * 1024u * 1024u)
#define VENC_MAX_FRAME_BYTES (VENC_MAX_PAYLOAD_BYTES - 4096u)
/* Maximum compressed bitstream bytes in one BITSTREAM message (64 MiB). */
#define VENC_MAX_BITSTREAM_BYTES (64u * 1024u * 1024u)

/* "NV12" fourcc in little-endian memory order. */
#define VENC_FOURCC(a, b, c, d)                                           \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) |             \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))
#define VENC_FOURCC_NV12 VENC_FOURCC('N', 'V', '1', '2')

/* ------------------------------------------------------------------------- */
/* Enumerations                                                              */
/* ------------------------------------------------------------------------- */

enum u2604_venc_msg_type {
    VENC_MSG_OPEN = 1,          /* client -> host */
    VENC_MSG_ENCODE_FRAME = 2,  /* client -> host (+ optional SCM_RIGHTS fd) */
    VENC_MSG_FLUSH = 3,         /* client -> host */
    VENC_MSG_CLOSE = 4,         /* client -> host */
    VENC_MSG_OK = 5,            /* host -> client (ack payload) */
    VENC_MSG_BITSTREAM = 6,     /* host -> client (Annex-B NALUs) */
    VENC_MSG_EOS = 7,           /* host -> client */
    VENC_MSG_ERROR = 8          /* host -> client */
};

enum u2604_venc_codec {
    VENC_CODEC_AVC = 1,
    VENC_CODEC_HEVC = 2
};

enum u2604_venc_rc_mode {
    VENC_RC_CQP = 1,
    VENC_RC_CBR = 2,
    VENC_RC_VBR = 3
};

enum u2604_venc_ok_type {
    VENC_OK_OPEN = 1,
    VENC_OK_FRAME = 2,
    VENC_OK_FLUSH = 3,
    VENC_OK_CLOSE = 4
};

enum u2604_venc_frame_flags {
    VENC_FRAME_FLAG_FORCE_IDR = 1u << 0
};

enum u2604_venc_bitstream_flags {
    VENC_BS_FLAG_KEYFRAME = 1u << 0,
    VENC_BS_FLAG_CONFIG = 1u << 1
};

enum u2604_venc_err_code {
    VENC_ERR_OK = 0,
    VENC_ERR_BAD_REQUEST = 1,
    VENC_ERR_UNAUTHORIZED = 2,
    VENC_ERR_NO_MEMORY = 3,
    VENC_ERR_UNSUPPORTED = 4,
    VENC_ERR_CODEC = 5,
    VENC_ERR_TOO_LARGE = 6,
    VENC_ERR_BUSY = 7,
    VENC_ERR_INTERNAL = 8,
    VENC_ERR_TIMEOUT = 9,
    VENC_ERR_NOT_OPEN = 10,
    VENC_ERR_PROTOCOL = 11
};

/* ------------------------------------------------------------------------- */
/* Wire structures                                                           */
/* ------------------------------------------------------------------------- */

struct u2604_venc_msg_hdr {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t payload_len;
    uint32_t flags;
};

struct u2604_venc_open_payload {
    uint32_t codec;       /* VENC_CODEC_AVC / VENC_CODEC_HEVC */
    uint32_t width;
    uint32_t height;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t bitrate_bps;
    uint32_t rc_mode;     /* VENC_RC_CQP / VENC_RC_CBR / VENC_RC_VBR */
    uint32_t qp;          /* 0..51 */
    uint32_t gop_size;    /* keyframe interval in frames, 0 -> default 60 */
    uint32_t profile;     /* H.264 profile_idc or HEVC general_profile_idc */
    uint32_t level;       /* H.264 level_idc or HEVC general_level_idc */
    uint32_t reserved;
};

/*
 * VENC_MSG_OK payload.  OPEN fills width/height/stride/slice_height/fourcc
 * from the encoder input format; FRAME echoes pts_us; FLUSH/CLOSE leave the
 * remaining fields zero.
 */
struct u2604_venc_ok_payload {
    uint32_t ack_type;    /* VENC_OK_* */
    uint32_t reserved;
    uint64_t pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t slice_height;
    uint32_t fourcc;      /* VENC_FOURCC_NV12 */
    uint32_t reserved2;
};

/*
 * VENC_MSG_ENCODE_FRAME payload.  When an SCM_RIGHTS fd is attached,
 * payload_len == sizeof(struct u2604_venc_encode_frame_payload) and
 * inline_size == 0; the mapped fd must cover at least
 * uv_offset + uv_stride * ceil(height/2) bytes.  Otherwise inline_size bytes
 * of NV12 follow the struct in the same message and fd_size must be 0.
 */
struct u2604_venc_encode_frame_payload {
    uint64_t pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t y_stride;
    uint32_t uv_stride;
    uint32_t uv_offset;
    uint32_t flags;       /* VENC_FRAME_FLAG_* */
    uint64_t fd_size;     /* mapped fd size hint (0 -> fstat) */
    uint32_t inline_size; /* inline NV12 bytes after this struct */
    uint32_t reserved;
};

/* Followed by (payload_len - sizeof(...)) Annex-B bitstream bytes. */
struct u2604_venc_bitstream_payload {
    uint64_t pts_us;
    uint32_t flags;       /* VENC_BS_FLAG_* */
    uint32_t reserved;
};

struct u2604_venc_error_payload {
    uint32_t err_code;
    uint32_t reserved;
    char message[120];    /* NUL-terminated short ASCII message */
};

#if defined(__cplusplus)
#define VENC_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define VENC_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#else
#define VENC_STATIC_ASSERT(cond, msg)
#endif

VENC_STATIC_ASSERT(sizeof(struct u2604_venc_msg_hdr) == VENC_MSG_HDR_SIZE,
                   "u2604_venc_msg_hdr must be 16 bytes");
VENC_STATIC_ASSERT(sizeof(struct u2604_venc_open_payload) == 48,
                   "u2604_venc_open_payload must be 48 bytes");
VENC_STATIC_ASSERT(sizeof(struct u2604_venc_ok_payload) == 40,
                   "u2604_venc_ok_payload must be 40 bytes");
VENC_STATIC_ASSERT(sizeof(struct u2604_venc_encode_frame_payload) == 48,
                   "u2604_venc_encode_frame_payload must be 48 bytes");
VENC_STATIC_ASSERT(sizeof(struct u2604_venc_bitstream_payload) == 16,
                   "u2604_venc_bitstream_payload must be 16 bytes");
VENC_STATIC_ASSERT(sizeof(struct u2604_venc_error_payload) == 128,
                   "u2604_venc_error_payload must be 128 bytes");

/* ------------------------------------------------------------------------- */
/* Framing helpers                                                           */
/* ------------------------------------------------------------------------- */

static inline int venc_set_error(char* errbuf, size_t errcap, int ret,
                                 const char* msg) {
    if (errbuf != NULL && errcap > 0) {
        if (msg == NULL) {
            msg = "unknown error";
        }
        (void)snprintf(errbuf, errcap, "%s", msg);
    }
    return ret;
}

static inline void venc_close_fd(int* fd) {
    if (fd != NULL && *fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

static inline int venc_parse_cmsgs(struct msghdr* msg, int* fd_io,
                                   int* got_fd, char* errbuf, size_t errcap) {
    if (msg == NULL || fd_io == NULL) {
        return -EINVAL;
    }
    if ((msg->msg_flags & MSG_CTRUNC) != 0) {
        return venc_set_error(errbuf, errcap, -EPROTO,
                              "SCM_RIGHTS control data truncated");
    }
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(msg); cmsg != NULL;
         cmsg = CMSG_NXTHDR(msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        if (cmsg->cmsg_len < CMSG_LEN(sizeof(int))) {
            return venc_set_error(errbuf, errcap, -EPROTO,
                                  "malformed SCM_RIGHTS control message");
        }
        const size_t data_len = (size_t)(cmsg->cmsg_len - CMSG_LEN(0));
        if (data_len < sizeof(int) || (data_len % sizeof(int)) != 0) {
            return venc_set_error(errbuf, errcap, -EPROTO,
                                  "malformed SCM_RIGHTS fd count");
        }
        const size_t nfds = data_len / sizeof(int);
        const unsigned char* data = (const unsigned char*)CMSG_DATA(cmsg);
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
                (void)close(fd);
                return venc_set_error(
                    errbuf, errcap, -EPROTO,
                    "multiple SCM_RIGHTS fds received in one message");
            }
        }
    }
    return 0;
}

/*
 * Read exactly len bytes.  Any SCM_RIGHTS fd encountered is stored in *fd_io
 * (which starts at -1).  On failure the caller owns closing *fd_io via
 * venc_close_fd().
 */
static inline int venc_recv_exact(int sock, void* buf, size_t len, int* fd_io,
                                  int at_message_start, char* errbuf,
                                  size_t errcap) {
    if (sock < 0 || (len > 0 && buf == NULL) || fd_io == NULL) {
        return venc_set_error(errbuf, errcap, -EINVAL,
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
            return venc_set_error(errbuf, errcap, -saved, text);
        }
        if (msg.msg_controllen > 0) {
            const int cmsg_ret =
                venc_parse_cmsgs(&msg, fd_io, NULL, errbuf, errcap);
            if (cmsg_ret != 0) {
                return cmsg_ret;
            }
        }
        if (n == 0) {
            if (at_message_start && got == 0) {
                return venc_set_error(errbuf, errcap, -ECONNRESET,
                                      "peer closed connection");
            }
            return venc_set_error(errbuf, errcap, -EPROTO,
                                  "truncated protocol message");
        }
        got += (size_t)n;
    }
    return 0;
}

static inline int venc_recv_header(int sock, struct u2604_venc_msg_hdr* hdr,
                                   int* fd_out, char* errbuf, size_t errcap) {
    if (hdr == NULL || fd_out == NULL) {
        return venc_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_header arguments");
    }
    *fd_out = -1;
    int ret = venc_recv_exact(sock, hdr, sizeof(*hdr), fd_out, 1, errbuf,
                              errcap);
    if (ret != 0) {
        venc_close_fd(fd_out);
        return ret;
    }
    if (hdr->magic != VENC_PROTO_MAGIC) {
        venc_close_fd(fd_out);
        return venc_set_error(errbuf, errcap, -EPROTO,
                              "bad protocol magic");
    }
    if (hdr->version != VENC_PROTO_VERSION) {
        venc_close_fd(fd_out);
        return venc_set_error(errbuf, errcap, -EPROTO,
                              "unsupported protocol version");
    }
    if (hdr->payload_len > VENC_MAX_PAYLOAD_BYTES) {
        venc_close_fd(fd_out);
        return venc_set_error(errbuf, errcap, -EMSGSIZE,
                              "payload_len exceeds protocol cap");
    }
    return 0;
}

/*
 * Send one framed message.  If fd_to_send >= 0 it is attached to the header
 * via SCM_RIGHTS exactly once.  Returns 0 on success, negative errno on error.
 */
static inline int venc_send_msg(int sock, uint16_t type, const void* payload,
                                uint32_t payload_len, int fd_to_send,
                                uint32_t flags, char* errbuf, size_t errcap) {
    if (sock < 0) {
        return venc_set_error(errbuf, errcap, -EBADF, "invalid socket fd");
    }
    if (payload_len > 0 && payload == NULL) {
        return venc_set_error(errbuf, errcap, -EINVAL, "null payload");
    }
    if (payload_len > VENC_MAX_PAYLOAD_BYTES) {
        return venc_set_error(errbuf, errcap, -EMSGSIZE,
                              "payload_len exceeds protocol cap");
    }
    struct u2604_venc_msg_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = VENC_PROTO_MAGIC;
    hdr.version = (uint16_t)VENC_PROTO_VERSION;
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
                return venc_set_error(errbuf, errcap, -EINVAL,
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
            return venc_set_error(errbuf, errcap, -saved, text);
        }
        if (n == 0) {
            return venc_set_error(errbuf, errcap, -EPIPE,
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
            return venc_set_error(errbuf, errcap, -saved, text);
        }
        if (n == 0) {
            return venc_set_error(errbuf, errcap, -EPIPE,
                                  "send returned zero");
        }
        sent += (size_t)n;
    }
    return 0;
}

static inline int venc_recv_msg(int sock, struct u2604_venc_msg_hdr* hdr_out,
                                void* payload, size_t payload_cap, int* fd_out,
                                char* errbuf, size_t errcap) {
    if (hdr_out == NULL || fd_out == NULL) {
        return venc_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_msg arguments");
    }
    int ret = venc_recv_header(sock, hdr_out, fd_out, errbuf, errcap);
    if (ret != 0) {
        return ret;
    }
    if ((size_t)hdr_out->payload_len > payload_cap) {
        venc_close_fd(fd_out);
        return venc_set_error(errbuf, errcap, -EMSGSIZE,
                              "message payload exceeds buffer capacity");
    }
    if (hdr_out->payload_len > 0) {
        if (payload == NULL) {
            venc_close_fd(fd_out);
            return venc_set_error(errbuf, errcap, -EINVAL,
                                  "null payload buffer");
        }
        ret = venc_recv_exact(sock, payload, (size_t)hdr_out->payload_len,
                              fd_out, 0, errbuf, errcap);
        if (ret != 0) {
            venc_close_fd(fd_out);
            return ret;
        }
    }
    return 0;
}

static inline int venc_recv_msg_alloc(int sock,
                                      struct u2604_venc_msg_hdr* hdr_out,
                                      void** payload_out,
                                      uint32_t* payload_len_out, int* fd_out,
                                      char* errbuf, size_t errcap) {
    if (hdr_out == NULL || payload_out == NULL || payload_len_out == NULL ||
        fd_out == NULL) {
        return venc_set_error(errbuf, errcap, -EINVAL,
                              "invalid recv_msg_alloc arguments");
    }
    *payload_out = NULL;
    *payload_len_out = 0;
    int ret = venc_recv_header(sock, hdr_out, fd_out, errbuf, errcap);
    if (ret != 0) {
        return ret;
    }
    const size_t alloc_size =
        hdr_out->payload_len > 0 ? (size_t)hdr_out->payload_len : 1u;
    void* payload = malloc(alloc_size);
    if (payload == NULL) {
        venc_close_fd(fd_out);
        return venc_set_error(errbuf, errcap, -ENOMEM,
                              "out of memory allocating message payload");
    }
    if (hdr_out->payload_len > 0) {
        ret = venc_recv_exact(sock, payload, (size_t)hdr_out->payload_len,
                              fd_out, 0, errbuf, errcap);
        if (ret != 0) {
            venc_close_fd(fd_out);
            free(payload);
            return ret;
        }
    }
    *payload_out = payload;
    *payload_len_out = hdr_out->payload_len;
    return 0;
}

static inline void venc_free_msg(void* payload) {
    free(payload);
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* U2604_VENC_PROTO_H */
