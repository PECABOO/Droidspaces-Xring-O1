// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// nv12_copy.h - Optimized NV12 plane copy helper for persistent DMA-BUF
// surfaces in u2604_drv_video.cpp.
//
// Fast paths:
//   1. Single coalesced copy when src/dst strides and slice heights match and
//      planes are contiguous at offset 0.
//   2. Per-plane coalesced copy when src_stride == dst_stride (2 calls instead
//      of rows_y + rows_uv calls).
//   3. Row-by-row copy when strides differ or planes are cropped.
// On AArch64, bulk copies use an unrolled NEON vld1q_u8/vst1q_u8 loop with
// non-temporal source prefetch for large transfers.

#ifndef U2604_NV12_COPY_H
#define U2604_NV12_COPY_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace u2604 {

inline void nv12_copy_bytes(uint8_t* dst, const uint8_t* src, size_t n) {
    if (n == 0 || dst == src) {
        return;
    }
#if defined(__aarch64__)
    if (n >= 128) {
        size_t i = 0;
        const size_t vec_end = n & ~static_cast<size_t>(63);
        const bool do_prefetch = (n >= 4096);
        for (; i < vec_end; i += 64) {
            if (do_prefetch && i + 256 < vec_end) {
                __builtin_prefetch(src + i + 256, 0, 0);
            }
            const uint8x16_t v0 = vld1q_u8(src + i);
            const uint8x16_t v1 = vld1q_u8(src + i + 16);
            const uint8x16_t v2 = vld1q_u8(src + i + 32);
            const uint8x16_t v3 = vld1q_u8(src + i + 48);
            vst1q_u8(dst + i, v0);
            vst1q_u8(dst + i + 16, v1);
            vst1q_u8(dst + i + 32, v2);
            vst1q_u8(dst + i + 48, v3);
        }
        const size_t rem = n - vec_end;
        if (rem != 0) {
            std::memcpy(dst + vec_end, src + vec_end, rem);
        }
        return;
    }
#endif
    std::memcpy(dst, src, n);
}

struct Nv12CopyParams {
    const uint8_t* src = nullptr;
    size_t src_size = 0;
    uint32_t src_h = 0;
    uint32_t src_stride = 0;
    uint32_t src_slice_h = 0;
    uint32_t src_y_off = 0;
    uint32_t src_uv_off = 0;

    uint8_t* dst = nullptr;
    size_t dst_size = 0;
    uint32_t dst_stride = 0;
    uint32_t dst_slice_h = 0;
};

// Which fast path was taken (useful for unit tests & diagnostics).
enum class Nv12CopyPath {
    Failed = 0,
    CoalescedFull = 1,
    CoalescedPlanes = 2,
    RowByRow = 3,
};

inline Nv12CopyPath copy_nv12_planes(const Nv12CopyParams& p) {
    if (p.src == nullptr || p.dst == nullptr || p.src_stride == 0 ||
        p.src_slice_h == 0 || p.dst_stride == 0 || p.dst_slice_h == 0) {
        return Nv12CopyPath::Failed;
    }
    const uint64_t src_y_bytes =
        static_cast<uint64_t>(p.src_stride) * p.src_slice_h;
    const uint64_t src_uv_bytes =
        static_cast<uint64_t>(p.src_stride) * ((p.src_slice_h + 1u) / 2u);
    const uint64_t dst_y_bytes =
        static_cast<uint64_t>(p.dst_stride) * p.dst_slice_h;
    const uint64_t dst_uv_bytes =
        static_cast<uint64_t>(p.dst_stride) * ((p.dst_slice_h + 1u) / 2u);

    uint64_t src_uv = p.src_uv_off;
    if (src_uv == 0) {
        src_uv = src_y_bytes;
    }

    // Fast path 1: contiguous full frame (Y immediately followed by UV).
    if (p.src_stride == p.dst_stride && p.src_slice_h == p.dst_slice_h &&
        p.src_y_off == 0 && src_uv == src_y_bytes &&
        p.src_size >= src_y_bytes + src_uv_bytes &&
        p.dst_size >= dst_y_bytes + dst_uv_bytes) {
        nv12_copy_bytes(p.dst, p.src,
                        static_cast<size_t>(dst_y_bytes + dst_uv_bytes));
        return Nv12CopyPath::CoalescedFull;
    }

    const uint32_t rows_y =
        std::min(std::min(p.src_h, p.src_slice_h), p.dst_slice_h);
    const uint32_t rows_uv = (rows_y + 1u) / 2u;

    // Fast path 2: matching strides -> copy each plane in a single bulk call.
    if (p.src_stride == p.dst_stride) {
        const uint64_t y_copy = static_cast<uint64_t>(rows_y) * p.dst_stride;
        const uint64_t uv_copy = static_cast<uint64_t>(rows_uv) * p.dst_stride;
        if (static_cast<uint64_t>(p.src_y_off) + y_copy > p.src_size ||
            y_copy > p.dst_size ||
            src_uv + uv_copy > p.src_size ||
            dst_y_bytes + uv_copy > p.dst_size) {
            return Nv12CopyPath::Failed;
        }
        nv12_copy_bytes(p.dst, p.src + p.src_y_off, static_cast<size_t>(y_copy));
        nv12_copy_bytes(p.dst + dst_y_bytes, p.src + src_uv,
                        static_cast<size_t>(uv_copy));
        return Nv12CopyPath::CoalescedPlanes;
    }

    // Fallback: row-by-row copy for mismatched strides.
    const uint32_t row_bytes = std::min(p.src_stride, p.dst_stride);
    for (uint32_t row = 0; row < rows_y; ++row) {
        const uint64_t so = static_cast<uint64_t>(p.src_y_off) +
                            static_cast<uint64_t>(row) * p.src_stride;
        const uint64_t doff = static_cast<uint64_t>(row) * p.dst_stride;
        if (so + row_bytes > p.src_size || doff + row_bytes > p.dst_size) {
            return Nv12CopyPath::Failed;
        }
        nv12_copy_bytes(p.dst + doff, p.src + so, row_bytes);
    }
    for (uint32_t row = 0; row < rows_uv; ++row) {
        const uint64_t so = src_uv + static_cast<uint64_t>(row) * p.src_stride;
        const uint64_t doff =
            dst_y_bytes + static_cast<uint64_t>(row) * p.dst_stride;
        if (so + row_bytes > p.src_size || doff + row_bytes > p.dst_size) {
            return Nv12CopyPath::Failed;
        }
        nv12_copy_bytes(p.dst + doff, p.src + so, row_bytes);
    }
    return Nv12CopyPath::RowByRow;
}

// P010 shares the exact same 2-plane (Y + interleaved UV) memory layout as
// NV12 with 16-bit LE samples (2 bytes/pixel Y, 4 bytes/2px UV). Callers pass
// byte strides (width * 2 aligned).
inline Nv12CopyPath copy_p010_planes(const Nv12CopyParams& p) {
    return copy_nv12_planes(p);
}

}  // namespace u2604

#endif  // U2604_NV12_COPY_H
