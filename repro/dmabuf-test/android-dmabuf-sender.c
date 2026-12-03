/* dmabuf-test sender — Android (bionic) side.
 *
 * Allocates a dma-buf from /dev/dma_heap/{system,system-uncached}, writes a known BGRA pattern
 * through mmap, then hands the fd to the container process over an AF_UNIX socket with
 * SCM_RIGHTS. The fd stays open until the peer closes the connection, so the dma-buf cannot be
 * freed while the container imports it.
 *
 * usage: sender <socket-path> [w] [h] [stride-bytes] [heap: system|system-uncached] [timeout-s] [bytes]
 *        [bytes] overrides the dma-buf size (default stride*h rounded up to a page)
 * exit:  0 = fd delivered and peer finished, 1 = bad args, 2 = heap/alloc/mmap failed, 3 = socket
 *        failed. Every step prints its result (or errno) to stdout. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "vkdb_proto.h"

/* linux/dma-heap.h (not in every NDK sysroot) */
struct vkdb_heap_alloc {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define VKDB_DMA_HEAP_IOC_MAGIC 'H'
#define VKDB_DMA_HEAP_IOCTL_ALLOC _IOWR(VKDB_DMA_HEAP_IOC_MAGIC, 0x0, struct vkdb_heap_alloc)

/* linux/dma-buf.h */
struct vkdb_buf_sync {
    uint64_t flags;
};
#define VKDB_BUF_SYNC_READ      (1u << 0)
#define VKDB_BUF_SYNC_WRITE     (1u << 1)
#define VKDB_BUF_SYNC_RW        (VKDB_BUF_SYNC_READ | VKDB_BUF_SYNC_WRITE)
#define VKDB_BUF_SYNC_START     (0u << 2)
#define VKDB_BUF_SYNC_END       (1u << 2)
#define VKDB_BUF_IOCTL_SYNC     _IOW('b', 1, struct vkdb_buf_sync)

static const char *heap_path(uint32_t which)
{
    return which == VKDB_HEAP_SYSTEM_UNCACHED ? "/dev/dma_heap/system-uncached" : "/dev/dma_heap/system";
}

static int buf_sync(int fd, uint64_t flags, const char *what)
{
    struct vkdb_buf_sync s = {flags};
    int r = ioctl(fd, VKDB_BUF_IOCTL_SYNC, &s);
    printf("sender: DMA_BUF_IOCTL_SYNC(%s) -> %d (%s)\n", what, r, r < 0 ? strerror(errno) : "ok");
    return r;
}

static void fill_pattern(uint8_t *p, uint32_t w, uint32_t h, uint32_t stride)
{
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = p + (size_t)y * stride;
        for (uint32_t x = 0; x < w; x++) vkdb_pattern_px(w, h, x, y, row + (size_t)x * 4);
        for (uint32_t x = w * 4; x < stride; x++) row[x] = 0x7f;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <socket-path> [w] [h] [stride] [system|system-uncached] [timeout-s] [bytes]\n", argv[0]);
        return 1;
    }
    const char *sock_path = argv[1];
    uint32_t w = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 64;
    uint32_t h = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 64;
    uint32_t stride = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : w * 4;
    uint32_t heap = (argc > 5 && !strcmp(argv[5], "system")) ? VKDB_HEAP_SYSTEM : VKDB_HEAP_SYSTEM_UNCACHED;
    int timeout_s = argc > 6 ? atoi(argv[6]) : 120;
    uint64_t bytes = argc > 7 ? strtoull(argv[7], NULL, 0) : 0;
    if (stride < w * 4) {
        fprintf(stderr, "sender: stride %u is smaller than a row (%u)\n", stride, w * 4);
        return 1;
    }

    /* the allocation is the whole mapped buffer: stride * h, rounded up to a page */
    uint64_t want = (uint64_t)stride * h;
    uint64_t len = (want + 4095u) & ~(uint64_t)4095u;
    if (bytes > len) len = (bytes + 4095u) & ~(uint64_t)4095u;

    const char *path = heap_path(heap);
    int hfd = open(path, O_RDWR | O_CLOEXEC);
    printf("sender: open(%s) -> %d (%s)\n", path, hfd, hfd < 0 ? strerror(errno) : "ok");
    if (hfd < 0) return 2;

