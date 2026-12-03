/* dmabuf-test importer — glibc (container) side.
 *
 * Receives a dma-buf fd from the Android sender over AF_UNIX/SCM_RIGHTS, then walks the whole
 * import path through the bridge ICD and reports the exact VkResult of every step:
 *
 *   0. dma-buf sync-file ioctls on the received fd (the compositor's sync strategy)
 *   1. instance / physical device
 *   2. device extensions, dma-buf external buffer features
 *   3. vkGetPhysicalDeviceImageFormatProperties2 for SAMPLED|TRANSFER_DST at LINEAR and at
 *      DRM_FORMAT_MODIFIER(LINEAR)
 *   4. vkCreateImage, trying in order: tiling DRM_FORMAT_MODIFIER with an explicit LINEAR plane at
 *      the sender's stride, DRM_FORMAT_MODIFIER with a modifier list, LINEAR with the dma-buf
 *      handle type, and a plain image without it (control)
 *   5. vkGetImageMemoryRequirements / vkGetImageSubresourceLayout /
 *      vkGetImageDrmFormatModifierPropertiesEXT
 *   6. vkGetMemoryFdPropertiesKHR + vkAllocateMemory{VkImportMemoryFdInfoKHR} (import only, then
 *      import + dedicated), vkBindImageMemory
 *   7. content: copy the imported image straight to a buffer, then sample it through a real
 *      graphics pipeline into an offscreen target and copy that to a buffer; compare both against
 *      the sender's pattern
 *
 * usage: importer <socket-path> <vert.spv> <frag.spv>
 * env:   VKDB_MODE=explicit|list|linear|plain   force one image creation attempt
 *        VKDB_OLDL=undefined|shader_read_only|general   oldLayout of the first barrier
 * exit:  0 imported, sampled, matched | 1 content mismatch | 2 import failed
 *        3 image creation failed | 4 setup failed | 5 another run needed (RESTRIDE printed)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <vulkan/vulkan.h>

#include "vkdb_proto.h"

/* linux/dma-buf.h sync-file ioctls (container headers may predate them) */
struct vkdb_export_sync_file {
    uint32_t flags;
    int32_t fd;
};
struct vkdb_import_sync_file {
    uint32_t flags;
    int32_t fd;
};
#define VKDB_BUF_SYNC_READ  (1u << 0)
#define VKDB_BUF_SYNC_WRITE (1u << 1)
struct vkdb_buf_sync {
    unsigned flags;
    unsigned long long timeout;
};
#define VKDB_BUF_SYNC_READ      (1u << 0)
#define VKDB_BUF_SYNC_WRITE     (1u << 1)
#define VKDB_BUF_SYNC_START     (0u << 2)
#define VKDB_BUF_SYNC_END       (1u << 2)
#define VKDB_BUF_IOCTL_SYNC     _IOW('b', 1, struct vkdb_buf_sync)
#define VKDB_BUF_IOCTL_EXPORT_SYNC_FILE _IOWR('b', 2, struct vkdb_export_sync_file)
#define VKDB_BUF_IOCTL_IMPORT_SYNC_FILE _IOW('b', 3, struct vkdb_import_sync_file)

static int g_raw_ok, g_foreign_ok, g_render_ok, g_import_ok;
static int g_fail;

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("import: ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
    fflush(stdout);
}

static const char *R(VkResult r)
{
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_INVALID_EXTERNAL_HANDLE: return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
    case VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT: return "VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT";
    case VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS: return "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS";
    default: break;
    }
    static __thread char buf[48];
    snprintf(buf, sizeof(buf), "VkResult(%d)", (int)r);
    return buf;
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* ------------------------------------------------------------------ fd receive */

static int recv_fd(int s, struct vkdb_hdr *hdr)
{
    struct iovec iov = {hdr, sizeof(*hdr)};
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } u;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    memset(&u, 0, sizeof(u));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = u.buf;
    msg.msg_controllen = sizeof(u.buf);
    ssize_t n = recvmsg(s, &msg, 0);
    if (n != (ssize_t)sizeof(*hdr)) {
        say("recvmsg -> %zd (%s), wanted %zu", n, n < 0 ? strerror(errno) : "short", sizeof(*hdr));
        return -1;
    }
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm))
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS && cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int fd;
            memcpy(&fd, CMSG_DATA(cm), sizeof(int));
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            return fd;
        }
    say("recvmsg: no SCM_RIGHTS fd in the message");
    return -1;
}

/* ------------------------------------------------------------------ compare */

static int compare_pattern(const uint8_t *px, uint32_t w, uint32_t h, const char *what)
{
    int bad = 0, shown = 0, maxdiff = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t want[4];
            vkdb_pattern_px(w, h, x, y, want);
            const uint8_t *got = px + ((size_t)y * w + x) * 4;
            int d = 0;
            for (int i = 0; i < 4; i++) {
                int e = (int)got[i] - (int)want[i];
                if (e < 0) e = -e;
                if (e > d) d = e;
            }
            if (d) {
                bad++;
                if (d > maxdiff) maxdiff = d;
                if (shown < 6) {
                    say("%s: (%u,%u) got b=%02x g=%02x r=%02x a=%02x want b=%02x g=%02x r=%02x a=%02x", what, x, y, got[0],
                        got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
                    shown++;
                }
            }
        }
    say("%s: %d of %u pixels differ (max channel delta %d) -> %s", what, bad, w * h, maxdiff, bad ? "MISMATCH" : "MATCH");
    say("%s: first pixel b=%02x g=%02x r=%02x a=%02x | last row start b=%02x g=%02x | centre b=%02x g=%02x", what, px[0], px[1],
        px[2], px[3], px[(size_t)(h - 1) * w * 4], px[(size_t)(h - 1) * w * 4 + 1], px[((size_t)(h / 2) * w + w / 2) * 4],
        px[((size_t)(h / 2) * w + w / 2) * 4 + 1]);
    if (bad) g_fail = 1;
    return bad;
}

/* A second, different pattern: a readback buffer that still holds data from an earlier check can
 * never pass by accident, so a MATCH below means the copy really happened in this submission. */
static void pat2_px(uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint8_t out[4])
{
    uint32_t t = w > 1 ? (x * 255u) / (w - 1) : 0;
    out[0] = (uint8_t)(255u - t); /* b */
    out[1] = (uint8_t)t;          /* g */
    out[2] = 0x7f;                /* r */
    out[3] = 0x80;                /* a */
    (void)h;
    (void)y;
}

static int compare_any(const uint8_t *px, uint32_t w, uint32_t h, const char *what, int which)
{
    int bad = 0, shown = 0, maxdiff = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t want[4];
            if (which == 2)
                pat2_px(w, h, x, y, want);
            else
                vkdb_pattern_px(w, h, x, y, want);
            const uint8_t *got = px + ((size_t)y * w + x) * 4;
            int d = 0;
            for (int i = 0; i < 4; i++) {
                int e = (int)got[i] - (int)want[i];
                if (e < 0) e = -e;
                if (e > d) d = e;
            }
            if (d) {
                bad++;
                if (d > maxdiff) maxdiff = d;
                if (shown < 4) {
                    say("%s: (%u,%u) got b=%02x g=%02x r=%02x a=%02x want b=%02x g=%02x r=%02x a=%02x", what, x, y, got[0],
                        got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
                    shown++;
                }
            }
        }
    say("%s: %d of %u pixels differ (max channel delta %d) -> %s", what, bad, w * h, maxdiff, bad ? "MISMATCH" : "MATCH");
    if (bad) g_fail = 1;
    return bad;
}

/* Fill a readback buffer with 0xaa and flush it, so "the copy never ran" cannot look like data. */
static void poison_buf(VkDevice dev, VkDeviceMemory mem, void *ptr, VkDeviceSize size)
{
    if (!ptr) return;
    memset(ptr, 0xaa, size);
    VkMappedMemoryRange mr = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, mem, 0, VK_WHOLE_SIZE};
    vkFlushMappedMemoryRanges(dev, 1, &mr);
}

/* ------------------------------------------------------------------ spir-v */

static uint32_t *read_spv(const char *path, size_t *words)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        say("open(%s) -> -1 (%s)", path, strerror(errno));
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    if (n <= 0 || n % 4) {
        say("%s: %ld bytes, not a spir-v module", path, n);
        fclose(f);
        return NULL;
    }
    uint32_t *p = malloc((size_t)n);
    if (!p || fread(p, 1, (size_t)n, f) != (size_t)n) {
        say("%s: read failed", path);
        free(p);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *words = (size_t)n / 4;
    say("%s: %zu bytes of spir-v, magic 0x%08x", path, (size_t)n, p[0]);
    return p;
}

/* ------------------------------------------------------------------ memory types */

static uint32_t pick_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want,
                          VkMemoryPropertyFlags avoid)
{
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want && !(mp->memoryTypes[i].propertyFlags & avoid))
            return i;
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if (bits & (1u << i)) return i;
    return UINT32_MAX;
}

/* ------------------------------------------------------------------ main */


/* ------------------------------------------------------------------ content passes
 * One submission per step, so nothing can hide behind intra-submission ordering. These are exactly
 * the calls a compositor would make: copy in (the client's write), sample (composite), copy out
 * (readback for the test). */
struct ctest {
    VkDevice dev;
    VkQueue queue;
    VkCommandPool cp;
    VkRenderPass rp;
    VkFramebuffer fb;
    VkPipeline pipe;
    VkPipelineLayout pl;
    VkDescriptorSet ds;
    VkImage target;
    VkImage src;
    uint32_t w;
    uint32_t h;
};

