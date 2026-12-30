/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_ft_proto.h — Compact fixed-size AF_UNIX SOCK_DGRAM telemetry packet
 * sent by u2604-frametime (eBPF queueBuffer observer) to u2604-gpufreq-boostd.
 *
 * Wire format is native little-endian (x86_64 & aarch64), naturally aligned,
 * exactly 40 bytes with zero implicit padding.
 */
#ifndef U2604_FT_PROTO_H
#define U2604_FT_PROTO_H

#include <stdint.h>

#define U2604_FT_MAGIC       0x54463455U /* "U4FT" LE */
#define U2604_FT_VERSION     1U

#define U2604_FT_FLAG_IDLE   (1U << 0)
#define U2604_FT_FLAG_STALL  (1U << 1)

#define U2604_FT_DEFAULT_SOCK "/data/adb/u2604-mali-host/frametime.sock"
#define U2604_FT_STALE_MS     1500ULL
#define U2604_FT_MIN_BUDGET_US 1000U
#define U2604_FT_MAX_BUDGET_US 200000U

struct u2604_ft_packet_v1 {
    uint32_t magic;              /* offset  0: U2604_FT_MAGIC */
    uint16_t version;            /* offset  4: U2604_FT_VERSION */
    uint16_t flags;              /* offset  6: U2604_FT_FLAG_* */
    uint64_t mono_ns;            /* offset  8: sender CLOCK_MONOTONIC ns */
    uint32_t target_period_us;   /* offset 16: e.g. 8333 for 120 Hz */
    uint32_t p50_us;             /* offset 20: window p50 frame time (us) */
    uint32_t p95_us;             /* offset 24: window p95 frame time (us) */
    uint32_t max_us;             /* offset 28: window max frame time (us) */
    uint16_t window_frames;      /* offset 32: active frames in window */
    uint16_t over_budget_frames; /* offset 34: frames > target_period_us */
    uint16_t consecutive_over;   /* offset 36: trailing over-budget streak */
    uint16_t reserved;           /* offset 38: must be 0 */
};

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct u2604_ft_packet_v1) == 40,
               "u2604_ft_packet_v1 must be exactly 40 bytes");
#endif

#endif /* U2604_FT_PROTO_H */