    struct vkdb_heap_alloc a = {len, 0, O_RDWR | O_CLOEXEC, 0};
    int r = ioctl(hfd, VKDB_DMA_HEAP_IOCTL_ALLOC, &a);
    printf("sender: DMA_HEAP_IOCTL_ALLOC(len=%llu) -> %d (%s), fd=%u\n", (unsigned long long)len, r,
           r < 0 ? strerror(errno) : "ok", a.fd);
    if (r < 0) return 2;
    int fd = (int)a.fd;

    uint8_t *map = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    printf("sender: mmap(%llu) -> %p (%s)\n", (unsigned long long)len, (void *)map, map == MAP_FAILED ? strerror(errno) : "ok");
    if (map == MAP_FAILED) return 2;

    buf_sync(fd, VKDB_BUF_SYNC_START | VKDB_BUF_SYNC_WRITE, "START|WRITE");
    fill_pattern(map, w, h, stride);
    buf_sync(fd, VKDB_BUF_SYNC_END | VKDB_BUF_SYNC_WRITE, "END|WRITE");

    printf("sender: pattern %ux%u stride %u (row0: b=%02x,%02x g=%02x,%02x r=%02x a=%02x) size %llu heap %s\n", w, h, stride,
           map[0], map[4], map[1], map[1 + stride], map[2], map[3], (unsigned long long)len, path);

    unlink(sock_path);
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) {
        printf("sender: socket -> -1 (%s)\n", strerror(errno));
        return 3;
    }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", sock_path);
    if (bind(sfd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        printf("sender: bind(%s) -> -1 (%s)\n", sock_path, strerror(errno));
        return 3;
    }
    if (listen(sfd, 1) < 0) {
        printf("sender: listen -> -1 (%s)\n", strerror(errno));
        return 3;
    }
    printf("sender: listening on %s\n", sock_path);
    fflush(stdout);

    /* wait for the container (bounded, so a failed run never leaves this process behind) */
    for (int i = 0; i < timeout_s * 10; i++) {
        struct timeval tv = {0, 200 * 1000};
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(sfd, &rf);
        int s = select(sfd + 1, &rf, NULL, NULL, &tv);
        if (s > 0) break;
        if (i == timeout_s * 10 - 1) {
            printf("sender: no client after %d s, giving up\n", timeout_s);
            return 3;
        }
    }

    int cfd = accept4(sfd, NULL, NULL, SOCK_CLOEXEC);
    printf("sender: accept -> %d (%s)\n", cfd, cfd < 0 ? strerror(errno) : "ok");
    if (cfd < 0) return 3;

    struct vkdb_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = VKDB_MAGIC;
    hdr.version = VKDB_VERSION;
    hdr.width = w;
    hdr.height = h;
    hdr.stride = stride;
    hdr.size = (uint32_t)len;
    hdr.format = VKDB_FORMAT_BGRA8_UNORM;
    hdr.fourcc = VKDB_FOURCC_ARGB8888;
    hdr.heap = heap;
    hdr.pattern = VKDB_PATTERN_GRADIENT;

    struct iovec iov = {&hdr, sizeof(hdr)};
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } u;
    memset(&u, 0, sizeof(u));
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = u.buf;
    msg.msg_controllen = sizeof(u.buf);
    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &fd, sizeof(int));

    ssize_t n = sendmsg(cfd, &msg, 0);
    printf("sender: sendmsg(header %zu bytes + fd %d) -> %zd (%s)\n", sizeof(hdr), fd, n, n < 0 ? strerror(errno) : "ok");
    if (n != (ssize_t)sizeof(hdr)) return 3;

    /* hold the fd until the importer is done with it */
    char ack = 0;
    n = read(cfd, &ack, 1);
    printf("sender: peer finished (read -> %zd, %s)\n", n, n < 0 ? strerror(errno) : "eof-or-byte");

    close(cfd);
    close(sfd);
    unlink(sock_path);
    munmap(map, len);
    close(fd);
    close(hfd);
    printf("sender: done\n");
    return 0;
}