static VkBufferImageCopy ct_region(const struct ctest *t)
{
    VkBufferImageCopy bic;
    memset(&bic, 0, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.mipLevel = 0;
    bic.imageSubresource.baseArrayLayer = 0;
    bic.imageSubresource.layerCount = 1;
    bic.imageExtent = (VkExtent3D){t->w, t->h, 1};
    return bic;
}

static VkResult ct_run(struct ctest *t, VkCommandBuffer cb, void (*record)(struct ctest *, VkCommandBuffer, void *), void *arg)
{
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &bi);
    record(t, cb, arg);
    vkEndCommandBuffer(cb);
    VkFence f = VK_NULL_HANDLE;
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(t->dev, &fci, NULL, &f);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    VkResult r = vkQueueSubmit(t->queue, 1, &si, f);
    if (r == VK_SUCCESS) r = vkWaitForFences(t->dev, 1, &f, VK_TRUE, 10000000000ull);
    vkDestroyFence(t->dev, f, NULL);
    return r;
}

static void ct_rec_copy_in(struct ctest *t, VkCommandBuffer cb, void *arg)
{
    VkBuffer src = *(VkBuffer *)arg;
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t->src;
    b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy bic = ct_region(t);
    vkCmdCopyBufferToImage(cb, src, t->src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

static void ct_rec_copy_out(struct ctest *t, VkCommandBuffer cb, void *arg)
{
    VkBuffer dst = *(VkBuffer *)arg;
    VkBufferImageCopy bic = ct_region(t);
    vkCmdCopyImageToBuffer(cb, t->src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, dst, 1, &bic);
}

struct ct_sample_arg {
    VkPipeline pipe;
    VkBuffer out;
};

static void ct_rec_sample(struct ctest *t, VkCommandBuffer cb, void *arg)
{
    struct ct_sample_arg *sa = arg;
    VkPipeline pipe = sa->pipe;
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    VkClearValue clear;
    memset(&clear, 0, sizeof(clear));
    clear.color.float32[3] = 1.0f;
    bi.renderPass = t->rp;
    bi.framebuffer = t->fb;
    bi.renderArea = (VkRect2D){{0, 0}, {t->w, t->h}};
    bi.clearValueCount = 1;
    bi.pClearValues = &clear;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, t->pl, 0, 1, &t->ds, 0, NULL);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    VkBufferImageCopy bic = ct_region(t);
    vkCmdCopyImageToBuffer(cb, t->target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sa->out, 1, &bic);
}

/* ---- render-path helper: a draw into an image (the "client rendered this frame" case) ---- */
struct rdraw {
    VkRenderPass rp;
    VkFramebuffer fb;
    VkDescriptorSet ds;
    uint32_t w, h;
};

static void ct_rec_draw_from(struct ctest *t, VkCommandBuffer cb, void *arg)
{
    struct rdraw *d = arg;
    VkClearValue clear;
    memset(&clear, 0, sizeof(clear));
    clear.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = d->rp;
    bi.framebuffer = d->fb;
    bi.renderArea = (VkRect2D){{0, 0}, {d->w, d->h}};
    bi.clearValueCount = 1;
    bi.pClearValues = &clear;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, t->pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, t->pl, 0, 1, &d->ds, 0, NULL);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    /* t->rp ends at TRANSFER_SRC_OPTIMAL; move the drawn image to SHADER_READ_ONLY for the sample */
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t->src;
    b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0,
                         NULL, 1, &b);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s <socket-path> <vert.spv> <frag.spv>\n", argv[0]);
        return 4;
    }
    const char *sock_path = argv[1];
    const char *tfetch_path = argc > 4 ? argv[4] : NULL;
    const char *force = getenv("VKDB_MODE");
    if (force && !*force) force = NULL; /* run.sh exports it empty for "try the whole ladder" */
    const char *oldl_s = getenv("VKDB_OLDL") ? getenv("VKDB_OLDL") : "undefined";
    VkResult r;
    double t0;

    /* ---- 0. receive the dma-buf */
    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sfd < 0) {
        say("socket -> -1 (%s)", strerror(errno));
        return 4;
    }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", sock_path);
    if (connect(sfd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        say("connect(%s) -> -1 (%s)", sock_path, strerror(errno));
        return 4;
    }
    struct vkdb_hdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    int fd = recv_fd(sfd, &hdr);
    if (fd < 0) return 4;
    if (hdr.magic != VKDB_MAGIC || hdr.version != VKDB_VERSION) {
        say("bad header magic 0x%08x version %u", hdr.magic, hdr.version);
        return 4;
    }
    int fkeep = fcntl(fd, F_DUPFD_CLOEXEC, 0); /* never handed to the ICD: imports get a fresh dup each time */
    int fdup = fkeep;
    const uint32_t w = hdr.width, h = hdr.height, stride = hdr.stride;
    say("received fd %d: %ux%u stride %u size %u format %u fourcc 0x%08x heap %u pattern %u", fd, w, h, stride, hdr.size,
        hdr.format, hdr.fourcc, hdr.heap, hdr.pattern);

    /* ---- 0b. dma-buf sync-file ioctls on the received fd */
    {
        struct vkdb_export_sync_file ex = {VKDB_BUF_SYNC_READ, -1};
        int sr = ioctl(fd, VKDB_BUF_IOCTL_EXPORT_SYNC_FILE, &ex);
        say("DMA_BUF_IOCTL_EXPORT_SYNC_FILE(READ) -> %d (%s), sync fd %d", sr, sr < 0 ? strerror(errno) : "ok", ex.fd);
        if (sr == 0 && ex.fd >= 0) {
            struct vkdb_import_sync_file im = {VKDB_BUF_SYNC_READ, ex.fd};
            sr = ioctl(fd, VKDB_BUF_IOCTL_IMPORT_SYNC_FILE, &im);
            say("DMA_BUF_IOCTL_IMPORT_SYNC_FILE(READ) -> %d (%s)", sr, sr < 0 ? strerror(errno) : "ok");
            close(ex.fd);
        }
    }

    /* ---- 1. instance */
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "dmabuf-test";
    app.applicationVersion = 1;
    app.pEngineName = "none";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    r = vkCreateInstance(&ici, NULL, &inst);
    say("vkCreateInstance(api 1.1, ICD from VK_ICD_FILENAMES, instance extensions: none) -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    uint32_t pdn = 0;
    vkEnumeratePhysicalDevices(inst, &pdn, NULL);
    if (!pdn) {
        say("vkEnumeratePhysicalDevices -> 0 devices");
        return 4;
    }
    VkPhysicalDevice *pds = calloc(pdn, sizeof(*pds));
    vkEnumeratePhysicalDevices(inst, &pdn, pds);
    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(pd, &pp);
    say("physical device: %s (api %u.%u.%u driver 0x%08x type %d)", pp.deviceName, VK_VERSION_MAJOR(pp.apiVersion),
        VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion), pp.driverVersion, pp.deviceType);

    /* ---- 2. extensions + dma-buf features */
    uint32_t extn = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &extn, NULL);
    VkExtensionProperties *exts = calloc(extn ? extn : 1, sizeof(*exts));
    vkEnumerateDeviceExtensionProperties(pd, NULL, &extn, exts);
    const char *want[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,   VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
                          VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
                          VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME,
                          VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME};
    int has[6] = {0};
    for (int i = 0; i < 6; i++) {
        for (uint32_t k = 0; k < extn; k++)
            if (!strcmp(exts[k].extensionName, want[i])) has[i] = 1;
        say("device extension %-40s %s", want[i], has[i] ? "present" : "MISSING");
    }
    const char *en[6];
    uint32_t en_n = 0;
    for (int i = 0; i < 6; i++)
        if (has[i]) en[en_n++] = want[i]; /* every one of them, so the sync fds resolve too */
    if (!has[0] || !has[1]) {
        say("cannot import dma-bufs without %s + %s", want[0], want[1]);
    }

    VkPhysicalDeviceExternalBufferInfo ebi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    ebi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    ebi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkExternalBufferProperties ebp = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(pd, &ebi, &ebp);
    say("vkGetPhysicalDeviceExternalBufferProperties(DMA_BUF, TRANSFER_SRC|DST) -> features 0x%x (importable %d exportable %d)",
        ebp.externalMemoryProperties.externalMemoryFeatures,
        !!(ebp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT),
        !!(ebp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT));

    /* ---- 3. image format queries */
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    {
        VkPhysicalDeviceExternalImageFormatInfo eifi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        eifi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkPhysicalDeviceImageFormatInfo2 fi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        fi.pNext = &eifi;
        fi.format = VK_FORMAT_B8G8R8A8_UNORM;
        fi.type = VK_IMAGE_TYPE_2D;
        fi.tiling = VK_IMAGE_TILING_LINEAR;
        fi.usage = usage;
        VkExternalImageFormatProperties extp = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 p2 = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        p2.pNext = &extp;
        r = vkGetPhysicalDeviceImageFormatProperties2(pd, &fi, &p2);
        say("query LINEAR BGRA8 SAMPLED|TRANSFER_DST + DMA_BUF -> %s (external features 0x%x)", R(r),
            extp.externalMemoryProperties.externalMemoryFeatures);
    }
    if (has[2]) {
        VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT};
        mi.drmFormatModifier = 0; /* DRM_FORMAT_MOD_LINEAR */
        mi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkPhysicalDeviceExternalImageFormatInfo eifi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        eifi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        eifi.pNext = &mi;
        VkPhysicalDeviceImageFormatInfo2 fi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        fi.pNext = &eifi;
        fi.format = VK_FORMAT_B8G8R8A8_UNORM;
        fi.type = VK_IMAGE_TYPE_2D;
        fi.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        fi.usage = usage;
        VkExternalImageFormatProperties extp = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 p2 = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        p2.pNext = &extp;
        r = vkGetPhysicalDeviceImageFormatProperties2(pd, &fi, &p2);
        say("query MODIFIER(LINEAR) BGRA8 SAMPLED|TRANSFER_DST + DMA_BUF -> %s (external features 0x%x)", R(r),
            extp.externalMemoryProperties.externalMemoryFeatures);
    }

    /* ---- 4. device */
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, NULL);
    VkQueueFamilyProperties *qps = calloc(qn, sizeof(*qps));
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qps);
    uint32_t qfam = UINT32_MAX;
    for (uint32_t i = 0; i < qn; i++) {
        say("queue family %u: %u queues, flags 0x%x%s", i, qps[i].queueCount, qps[i].queueFlags,
            (qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) ? " (graphics)" : "");
        if (qfam == UINT32_MAX && (qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && qps[i].queueCount) qfam = i;
    }
    if (qfam == UINT32_MAX) {
        say("no graphics queue family");
        return 4;
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = en_n;
    dci.ppEnabledExtensionNames = en;
    VkDevice dev = VK_NULL_HANDLE;
    r = vkCreateDevice(pd, &dci, NULL, &dev);
    say("vkCreateDevice(queue family %u, %u extensions) -> %s", qfam, en_n, R(r));
    if (r != VK_SUCCESS) return 4;
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, qfam, 0, &queue);

    PFN_vkGetMemoryFdPropertiesKHR pFdProps =
        (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");
    PFN_vkGetImageDrmFormatModifierPropertiesEXT pModProps =
        (PFN_vkGetImageDrmFormatModifierPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetImageDrmFormatModifierPropertiesEXT");
    say("vkGetDeviceProcAddr: vkGetMemoryFdPropertiesKHR %p, vkGetImageDrmFormatModifierPropertiesEXT %p", (void *)pFdProps,
        (void *)pModProps);

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    say("memory: %u types, %u heaps", mp.memoryTypeCount, mp.memoryHeapCount);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        say("  type %u: flags 0x%x heap %u", i, mp.memoryTypes[i].propertyFlags, mp.memoryTypes[i].heapIndex);

    /* ---- 5. create the image (ladder) */
    struct {
        const char *name;
        int is_mod;
    } modes[4] = {{"explicit", 1}, {"list", 1}, {"linear", 0}, {"plain", 0}};
    VkImage img = VK_NULL_HANDLE;
    const char *mode_used = NULL;
    int is_mod = 0;
    for (int m = 0; m < 4; m++) {
        if (force && strcmp(force, modes[m].name)) continue;
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_B8G8R8A8_UNORM;
        ci.extent = (VkExtent3D){w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = usage;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
        ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkSubresourceLayout plane = {0, 0, stride, 0, 0};
        VkImageDrmFormatModifierExplicitCreateInfoEXT expl = {
            VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
        expl.drmFormatModifierPlaneCount = 1;
        expl.pPlaneLayouts = &plane;
        uint64_t linear = 0;
        VkImageDrmFormatModifierListCreateInfoEXT list = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT};
        list.drmFormatModifierCount = 1;
        list.pDrmFormatModifiers = &linear;
        if (!strcmp(modes[m].name, "explicit")) {
            ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
            ext.pNext = &expl;
            ci.pNext = &ext;
        } else if (!strcmp(modes[m].name, "list")) {
            ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
            ext.pNext = &list;
            ci.pNext = &ext;
        } else if (!strcmp(modes[m].name, "linear")) {
            ci.tiling = VK_IMAGE_TILING_LINEAR;
            ci.pNext = &ext;
        } else {
            ci.tiling = VK_IMAGE_TILING_LINEAR; /* control: no dma-buf handle type at all */
        }
        t0 = now_ms();
        r = vkCreateImage(dev, &ci, NULL, &img);
        say("vkCreateImage(%s: tiling %s, usage SAMPLED|TRANSFER_DST, %ux%u, format BGRA8%s) -> %s (%.1f ms)", modes[m].name,
            ci.tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT ? "DRM_FORMAT_MODIFIER" : "LINEAR", w, h,
            strcmp(modes[m].name, "plain") ? ", handleType DMA_BUF" : ", no external handle type", R(r), now_ms() - t0);
        if (r == VK_SUCCESS) {
            mode_used = modes[m].name;
            is_mod = modes[m].is_mod;
            break;
        }
        img = VK_NULL_HANDLE;
    }
    if (!img) {
        say("no image could be created");
        return 3;
    }
    say("image created via '%s' (modifier tiling %d)", mode_used, is_mod);

    /* ---- 6. requirements + layout */
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, img, &req);
    say("vkGetImageMemoryRequirements -> size %llu, alignment %llu, memoryTypeBits 0x%x", (unsigned long long)req.size,
        (unsigned long long)req.alignment, req.memoryTypeBits);
    VkImageSubresource sub = {(VkImageAspectFlags)(is_mod ? VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0};
    VkSubresourceLayout lay;
    memset(&lay, 0, sizeof(lay));
    vkGetImageSubresourceLayout(dev, img, &sub, &lay);
    say("vkGetImageSubresourceLayout(aspect %s) -> offset %llu, size %llu, rowPitch %llu, arrayPitch %llu, depthPitch %llu",
        is_mod ? "MEMORY_PLANE_0" : "COLOR", (unsigned long long)lay.offset, (unsigned long long)lay.size,
        (unsigned long long)lay.rowPitch, (unsigned long long)lay.arrayPitch, (unsigned long long)lay.depthPitch);
    if (is_mod && pModProps) {
        VkImageDrmFormatModifierPropertiesEXT mprops = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
        r = pModProps(dev, img, &mprops);
        say("vkGetImageDrmFormatModifierPropertiesEXT -> %s, modifier 0x%llx", R(r), (unsigned long long)mprops.drmFormatModifier);
    }
    int layout_ok = lay.rowPitch == stride && lay.offset == 0 && req.size <= hdr.size;
    if (!layout_ok) {
        uint64_t need = lay.size > req.size ? lay.size : req.size;
        printf("##RESTRIDE %llu %llu\n", (unsigned long long)(lay.rowPitch ? lay.rowPitch : stride), (unsigned long long)need);
        say("the image's layout (offset %llu, row pitch %llu, need %llu bytes) does not fit the dma-buf (stride %u, %u bytes)%s",
            (unsigned long long)lay.offset, (unsigned long long)lay.rowPitch, (unsigned long long)need, stride, hdr.size,
            " -> ##RESTRIDE printed, run the sender with those values");
    }

    /* ---- 7. memory type for the import */
    if (!pFdProps) {
        say("vkGetMemoryFdPropertiesKHR is not available");
        return 2;
    }
    VkMemoryFdPropertiesKHR fdp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    r = pFdProps(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fdp);
    say("vkGetMemoryFdPropertiesKHR(DMA_BUF, fd %d) -> %s, memoryTypeBits 0x%x", fd, R(r), fdp.memoryTypeBits);
    if (r != VK_SUCCESS) return 2;
    uint32_t bits = fdp.memoryTypeBits & req.memoryTypeBits;
    say("memoryTypeBits ∩ image requirements -> 0x%x", bits);
    uint32_t type = pick_type(&mp, bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type == UINT32_MAX) {
        say("no memory type both the dma-buf and the image accept");
        return 2;
    }
    say("chosen memory type %u (flags 0x%x)", type, mp.memoryTypes[type].propertyFlags);

    /* ---- 8. import */
    uint64_t alloc_size = req.size > hdr.size ? req.size : hdr.size;
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = img;
    VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    imp.fd = -1;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = alloc_size;
    ai.memoryTypeIndex = type;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    int v0 = 0; /* the plain import first (it is what the bridge's own dma-heap path uses) */
    const char *impv = getenv("VKDB_IMPORT");
    if (impv && !strcmp(impv, "dedicated")) v0 = 1;
    for (int variant = v0; variant < 2; variant++) {
        int dup_fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (dup_fd < 0) {
            say("dup(fd %d) -> -1 (%s)", fd, strerror(errno));
            return 2;
        }
        imp.fd = dup_fd;
        if (variant == 0) {
            ai.pNext = &imp;
            say("vkAllocateMemory(import only: VkImportMemoryFdInfoKHR{DMA_BUF, fd %d}, size %llu, type %u)", dup_fd,
                (unsigned long long)alloc_size, type);
        } else {
            imp.pNext = &ded;
            ai.pNext = &imp;
            say("vkAllocateMemory(import + dedicated to the image, fd %d, size %llu, type %u)", dup_fd,
                (unsigned long long)alloc_size, type);
        }
        t0 = now_ms();
        r = vkAllocateMemory(dev, &ai, NULL, &mem);
        say("vkAllocateMemory -> %s (%.1f ms)%s", R(r), now_ms() - t0,
            r != VK_SUCCESS ? " (the fd stays ours on failure)" : "");
        if (r != VK_SUCCESS) {
            close(dup_fd);
            imp.pNext = NULL;
            continue;
        }
        break;
    }
    if (r != VK_SUCCESS) {
        say("the dma-buf could not be imported as VkDeviceMemory");
        return 2;
    }
    r = vkBindImageMemory(dev, img, mem, 0);
    say("vkBindImageMemory(image, memory, offset 0) -> %s", R(r));
    if (r != VK_SUCCESS) return 2;
    g_import_ok = 1;

    if (!layout_ok) {
        say("stopping before the content check: rerun with the stride/size from ##RESTRIDE");
        return 5;
    }

    /* ---- 9. sampling pipeline */
    size_t vn = 0, fn = 0;
    uint32_t *vs = read_spv(argv[2], &vn);
    uint32_t *fs = read_spv(argv[3], &fn);
    if (!vs || !fs) return 4;
    VkShaderModuleCreateInfo smv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smv.codeSize = vn * 4;
    smv.pCode = vs;
    VkShaderModule mv;
    r = vkCreateShaderModule(dev, &smv, NULL, &mv);
    say("vkCreateShaderModule(vertex, %zu words) -> %s", vn, R(r));
    VkShaderModuleCreateInfo smf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smf.codeSize = fn * 4;
    smf.pCode = fs;
    VkShaderModule mf;
    r = vkCreateShaderModule(dev, &smf, NULL, &mf);
    say("vkCreateShaderModule(fragment, %zu words) -> %s", fn, R(r));
    if (!mv || !mf) return 4;

    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 0.0f;
    VkSampler sampler;
    r = vkCreateSampler(dev, &sci, NULL, &sampler);
    say("vkCreateSampler(NEAREST, CLAMP_TO_EDGE) -> %s", R(r));

    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_B8G8R8A8_UNORM;
    vci.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    r = vkCreateImageView(dev, &vci, NULL, &view);
    say("vkCreateImageView(imported image) -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    /* offscreen target */
    VkImageCreateInfo tci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    tci.imageType = VK_IMAGE_TYPE_2D;
    tci.format = VK_FORMAT_B8G8R8A8_UNORM;
    tci.extent = (VkExtent3D){w, h, 1};
    tci.mipLevels = 1;
    tci.arrayLayers = 1;
    tci.samples = VK_SAMPLE_COUNT_1_BIT;
    tci.tiling = VK_IMAGE_TILING_OPTIMAL;
    tci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    tci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    tci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage target;
    r = vkCreateImage(dev, &tci, NULL, &target);
    say("vkCreateImage(offscreen target %ux%u OPTIMAL, COLOR_ATTACHMENT|TRANSFER_SRC) -> %s", w, h, R(r));
    if (r != VK_SUCCESS) return 4;
    VkMemoryRequirements treq;
    vkGetImageMemoryRequirements(dev, target, &treq);
    uint32_t ttype = pick_type(&mp, treq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateInfo tai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, treq.size, ttype};
    VkDeviceMemory tmem;
    r = vkAllocateMemory(dev, &tai, NULL, &tmem);
    say("vkAllocateMemory(target: %llu bytes, type %u) -> %s", (unsigned long long)treq.size, ttype, R(r));
    if (r != VK_SUCCESS) return 4;
    r = vkBindImageMemory(dev, target, tmem, 0);
    say("vkBindImageMemory(target) -> %s", R(r));
    VkImageViewCreateInfo tvi = vci;
    tvi.image = target;
    VkImageView tview;
    r = vkCreateImageView(dev, &tvi, NULL, &tview);
    say("vkCreateImageView(target) -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    /* render pass */
    VkAttachmentDescription att = {0};
    att.format = VK_FORMAT_B8G8R8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {0};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments = &ref;
    VkRenderPassCreateInfo rpci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sp;
    VkRenderPass rp;
    r = vkCreateRenderPass(dev, &rpci, NULL, &rp);
    say("vkCreateRenderPass(BGRA8, clear, final TRANSFER_SRC_OPTIMAL) -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    VkDescriptorSetLayoutBinding b0 = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dslci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dslci.bindingCount = 1;
    dslci.pBindings = &b0;
    VkDescriptorSetLayout dsl;
    r = vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl);
    say("vkCreateDescriptorSetLayout(combined image sampler, fragment) -> %s", R(r));
    VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &dsl;
    VkPipelineLayout pl;
    r = vkCreatePipelineLayout(dev, &plci, NULL, &pl);
    say("vkCreatePipelineLayout -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = mv;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = mf;
    stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp = {0, 0, (float)w, (float)h, 0.0f, 1.0f};
    VkRect2D sc = {{0, 0}, {w, h}};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = {0};
    cba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cbs.attachmentCount = 1;
    cbs.pAttachments = &cba;
    VkGraphicsPipelineCreateInfo gpci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vin;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vps;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cbs;
    gpci.layout = pl;
    gpci.renderPass = rp;
    gpci.subpass = 0;
    VkPipeline pipe;
    r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe);
    say("vkCreateGraphicsPipelines(fullscreen triangle sampling the imported image) -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    VkDescriptorPoolSize dps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo dpci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 2;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &dps;
    VkDescriptorPool dp;
    r = vkCreateDescriptorPool(dev, &dpci, NULL, &dp);
    say("vkCreateDescriptorPool -> %s", R(r));
    VkDescriptorSetAllocateInfo dsai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool = dp;
    dsai.descriptorSetCount = 1; /* the bridge's pool books allocate one set per call */
    dsai.pSetLayouts = &dsl;
    VkDescriptorSet dss[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    r = vkAllocateDescriptorSets(dev, &dsai, &dss[0]);
    say("vkAllocateDescriptorSets(set 0, the imported dma-buf) -> %s", R(r));
    VkResult r_all2 = vkAllocateDescriptorSets(dev, &dsai, &dss[1]);
    say("vkAllocateDescriptorSets(set 1, the control image) -> %s", R(r_all2));
    if (r != VK_SUCCESS || r_all2 != VK_SUCCESS) return 4;
    VkDescriptorImageInfo dii = {sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wds = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wds.dstSet = dss[0];
    wds.dstBinding = 0;
    wds.descriptorCount = 1;
    wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wds.pImageInfo = &dii;
    vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);
    say("vkUpdateDescriptorSets(set 0 = imported image + sampler) -> done");

    /* readback buffers */
    VkBuffer bufs[3];
    VkDeviceMemory bmem[3];
    void *bptr[3] = {NULL, NULL, NULL};
    VkDeviceSize bsize = (VkDeviceSize)w * h * 4;
    for (int i = 0; i < 3; i++) {
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = bsize;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        r = vkCreateBuffer(dev, &bci, NULL, &bufs[i]);
        VkMemoryRequirements breq;
        vkGetBufferMemoryRequirements(dev, bufs[i], &breq);
        uint32_t bt = pick_type(&mp, breq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0);
        VkMemoryAllocateInfo bai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, breq.size, bt};
        VkResult r2 = vkAllocateMemory(dev, &bai, NULL, &bmem[i]);
        say("readback buffer %d: vkCreateBuffer -> %s, %llu bytes, type %u (flags 0x%x) -> %s", i, R(r),
            (unsigned long long)breq.size, bt, mp.memoryTypes[bt].propertyFlags, R(r2));
        if (r || r2) return 4;
        r = vkBindBufferMemory(dev, bufs[i], bmem[i], 0);
        say("readback buffer %d: vkBindBufferMemory -> %s", i, R(r));
        r = vkMapMemory(dev, bmem[i], 0, VK_WHOLE_SIZE, 0, &bptr[i]);
        say("readback buffer %d: vkMapMemory -> %s (ptr %p)", i, R(r), bptr[i]);
        if (r != VK_SUCCESS) return 4;
    }

    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = qfam;
    VkCommandPool cp;
    r = vkCreateCommandPool(dev, &cpi, NULL, &cp);
    say("vkCreateCommandPool -> %s", R(r));
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = cp;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    r = vkAllocateCommandBuffers(dev, &cbai, &cb);
    say("vkAllocateCommandBuffers -> %s", R(r));
    if (r != VK_SUCCESS) return 4;

    VkImageLayout old_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!strcmp(oldl_s, "general")) old_layout = VK_IMAGE_LAYOUT_GENERAL;
    else if (!strcmp(oldl_s, "shader_read_only")) old_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    say("first image barrier: oldLayout %d -> TRANSFER_SRC_OPTIMAL", (int)old_layout);

    VkCommandBufferBeginInfo cbbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &cbbi);
    VkImageMemoryBarrier bar = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    bar.srcAccessMask = 0;
    bar.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bar.oldLayout = old_layout;
    bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.image = img;
    bar.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &bar);
    VkBufferImageCopy bic = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bufs[0], 1, &bic);

    VkImageMemoryBarrier bar2 = bar;
    bar2.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bar2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    bar2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    bar2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &bar2);

    VkClearValue clear = {{{0, 0, 0, 1}}};
    VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = rp;
    rbi.framebuffer = VK_NULL_HANDLE;
    rbi.renderArea = (VkRect2D){{0, 0}, {w, h}};
    rbi.clearValueCount = 1;
    rbi.pClearValues = &clear;
    VkFramebufferCreateInfo fbci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fbci.renderPass = rp;
    fbci.attachmentCount = 1;
    fbci.pAttachments = &tview;
    fbci.width = w;
    fbci.height = h;
    fbci.layers = 1;
    VkFramebuffer fb;
    r = vkCreateFramebuffer(dev, &fbci, NULL, &fb);
    say("vkCreateFramebuffer(offscreen %ux%u) -> %s", w, h, R(r));
    if (r != VK_SUCCESS) return 4;
    rbi.framebuffer = fb;
    vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &dss[0], 0, NULL);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    vkCmdCopyImageToBuffer(cb, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bufs[1], 1, &bic);
    r = vkEndCommandBuffer(cb);
    say("vkEndCommandBuffer (barrier, copy image->buf, barrier, render, copy target->buf) -> %s", R(r));

    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    r = vkCreateFence(dev, &fci, NULL, &fence);
    say("vkCreateFence -> %s", R(r));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    t0 = now_ms();
    poison_buf(dev, bmem[1], bptr[1], bsize);
    r = vkQueueSubmit(queue, 1, &si, fence);
    say("vkQueueSubmit -> %s", R(r));
    if (r != VK_SUCCESS) return 2;
    r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 10000000000ull);
    say("vkWaitForFences(10 s) -> %s (%.1f ms)", R(r), now_ms() - t0);
    if (r != VK_SUCCESS) return 2;

    for (int i = 0; i < 3; i++) {
        VkMappedMemoryRange mr = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[i], 0, VK_WHOLE_SIZE};
        r = vkInvalidateMappedMemoryRanges(dev, 1, &mr);
        say("vkInvalidateMappedMemoryRanges(%d) -> %s", i, R(r));
    }
    say("--- content check 1: the imported dma-buf copied straight to a buffer ---");
    g_raw_ok = compare_pattern(bptr[0], w, h, "raw") == 0;
    say("--- content check 2: the imported dma-buf sampled through a graphics pipeline ---");
    compare_pattern(bptr[1], w, h, "sampled");

    /* ---- 10. control: the same pipeline, same sampler, same target, sampling a plain image that
     * was filled through a staging buffer. If this matches while the imported image does not, the
     * zeroes come from the imported image's sampled path, not from this test's pipeline. */
    VkImage cimg = VK_NULL_HANDLE;      /* the control image, kept for the two-frame test below */
    VkImageView cview = VK_NULL_HANDLE;
    say("--- content check 3 (control): the same pipeline sampling a plain OPTIMAL image ---");
    {
        VkImageCreateInfo cci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        cci.imageType = VK_IMAGE_TYPE_2D;
        cci.format = VK_FORMAT_B8G8R8A8_UNORM;
        cci.extent = (VkExtent3D){w, h, 1};
        cci.mipLevels = 1;
        cci.arrayLayers = 1;
        cci.samples = VK_SAMPLE_COUNT_1_BIT;
        cci.tiling = VK_IMAGE_TILING_OPTIMAL;
        cci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        r = vkCreateImage(dev, &cci, NULL, &cimg);
        say("control: vkCreateImage(OPTIMAL SAMPLED|TRANSFER_DST) -> %s", R(r));
        VkMemoryRequirements creq;
        vkGetImageMemoryRequirements(dev, cimg, &creq);
        uint32_t ctype = pick_type(&mp, creq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        VkMemoryAllocateInfo cai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, creq.size, ctype};
        VkDeviceMemory cmem = VK_NULL_HANDLE;
        VkResult r2 = vkAllocateMemory(dev, &cai, NULL, &cmem);
        say("control: vkAllocateMemory(%llu bytes, type %u) -> %s", (unsigned long long)creq.size, ctype, R(r2));
        r2 = vkBindImageMemory(dev, cimg, cmem, 0);
        VkImageViewCreateInfo cvi = vci;
        cvi.image = cimg;
        r2 = vkCreateImageView(dev, &cvi, NULL, &cview);
        say("control: vkCreateImageView -> %s", R(r2));

        /* staging buffer with the sender's pattern, written through a mapped pointer */
        VkBufferCreateInfo sbci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        sbci.size = bsize;
        sbci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer sbuf = VK_NULL_HANDLE;
        r2 = vkCreateBuffer(dev, &sbci, NULL, &sbuf);
        VkMemoryRequirements sreq;
        vkGetBufferMemoryRequirements(dev, sbuf, &sreq);
        uint32_t stype = pick_type(&mp, sreq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0);
        VkMemoryAllocateInfo sai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, sreq.size, stype};
        VkDeviceMemory smem = VK_NULL_HANDLE;
        r2 = vkAllocateMemory(dev, &sai, NULL, &smem);
        r2 = vkBindBufferMemory(dev, sbuf, smem, 0);
        void *sptr = NULL;
        r2 = vkMapMemory(dev, smem, 0, VK_WHOLE_SIZE, 0, &sptr);
        say("control: staging buffer %llu bytes type %u, vkMapMemory -> %s (ptr %p)", (unsigned long long)sreq.size, stype, R(r2),
            sptr);
        if (r2 == VK_SUCCESS && sptr) {
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++) vkdb_pattern_px(w, h, x, y, (uint8_t *)sptr + ((size_t)y * w + x) * 4);
            VkMappedMemoryRange mr = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, smem, 0, VK_WHOLE_SIZE};
            vkFlushMappedMemoryRanges(dev, 1, &mr);
        }

        VkDescriptorImageInfo cdi = {sampler, cview, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet cw = wds;
        cw.dstSet = dss[1];
        cw.pImageInfo = &cdi;
        vkUpdateDescriptorSets(dev, 1, &cw, 0, NULL);
        say("control: vkUpdateDescriptorSets(set 1 = control image) -> done");

        VkCommandBuffer cb2 = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo cbai2 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cbai2.commandPool = cp;
        cbai2.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai2.commandBufferCount = 1;
        vkAllocateCommandBuffers(dev, &cbai2, &cb2);
        vkBeginCommandBuffer(cb2, &cbbi);
        VkImageMemoryBarrier cb1 = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        cb1.srcAccessMask = 0;
        cb1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        cb1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        cb1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        cb1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        cb1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        cb1.image = cimg;
        cb1.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &cb1);
        vkCmdCopyBufferToImage(cb2, sbuf, cimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
        VkImageMemoryBarrier cb2bar = cb1;
        cb2bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        cb2bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        cb2bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        cb2bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1,
                             &cb2bar);
        vkCmdBeginRenderPass(cb2, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cb2, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cb2, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &dss[1], 0, NULL);
        vkCmdDraw(cb2, 3, 1, 0, 0);
        vkCmdEndRenderPass(cb2);
        vkCmdCopyImageToBuffer(cb2, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bufs[1], 1, &bic);
        vkEndCommandBuffer(cb2);
        VkFence cfence = VK_NULL_HANDLE;
        VkFenceCreateInfo cfci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(dev, &cfci, NULL, &cfence);
        VkSubmitInfo csi = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        csi.commandBufferCount = 1;
        csi.pCommandBuffers = &cb2;
        poison_buf(dev, bmem[1], bptr[1], bsize);
        r2 = vkQueueSubmit(queue, 1, &csi, cfence);
        say("control: vkQueueSubmit -> %s", R(r2));
        r2 = vkWaitForFences(dev, 1, &cfence, VK_TRUE, 10000000000ull);
        say("control: vkWaitForFences -> %s", R(r2));
        VkMappedMemoryRange mr2 = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[1], 0, VK_WHOLE_SIZE};
        vkInvalidateMappedMemoryRanges(dev, 1, &mr2);
        compare_pattern(bptr[1], w, h, "sampled(control)");
    }

    /* ---- 11. GPU-written content: clear the imported image on the GPU, then read it back both
     * ways. If the copy sees the clear colour but the sampler still returns zeros, the sampled path
     * never sees this image's memory at all; if both see the clear colour, sampling works as soon as
     * the producer is the GPU (which is the compositor's real case: clients render, we sample). */
    if (getenv("VKDB_GPUCLEAR") != NULL) {
        say("--- content check 4: the GPU clears the imported image, then copy vs sample ---");
        /* set 0 still points at the imported image (set 1 is the control): no descriptor churn here */
        VkClearColorValue cc;
        memset(&cc, 0, sizeof(cc));
        cc.uint32[0] = 17;
        cc.uint32[1] = 34;
        cc.uint32[2] = 51;
        cc.uint32[3] = 68;
        VkImageSubresourceRange crange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkCommandBuffer cb3 = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo ai3 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai3.commandPool = cp;
        ai3.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai3.commandBufferCount = 1;
        vkAllocateCommandBuffers(dev, &ai3, &cb3);
        vkBeginCommandBuffer(cb3, &cbbi);
        VkImageMemoryBarrier b3 = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b3.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b3.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b3.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b3.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b3.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b3.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b3.image = img;
        b3.subresourceRange = crange;
        vkCmdPipelineBarrier(cb3, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b3);
        vkCmdClearColorImage(cb3, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &crange);
        VkImageMemoryBarrier b4 = b3;
        b4.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b4.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT; /* the copy and the draw both wait */
        b4.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b4.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cb3, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, NULL, 0, NULL, 1, &b4);
        vkCmdCopyImageToBuffer(cb3, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, bufs[0], 1, &bic);
        vkCmdBeginRenderPass(cb3, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cb3, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cb3, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &dss[0], 0, NULL);
        vkCmdDraw(cb3, 3, 1, 0, 0);
        vkCmdEndRenderPass(cb3);
        vkCmdCopyImageToBuffer(cb3, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bufs[1], 1, &bic);
        vkEndCommandBuffer(cb3);
        VkFence f3 = VK_NULL_HANDLE;
        VkFenceCreateInfo fci3 = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(dev, &fci3, NULL, &f3);
        VkSubmitInfo si3 = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si3.commandBufferCount = 1;
        si3.pCommandBuffers = &cb3;
        r = vkQueueSubmit(queue, 1, &si3, f3);
        say("gpu-clear: vkQueueSubmit -> %s", R(r));
        r = vkWaitForFences(dev, 1, &f3, VK_TRUE, 10000000000ull);
        say("gpu-clear: vkWaitForFences -> %s", R(r));
        for (int i = 0; i < 2; i++) {
            VkMappedMemoryRange mri = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[i], 0, VK_WHOLE_SIZE};
            vkInvalidateMappedMemoryRanges(dev, 1, &mri);
        }
        const uint8_t *p0 = bptr[0];
        const uint8_t *p1 = bptr[1];
        say("gpu-clear: raw copy says b=%02x g=%02x r=%02x a=%02x (want 11 22 33 44)", p0[0], p0[1], p0[2], p0[3]);
        say("gpu-clear: sampled   says b=%02x g=%02x r=%02x a=%02x (want 11 22 33 44)", p1[0], p1[1], p1[2], p1[3]);
        int raw_ok = 1, smp_ok = 1;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *a0 = p0 + ((size_t)y * w + x) * 4;
                const uint8_t *a1 = p1 + ((size_t)y * w + x) * 4;
                if (a0[0] != 17 || a0[1] != 34 || a0[2] != 51 || a0[3] != 68) raw_ok = 0;
                if (a1[0] != 17 || a1[1] != 34 || a1[2] != 51 || a1[3] != 68) smp_ok = 0;
            }
        say("gpu-clear: the copy of the imported image %s the clear colour", raw_ok ? "SEES" : "does NOT see");
        say("gpu-clear: the pipeline sampling the imported image %s the clear colour", smp_ok ? "SEES" : "does NOT see");
        if (!raw_ok || !smp_ok) g_fail = 1;

        /* ---- 12. check 5: copy the imported image once more, in its own submission, to see
         * whether the earlier reads were a one-off cache state. */
        say("--- content check 5: a second, separate copy of the imported image ---");
        VkCommandBuffer cb4 = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo ai4 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai4.commandPool = cp;
        ai4.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai4.commandBufferCount = 1;
        vkAllocateCommandBuffers(dev, &ai4, &cb4);
        vkBeginCommandBuffer(cb4, &cbbi);
        vkCmdCopyImageToBuffer(cb4, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, bufs[0], 1, &bic);
        vkEndCommandBuffer(cb4);
        VkFence f4 = VK_NULL_HANDLE;
        VkFenceCreateInfo fci4 = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(dev, &fci4, NULL, &f4);
        VkSubmitInfo si4 = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si4.commandBufferCount = 1;
        si4.pCommandBuffers = &cb4;
        r = vkQueueSubmit(queue, 1, &si4, f4);
        vkWaitForFences(dev, 1, &f4, VK_TRUE, 10000000000ull);
        VkMappedMemoryRange mr4 = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[0], 0, VK_WHOLE_SIZE};
        vkInvalidateMappedMemoryRanges(dev, 1, &mr4);
        say("second copy of the imported image: b=%02x g=%02x r=%02x a=%02x (the clear colour if the clear landed: 11 22 33 44)",
            p0[0], p0[1], p0[2], p0[3]);
    }

    /* ---- 13. the producer is the GPU, as in a real compositor: the client renders into the
     * dma-buf in one submission, we sample it in a later one. Every step is its own submission. */
    {
        say("--- content check 6: GPU-written content, one submission per step ---");
        VkBufferCreateInfo sbci2 = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        sbci2.size = bsize;
        sbci2.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer sbuf2 = VK_NULL_HANDLE;
        r = vkCreateBuffer(dev, &sbci2, NULL, &sbuf2);
        VkMemoryRequirements sreq2;
        vkGetBufferMemoryRequirements(dev, sbuf2, &sreq2);
        uint32_t stype2 = pick_type(&mp, sreq2.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0);
        VkMemoryAllocateInfo sai2 = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, sreq2.size, stype2};
        VkDeviceMemory smem2 = VK_NULL_HANDLE;
        VkResult r6 = vkAllocateMemory(dev, &sai2, NULL, &smem2);
        r6 = vkBindBufferMemory(dev, sbuf2, smem2, 0);
        void *sptr2 = NULL;
        r6 = vkMapMemory(dev, smem2, 0, VK_WHOLE_SIZE, 0, &sptr2);
        say("check6: staging buffer for the GPU copy-in -> %s (ptr %p)", R(r6), sptr2);
        if (r6 != VK_SUCCESS || !sptr2) return 4;

        VkPipeline pipe_tf = VK_NULL_HANDLE;
        if (tfetch_path) {
            size_t tn = 0;
            uint32_t *tp = read_spv(tfetch_path, &tn);
            if (tp) {
                VkShaderModuleCreateInfo smt = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                smt.codeSize = tn * 4;
                smt.pCode = tp;
                VkShaderModule mt = VK_NULL_HANDLE;
                r6 = vkCreateShaderModule(dev, &smt, NULL, &mt);
                say("check6: vkCreateShaderModule(texelFetch fragment) -> %s", R(r6));
                VkPipelineShaderStageCreateInfo st2[2] = {stages[0], stages[1]};
                st2[1].module = mt;
                VkGraphicsPipelineCreateInfo gp2 = gpci;
                gp2.pStages = st2;
                r6 = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp2, NULL, &pipe_tf);
                say("check6: vkCreateGraphicsPipelines(texelFetch) -> %s", R(r6));
            }
        }

        struct ctest t = {.dev = dev,
                          .queue = queue,
                          .cp = cp,
                          .rp = rp,
                          .fb = fb,
                          .pipe = pipe,
                          .pl = pl,
                          .ds = dss[0],
                          .target = target,
                          .src = img,
                          .w = w,
                          .h = h};
        VkCommandBufferAllocateInfo ai6 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai6.commandPool = cp;
        ai6.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai6.commandBufferCount = 1;
        VkCommandBuffer cbA = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(dev, &ai6, &cbA);

        /* pattern 2: the "client frame" */
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) pat2_px(w, h, x, y, (uint8_t *)sptr2 + ((size_t)y * w + x) * 4);
        VkMappedMemoryRange mr6 = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, smem2, 0, VK_WHOLE_SIZE};
        vkFlushMappedMemoryRanges(dev, 1, &mr6);

        /* submission 1: the client writes pattern 2 into the imported image */
        r6 = ct_run(&t, cbA, ct_rec_copy_in, &sbuf2);
        say("check6: submit 1 (copy pattern 2 into the imported image) -> %s", R(r6));
        if (r6 != VK_SUCCESS) return 2;

        /* submission 2: a transfer read confirms the write landed in the dma-buf */
        poison_buf(dev, bmem[0], bptr[0], bsize);
        r6 = ct_run(&t, cbA, ct_rec_copy_out, &bufs[0]);
        say("check6: submit 2 (copy the imported image out) -> %s", R(r6));
        {
            VkMappedMemoryRange m = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[0], 0, VK_WHOLE_SIZE};
            vkInvalidateMappedMemoryRanges(dev, 1, &m);
        }
        compare_any(bptr[0], w, h, "gpu-written/raw", 2);

        /* submission 3: sample it, the way a compositor samples a client buffer */
        poison_buf(dev, bmem[1], bptr[1], bsize);
        struct ct_sample_arg sa = {pipe, bufs[1]};
        r6 = ct_run(&t, cbA, ct_rec_sample, &sa);
        say("check6: submit 3 (sample the imported image) -> %s", R(r6));
        {
            VkMappedMemoryRange m = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[1], 0, VK_WHOLE_SIZE};
            vkInvalidateMappedMemoryRanges(dev, 1, &m);
        }
        compare_any(bptr[1], w, h, "gpu-written/sampled", 2);

        /* submission 4: same, with texelFetch instead of texture() */
        if (pipe_tf != VK_NULL_HANDLE) {
            poison_buf(dev, bmem[2], bptr[2], bsize);
            struct ct_sample_arg sa2 = {pipe_tf, bufs[2]};
            r6 = ct_run(&t, cbA, ct_rec_sample, &sa2);
            say("check6: submit 4 (sample with texelFetch) -> %s", R(r6));
            VkMappedMemoryRange m = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[2], 0, VK_WHOLE_SIZE};
            vkInvalidateMappedMemoryRanges(dev, 1, &m);
            compare_any(bptr[2], w, h, "gpu-written/texelfetch", 2);
        }

        /* ---- 14. check 7: a second, different frame, so "one frame behind" would show up as a
         * mismatch against pattern 1. */
        say("--- content check 7: a second frame written by the GPU, sampled afterwards ---");
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) vkdb_pattern_px(w, h, x, y, (uint8_t *)sptr2 + ((size_t)y * w + x) * 4);
        vkFlushMappedMemoryRanges(dev, 1, &mr6);
        r6 = ct_run(&t, cbA, ct_rec_copy_in, &sbuf2);
        say("check7: submit 1 (copy pattern 1 into the imported image) -> %s", R(r6));
        poison_buf(dev, bmem[1], bptr[1], bsize);
        struct ct_sample_arg sa3 = {pipe, bufs[1]};
        r6 = ct_run(&t, cbA, ct_rec_sample, &sa3);
        say("check7: submit 2 (sample the imported image) -> %s", R(r6));
        {
            VkMappedMemoryRange m = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[1], 0, VK_WHOLE_SIZE};
            vkInvalidateMappedMemoryRanges(dev, 1, &m);
        }
        compare_pattern(bptr[1], w, h, "second-frame/sampled");

        /* ---- 15. check 8: the same two-frame sequence on the control image (bridge-allocated
         * OPTIMAL memory). If the control does not lag, the one-generation lag belongs to the
         * imported dma-buf's sampled path; if it lags too, the lag is the bridge's texture path. */
        if (cview != VK_NULL_HANDLE) {
            say("--- content check 8: two frames on the control image, sampled after each ---");
            struct ctest tc = t;
            tc.src = cimg;
            tc.ds = dss[1]; /* the control image's descriptor set (dss[0] is the dma-buf) */
            struct ct_sample_arg sa4 = {pipe, bufs[1]};
            for (int round = 0; round < 2; round++) {
                for (uint32_t y = 0; y < h; y++)
                    for (uint32_t x = 0; x < w; x++) {
                        uint8_t *p = (uint8_t *)sptr2 + ((size_t)y * w + x) * 4;
                        if (round == 0)
                            vkdb_pattern_px(w, h, x, y, p);
                        else
                            pat2_px(w, h, x, y, p);
                    }
                vkFlushMappedMemoryRanges(dev, 1, &mr6);
                r6 = ct_run(&tc, cbA, ct_rec_copy_in, &sbuf2);
                say("check8: round %d submit 1 (copy %s into the control image) -> %s", round, round ? "pattern 2" : "pattern 1",
                    R(r6));
                poison_buf(dev, bmem[1], bptr[1], bsize);
                r6 = ct_run(&tc, cbA, ct_rec_sample, &sa4);
                say("check8: round %d submit 2 (sample the control image) -> %s", round, R(r6));
                VkMappedMemoryRange m = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[1], 0, VK_WHOLE_SIZE};
                vkInvalidateMappedMemoryRanges(dev, 1, &m);
                compare_any(bptr[1], w, h, round ? "control-frame2/sampled" : "control-frame1/sampled", round ? 2 : 1);
            }
        }

        /* ---- 16. check 9: a writer OUTSIDE this VkDevice rewrites the dma-buf pages, then we sample.
         * This is the Wayland case: the client renders into its own dma-buf and we only ever sample it,
         * so what matters is whether the sampled read picks up foreign writes at all. */
        say("--- content check 9: an out-of-device (CPU) writer rewrites the dma-buf, then we sample ---");
        if (fdup < 0) {
            say("check9: no private fd (dup failed), skipped");
        } else {
            void *m = mmap(NULL, hdr.size, PROT_READ | PROT_WRITE, MAP_SHARED, fkeep, 0);
            say("check9: mmap(dma-buf fd %d, %u bytes) -> %s", fkeep, hdr.size, m == MAP_FAILED ? strerror(errno) : "ok");
            if (m != MAP_FAILED) {
                struct vkdb_buf_sync bsy = {VKDB_BUF_SYNC_START | VKDB_BUF_SYNC_WRITE, 0};
                int ir = ioctl(fkeep, VKDB_BUF_IOCTL_SYNC, &bsy);
                say("check9: DMA_BUF_IOCTL_SYNC(START|WRITE) -> %d (%s)", ir, ir < 0 ? strerror(errno) : "ok");
                for (uint32_t y = 0; y < h; y++) {
                    uint8_t *row = (uint8_t *)m + (size_t)y * stride;
                    for (uint32_t x = 0; x < w; x++) pat2_px(w, h, x, y, row + (size_t)x * 4);
                    if (stride > (size_t)w * 4) memset(row + (size_t)w * 4, 0x7f, stride - (size_t)w * 4);
                }
                bsy.flags = VKDB_BUF_SYNC_END | VKDB_BUF_SYNC_WRITE;
                ir = ioctl(fkeep, VKDB_BUF_IOCTL_SYNC, &bsy);
                say("check9: DMA_BUF_IOCTL_SYNC(END|WRITE) -> %d (%s)", ir, ir < 0 ? strerror(errno) : "ok");

                poison_buf(dev, bmem[1], bptr[1], bsize);
                r6 = ct_run(&t, cbA, ct_rec_sample, &sa);
                say("check9: submit (sample the rewritten dma-buf) -> %s", R(r6));
                {
                    VkMappedMemoryRange m2 = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[1], 0, VK_WHOLE_SIZE};
                    vkInvalidateMappedMemoryRanges(dev, 1, &m2);
                }
                g_foreign_ok = compare_any(bptr[1], w, h, "foreign-write/sampled", 2) == 0;
                if (pipe_tf != VK_NULL_HANDLE) {
                    poison_buf(dev, bmem[2], bptr[2], bsize);
                    struct ct_sample_arg sa9 = {pipe_tf, bufs[2]};
                    r6 = ct_run(&t, cbA, ct_rec_sample, &sa9);
                    say("check9: submit (texelFetch the rewritten dma-buf) -> %s", R(r6));
                    VkMappedMemoryRange m3 = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[2], 0, VK_WHOLE_SIZE};
                    vkInvalidateMappedMemoryRanges(dev, 1, &m3);
                    compare_any(bptr[2], w, h, "foreign-write/texelfetch", 2);
                }
                munmap(m, hdr.size);
            }
        }

        /* ---- 17. check 10: a RENDERED write into the image (vkCmdDraw with COLOR_ATTACHMENT in the
         * usage) - the case a client produces. The drawn image is filled by sampling the dma-buf
         * (which holds pattern 2 since check 9), so sampling the drawn image must return pattern 2. */
        say("--- content check 10: a draw into the image, sampled afterwards ---");
        {
            VkImage rimg[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE}; /* 0: bridge-allocated, 1: imported dma-buf */
            VkImageView rview[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
            VkDescriptorSet rds[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
            const char *rname[2] = {"bridge-allocated", "imported dma-buf"};

            /* a second descriptor pool: dss[0]/dss[1] are spoken for */
            VkDescriptorPoolSize dps2 = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
            VkDescriptorPoolCreateInfo dpci2 = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            dpci2.maxSets = 2;
            dpci2.poolSizeCount = 1;
            dpci2.pPoolSizes = &dps2;
            VkDescriptorPool dp2 = VK_NULL_HANDLE;
            VkResult rdp = vkCreateDescriptorPool(dev, &dpci2, NULL, &dp2);
            say("check10: vkCreateDescriptorPool(2 sets) -> %s", R(rdp));

            VkImageCreateInfo rci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            rci.imageType = VK_IMAGE_TYPE_2D;
            rci.format = VK_FORMAT_B8G8R8A8_UNORM;
            rci.extent = (VkExtent3D){w, h, 1};
            rci.mipLevels = 1;
            rci.arrayLayers = 1;
            rci.samples = VK_SAMPLE_COUNT_1_BIT;
            rci.tiling = VK_IMAGE_TILING_OPTIMAL;
            rci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            VkResult r0 = vkCreateImage(dev, &rci, NULL, &rimg[0]);
            say("check10: vkCreateImage(bridge-allocated SAMPLED|TRANSFER_DST|COLOR_ATTACHMENT) -> %s", R(r0));
            if (r0 == VK_SUCCESS) {
                VkMemoryRequirements rr2;
                vkGetImageMemoryRequirements(dev, rimg[0], &rr2);
                uint32_t t2 = pick_type(&mp, rr2.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
                VkMemoryAllocateInfo rai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rr2.size, t2};
                VkDeviceMemory rmem = VK_NULL_HANDLE;
                r0 = vkAllocateMemory(dev, &rai, NULL, &rmem);
                if (r0 == VK_SUCCESS) r0 = vkBindImageMemory(dev, rimg[0], rmem, 0);
                say("check10: bridge-allocated allocate+bind (type %u, %llu bytes) -> %s", t2, (unsigned long long)rr2.size,
                    R(r0));
                if (r0 != VK_SUCCESS) rimg[0] = VK_NULL_HANDLE;
            }

            /* the same dma-buf imported a second time, now with COLOR_ATTACHMENT in the usage */
            if (fdup >= 0) {
                VkImageCreateInfo ci2 = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                ci2.imageType = VK_IMAGE_TYPE_2D;
                ci2.format = VK_FORMAT_B8G8R8A8_UNORM;
                ci2.extent = (VkExtent3D){w, h, 1};
                ci2.mipLevels = 1;
                ci2.arrayLayers = 1;
                ci2.samples = VK_SAMPLE_COUNT_1_BIT;
                ci2.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                ci2.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                ci2.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                VkExternalMemoryImageCreateInfo ext2 = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
                ext2.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
                VkSubresourceLayout plane2 = {0, 0, stride, 0, 0};
                VkImageDrmFormatModifierExplicitCreateInfoEXT expl2 = {
                    VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
                expl2.drmFormatModifierPlaneCount = 1;
                expl2.pPlaneLayouts = &plane2;
                ext2.pNext = &expl2;
                ci2.pNext = &ext2;
                ci2.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
                VkResult r1 = vkCreateImage(dev, &ci2, NULL, &rimg[1]);
                say("check10: vkCreateImage(imported, LINEAR modifier + DMA_BUF + COLOR_ATTACHMENT) -> %s", R(r1));
                if (r1 == VK_SUCCESS) {
                    VkMemoryRequirements rr3;
                    vkGetImageMemoryRequirements(dev, rimg[1], &rr3);
                    VkMemoryFdPropertiesKHR fdp2 = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
                    VkResult rf = pFdProps ? pFdProps(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fkeep, &fdp2)
                                           : VK_ERROR_EXTENSION_NOT_PRESENT;
                    uint32_t t3 = pick_type(&mp, fdp2.memoryTypeBits & rr3.memoryTypeBits, 0, 1);
                    VkImportMemoryFdInfoKHR imp2 = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
                    imp2.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
                    imp2.fd = fcntl(fkeep, F_DUPFD_CLOEXEC, 0); /* the ICD closes what it imports */
                    VkMemoryAllocateInfo rai2 = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                    rai2.pNext = &imp2;
                    rai2.allocationSize = rr3.size;
                    rai2.memoryTypeIndex = t3;
                    VkDeviceMemory rmem2 = VK_NULL_HANDLE;
                    VkResult ra = vkAllocateMemory(dev, &rai2, NULL, &rmem2);
                    say("check10: vkGetMemoryFdPropertiesKHR(COLOR_ATTACHMENT image) -> %s bits 0x%x; vkAllocateMemory(import, "
                        "type %u) -> %s",
                        R(rf), fdp2.memoryTypeBits, t3, R(ra));
                    if (ra == VK_SUCCESS) {
                        ra = vkBindImageMemory(dev, rimg[1], rmem2, 0);
                        say("check10: vkBindImageMemory(imported, COLOR_ATTACHMENT) -> %s", R(ra));
                    }
                    if (ra != VK_SUCCESS) rimg[1] = VK_NULL_HANDLE;
                }
            }

            for (int k = 0; k < 2; k++) {
                if (rimg[k] == VK_NULL_HANDLE) {
                    say("check10: %s image unavailable, skipped", rname[k]);
                    continue;
                }
                VkImageViewCreateInfo rvi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                rvi.image = rimg[k];
                rvi.viewType = VK_IMAGE_VIEW_TYPE_2D;
                rvi.format = VK_FORMAT_B8G8R8A8_UNORM;
                rvi.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                VkResult rv = vkCreateImageView(dev, &rvi, NULL, &rview[k]);
                say("check10: %s vkCreateImageView -> %s", rname[k], R(rv));
                if (rv != VK_SUCCESS) continue;
                VkFramebufferCreateInfo fci2 = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                fci2.renderPass = rp;
                fci2.attachmentCount = 1;
                fci2.pAttachments = &rview[k];
                fci2.width = w;
                fci2.height = h;
                fci2.layers = 1;
                VkFramebuffer rfb = VK_NULL_HANDLE;
                rv = vkCreateFramebuffer(dev, &fci2, NULL, &rfb);
                say("check10: %s vkCreateFramebuffer -> %s", rname[k], R(rv));
                if (rv != VK_SUCCESS) continue;
                VkDescriptorSetAllocateInfo dsai2 = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                dsai2.descriptorPool = dp2;
                dsai2.descriptorSetCount = 1;
                dsai2.pSetLayouts = &dsl;
                rv = vkAllocateDescriptorSets(dev, &dsai2, &rds[k]);
                say("check10: %s vkAllocateDescriptorSets -> %s", rname[k], R(rv));
                if (rv != VK_SUCCESS) continue;
                VkDescriptorImageInfo rdi = {sampler, rview[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet rw = wds;
                rw.dstSet = rds[k];
                rw.pImageInfo = &rdi;
                vkUpdateDescriptorSets(dev, 1, &rw, 0, NULL);

                /* the draw samples dss[0] (the dma-buf, holding pattern 2 since check 9) into rimg[k] */
                struct rdraw d = {rp, rfb, dss[0], w, h};
                struct ctest tr = t;
                tr.src = rimg[k];
                tr.ds = rds[k];
                VkResult rq = ct_run(&tr, cbA, ct_rec_draw_from, &d);
                say("check10: %s submit 1 (draw pattern 2 into it) -> %s", rname[k], R(rq));
                if (rq != VK_SUCCESS) continue;
                poison_buf(dev, bmem[1], bptr[1], bsize);
                struct ct_sample_arg sa10 = {pipe, bufs[1]};
                rq = ct_run(&tr, cbA, ct_rec_sample, &sa10);
                say("check10: %s submit 2 (sample the drawn image) -> %s", rname[k], R(rq));
                VkMappedMemoryRange mr10 = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, bmem[1], 0, VK_WHOLE_SIZE};
                vkInvalidateMappedMemoryRanges(dev, 1, &mr10);
                char lbl[96];
                snprintf(lbl, sizeof(lbl), "%s-rendered/sampled", k ? "imported" : "native");
                int bad2 = compare_any(bptr[1], w, h, lbl, 2);
                if (k == 1) g_render_ok = bad2 == 0;
            }
        }

        /* ---- 18. check 11: the sync path a compositor needs - a dma-buf sync_file as a VkSemaphore,
         * plus the way back (vkGetSemaphoreFdKHR) for a fence the producer can wait on. */
        say("--- check 11: dma-buf sync_file <-> VkSemaphore ---");
        {
            PFN_vkImportSemaphoreFdKHR pImport = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(dev, "vkImportSemaphoreFdKHR");
            PFN_vkGetSemaphoreFdKHR pGet = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(dev, "vkGetSemaphoreFdKHR");
            say("check11: vkImportSemaphoreFdKHR %p, vkGetSemaphoreFdKHR %p", (void *)pImport, (void *)pGet);
            if (!pImport || !pGet) {
                say("check11: external-semaphore-fd entry points missing, skipped");
            } else {
                VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                VkExportSemaphoreCreateInfo esci = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
                esci.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
                sci.pNext = &esci;
                VkSemaphore sem = VK_NULL_HANDLE;
                VkResult rs = vkCreateSemaphore(dev, &sci, NULL, &sem);
                say("check11: vkCreateSemaphore(export SYNC_FD) -> %s", R(rs));
                if (rs == VK_SUCCESS) {
                    /* signal it first: exporting an unsignaled semaphore as SYNC_FD is not portable */
                    VkCommandBufferAllocateInfo ai11 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                    ai11.commandPool = cp;
                    ai11.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                    ai11.commandBufferCount = 1;
                    VkCommandBuffer cb11 = VK_NULL_HANDLE;
                    vkAllocateCommandBuffers(dev, &ai11, &cb11);
                    VkCommandBufferBeginInfo bi11 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                    vkBeginCommandBuffer(cb11, &bi11);
                    vkEndCommandBuffer(cb11);
                    VkFenceCreateInfo f11 = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                    VkFence fence11 = VK_NULL_HANDLE;
                    vkCreateFence(dev, &f11, NULL, &fence11);
                    VkSubmitInfo si11 = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    VkSemaphore sig11 = sem;
                    si11.commandBufferCount = 1;
                    si11.pCommandBuffers = &cb11;
                    si11.signalSemaphoreCount = 1;
                    si11.pSignalSemaphores = &sig11;
                    VkResult rq11 = vkQueueSubmit(queue, 1, &si11, fence11);
                    if (rq11 == VK_SUCCESS) rq11 = vkWaitForFences(dev, 1, &fence11, VK_TRUE, 10000000000ull);
                    say("check11: submit an empty batch signalling the semaphore -> %s", R(rq11));
                    vkDestroyFence(dev, fence11, NULL);

                    /* (a) the way back: hand the container's completion out as a sync_file */
                    VkSemaphoreGetFdInfoKHR gfi = {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
                    gfi.semaphore = sem;
                    gfi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
                    int outfd = -1;
                    rs = pGet(dev, &gfi, &outfd);
                    say("check11: vkGetSemaphoreFdKHR(SYNC_FD) -> %s, fd %d", R(rs), outfd);
                    if (rs == VK_SUCCESS && outfd >= 0) {
                        struct vkdb_buf_sync bsy2 = {VKDB_BUF_SYNC_END | VKDB_BUF_SYNC_WRITE, 0};
                        int ir2 = ioctl(outfd, VKDB_BUF_IOCTL_SYNC, &bsy2);
                        say("check11: the exported fd is a dma-buf-style fd? DMA_BUF_IOCTL_SYNC on it -> %d (%s)", ir2,
                            ir2 < 0 ? strerror(errno) : "ok");
                        close(outfd);
                    }
                    /* (b) the way in: the producer's sync_file becomes a semaphore we wait on */
                    struct vkdb_export_sync_file ex2 = {VKDB_BUF_SYNC_READ, -1};
                    int sr2 = ioctl(fkeep, VKDB_BUF_IOCTL_EXPORT_SYNC_FILE, &ex2);
                    say("check11: DMA_BUF_IOCTL_EXPORT_SYNC_FILE(READ) on the dma-buf -> %d (%s), fd %d", sr2,
                        sr2 < 0 ? strerror(errno) : "ok", ex2.fd);
                    if (sr2 == 0 && pImport) {
                        VkSemaphore sem2 = VK_NULL_HANDLE;
                        VkResult rs2 = vkCreateSemaphore(dev, &sci, NULL, &sem2);
                        VkImportSemaphoreFdInfoKHR isi = {VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
                        isi.semaphore = sem2;
                        isi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
                        isi.fd = ex2.fd;
                        isi.flags = 0;
                        rs2 = pImport(dev, &isi);
                        say("check11: vkImportSemaphoreFdKHR(sync_file %d from the dma-buf) -> %s", ex2.fd, R(rs2));
                        if (rs2 == VK_SUCCESS) {
                            VkFenceCreateInfo fci3 = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                            VkFence f3 = VK_NULL_HANDLE;
                            vkCreateFence(dev, &fci3, NULL, &f3);
                            VkSubmitInfo si3 = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
                            VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
                            si3.waitSemaphoreCount = 1;
                            si3.pWaitSemaphores = &sem2;
                            si3.pWaitDstStageMask = &ws;
                            VkResult rs3 = vkQueueSubmit(queue, 1, &si3, f3);
                            say("check11: vkQueueSubmit(wait on the imported sync_file) -> %s", R(rs3));
                            if (rs3 == VK_SUCCESS) {
                                rs3 = vkWaitForFences(dev, 1, &f3, VK_TRUE, 10000000000ull);
                                say("check11: vkWaitForFences -> %s (%.1f ms)", R(rs3), now_ms() - t0);
                            }
                            vkDestroyFence(dev, f3, NULL);
                        }
                    }
                }
            }
        }
    }

    say("== RESULT mode=%s stride=%u result=%s", mode_used, stride, g_fail ? "CHECK-MISMATCH" : "PASS");
    say("== VERDICT dma-buf import+bind %s, transfer read-back %s, foreign-write sample %s, rendered-write sample %s",
        g_import_ok ? "VK_SUCCESS" : "FAILED", g_raw_ok ? "exact" : "wrong", g_foreign_ok ? "exact" : "wrong",
        g_render_ok ? "exact" : "wrong");
    char ack = 1;
    ssize_t nw = write(sfd, &ack, 1);
    say("wrote %zd bytes of ack to the sender", nw);
    close(sfd);
    vkDeviceWaitIdle(dev);
    return g_fail ? 1 : 0;
}
