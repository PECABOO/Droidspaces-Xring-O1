/* Wire header of the dma-buf import test: one fixed-size struct plus one fd over SCM_RIGHTS.
 * Shared verbatim by the bionic sender and the glibc importer. */
#ifndef VKDB_PROTO_H
#define VKDB_PROTO_H

#include <stdint.h>

#define VKDB_MAGIC   0x42444b56u /* "VKDB" */
#define VKDB_VERSION 1u

/* memory layout of the buffer, as the importer will assume it */
#define VKDB_FORMAT_BGRA8_UNORM 44u           /* VK_FORMAT_B8G8R8A8_UNORM */
#define VKDB_FOURCC_ARGB8888    0x34325241u   /* DRM_FORMAT_ARGB8888 = 'AR24' (bytes B,G,R,A) */

#define VKDB_PATTERN_GRADIENT 1u

#define VKDB_HEAP_SYSTEM          0u
#define VKDB_HEAP_SYSTEM_UNCACHED 1u

struct vkdb_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t stride;   /* bytes per row the pattern was written with */
    uint32_t size;     /* dma-buf size in bytes */
    uint32_t format;   /* VKDB_FORMAT_* */
    uint32_t fourcc;   /* VKDB_FOURCC_* */
    uint32_t heap;     /* VKDB_HEAP_* */
    uint32_t pattern;  /* VKDB_PATTERN_* */
    uint32_t reserved[6];
};

/* pattern definition, shared so both sides compute the same bytes:
 *   b = x * 255 / (w - 1)   (0 .. 255 across the row)
 *   g = y * 255 / (h - 1)   (0 .. 255 down the column)
 *   r = 0x40
 *   a = 0xff
 * plus the pad bytes of a row (stride - 4*width) set to 0x7f, so a wrong pitch shows up. */
static inline void vkdb_pattern_px(uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint8_t out[4])
{
    uint32_t b = w > 1 ? (x * 255u) / (w - 1u) : 0u;
    uint32_t g = h > 1 ? (y * 255u) / (h - 1u) : 0u;
    out[0] = (uint8_t)b;
    out[1] = (uint8_t)g;
    out[2] = 0x40;
    out[3] = 0xff;
}

#endif
