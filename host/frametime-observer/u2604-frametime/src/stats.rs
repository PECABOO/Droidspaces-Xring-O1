// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Copyright (c) 2026 u2604-frametime contributors
 *
 * Based on frame-analyzer-ebpf (Copyright (c) 2024 shadow3aaa@gitbub.com),
 * licensed under GPL-3.0-or-later. See LICENSE and NOTICES.
 */
//! Pure frametime classification and summary statistics.
//!
//! This module has no eBPF, Android or OS dependencies so it can be unit-tested
//! on the host. All timings are processed as integer nanoseconds until the
//! final human/JSON formatting step.

use std::{collections::VecDeque, fmt::Write as _};

/// Nanoseconds in one millisecond.
pub const NS_PER_MS: u64 = 1_000_000;
/// Nanoseconds in one second, as a float for FPS math.
pub const NS_PER_SEC: f64 = 1_000_000_000.0;
/// Intervals strictly below this threshold are classified as `short_lt_1ms`.
pub const SHORT_LT_1MS_NS: u64 = 1_000_000;
/// Jank threshold for intervals strictly greater than 12 ms.
pub const JANK_GT_12MS_NS: u64 = 12_000_000;
/// Jank threshold for intervals strictly greater than 16.7 ms.
pub const JANK_GT_16_7MS_NS: u64 = 16_700_000;

/// How a raw inter-frame interval is classified.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IntervalClass {
    /// `interval < 1 ms`: too-fast/duplicate queue submissions.
    ShortLt1Ms,
    /// `1 ms <= interval <= stall_ms`: an active rendered frame.
    Active,
    /// `interval > stall_ms`: idle keepalive or stall gap.
    GapGtStall,
}

impl IntervalClass {
    /// Classify a raw interval in nanoseconds using the configured stall threshold.
    ///
    /// Boundaries are inclusive on the active side: `1 ms` and exactly
    /// `stall_ms` both count as active frames.
    #[must_use]
    pub fn classify(interval_ns: u64, stall_ms: u64) -> Self {
        let stall_ns = stall_ms.saturating_mul(NS_PER_MS);
        if interval_ns < SHORT_LT_1MS_NS {
            Self::ShortLt1Ms
        } else if interval_ns > stall_ns {
            Self::GapGtStall
        } else {
            Self::Active
        }
    }
}

/// Result of feeding one raw interval into [`Stats::observe`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Observation {
    /// The interval fell inside the warm-up window and was discarded entirely.
    DiscardedWarmup(IntervalClass),
    /// The interval was counted after warm-up.
    Counted(IntervalClass),
}

/// Configuration for [`Stats`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StatsConfig {
    /// Intervals `> stall_ms` are counted as idle/stall gaps instead of active frames.
    pub stall_ms: u64,
    /// Intervals observed in the first `warmup_ms` after the first sample are discarded.
    pub warmup_ms: u64,
    /// Maximum number of active-frame intervals kept in the bounded ring.
    pub max_samples: usize,
}

impl Default for StatsConfig {
    fn default() -> Self {
        Self {
            stall_ms: 200,
            warmup_ms: 2000,
            max_samples: 12_000,
        }
    }
}

/// A finite summary of the current stats window.
#[derive(Clone, Debug, PartialEq)]
pub struct Summary {
    pub pid: i32,
    pub package: String,
    pub duration_ms: u64,
    pub active_frames: u64,
    pub eff_fps: f64,
    pub p50_ms: f64,
    pub p95_ms: f64,
    pub p99_ms: f64,
    pub min_ms: f64,
    pub max_ms: f64,
    pub avg_ms: f64,
    pub jank_gt_12ms: u64,
    pub jank_gt_16_7ms: u64,
    pub gaps_gt_stall: u64,
    pub short_lt_1ms: u64,
    /// Intervals discarded during warm-up (informational; omitted from JSON).
    pub warmup_discarded: u64,
}

impl Summary {
    /// Render the required single-line, valid JSON summary.
    #[must_use]
    pub fn to_json_line(&self) -> String {
        format!(
            "{{\"pid\":{},\"package\":\"{}\",\"duration_ms\":{},\"active_frames\":{},\
             \"eff_fps\":{:.2},\"p50_ms\":{:.3},\"p95_ms\":{:.3},\"p99_ms\":{:.3},\
             \"min_ms\":{:.3},\"max_ms\":{:.3},\"avg_ms\":{:.3},\
             \"jank_gt_12ms\":{},\"jank_gt_16_7ms\":{},\
             \"gaps_gt_stall\":{},\"short_lt_1ms\":{}}}",
            self.pid,
            escape_json(&self.package),
            self.duration_ms,
            self.active_frames,
            self.eff_fps,
            self.p50_ms,
            self.p95_ms,
            self.p99_ms,
            self.min_ms,
            self.max_ms,
            self.avg_ms,
            self.jank_gt_12ms,
            self.jank_gt_16_7ms,
            self.gaps_gt_stall,
            self.short_lt_1ms,
        )
    }

    /// Render one periodic live telemetry line (human readable).
    #[must_use]
    pub fn to_live_line(&self) -> String {
        format!(
            "[live] t={:.1}s pid={} active={} eff_fps={:.2} p50={:.3}ms p95={:.3}ms \
             p99={:.3}ms max={:.3}ms jank>12={} jank>16.7={} gaps={} short={} warmup_discarded={}",
            self.duration_ms as f64 / 1000.0,
            self.pid,
            self.active_frames,
            self.eff_fps,
            self.p50_ms,
            self.p95_ms,
            self.p99_ms,
            self.max_ms,
            self.jank_gt_12ms,
            self.jank_gt_16_7ms,
            self.gaps_gt_stall,
            self.short_lt_1ms,
            self.warmup_discarded,
        )
    }

    /// Render the final human-readable summary line.
    #[must_use]
    pub fn to_human_line(&self) -> String {
        format!(
            "[summary] pid={} package={} duration_ms={} active_frames={} eff_fps={:.2} \
             p50_ms={:.3} p95_ms={:.3} p99_ms={:.3} min_ms={:.3} max_ms={:.3} avg_ms={:.3} \
             jank_gt_12ms={} jank_gt_16_7ms={} gaps_gt_stall={} short_lt_1ms={} \
             warmup_discarded={}",
            self.pid,
            self.package,
            self.duration_ms,
            self.active_frames,
            self.eff_fps,
            self.p50_ms,
            self.p95_ms,
            self.p99_ms,
            self.min_ms,
            self.max_ms,
            self.avg_ms,
            self.jank_gt_12ms,
            self.jank_gt_16_7ms,
            self.gaps_gt_stall,
            self.short_lt_1ms,
            self.warmup_discarded,
        )
    }
}

/// Bounded active-frame statistics accumulator.
///
/// * Active intervals (`1 ms..=stall_ms`) after warm-up are stored in a bounded
///   ring (`max_samples`). `active_frames`, `eff_fps`, percentiles, min/max/avg
///   and the two jank counters describe the active intervals retained in that
///   ring, so evictions keep every metric consistent.
/// * `short_lt_1ms` and `gaps_gt_stall` count all post-warm-up non-active
///   intervals (they need no storage).
/// * The warm-up window is anchored at the `ktime_ns` of the first observed
///   interval; intervals with `ktime_ns - first < warmup_ms` are discarded
///   before any counter is touched.
#[derive(Debug, Clone)]
pub struct Stats {
    config: StatsConfig,
    warmup_ns: u64,
    first_ktime_ns: Option<u64>,
    samples: VecDeque<u64>,
    sum_ns: u128,
    jank_gt_12ms: u64,
    jank_gt_16_7ms: u64,
    gaps_gt_stall: u64,
    short_lt_1ms: u64,
    warmup_discarded: u64,
}

impl Stats {
    /// Create an empty accumulator. `max_samples` is clamped to at least 1.
    #[must_use]
    pub fn new(config: StatsConfig) -> Self {
        let max_samples = config.max_samples.max(1);
        let config = StatsConfig {
            max_samples,
            ..config
        };
        Self {
            config,
            warmup_ns: config.warmup_ms.saturating_mul(NS_PER_MS),
            first_ktime_ns: None,
            samples: VecDeque::with_capacity(max_samples.min(12_000)),
            sum_ns: 0,
            jank_gt_12ms: 0,
            jank_gt_16_7ms: 0,
            gaps_gt_stall: 0,
            short_lt_1ms: 0,
            warmup_discarded: 0,
        }
    }

    /// Feed one raw inter-frame interval (in nanoseconds) stamped with the
    /// eBPF monotonic `ktime_ns`.
    pub fn observe(&mut self, ktime_ns: u64, interval_ns: u64) -> Observation {
        let first_ktime_ns = *self.first_ktime_ns.get_or_insert(ktime_ns);
        let class = IntervalClass::classify(interval_ns, self.config.stall_ms);

        if ktime_ns.saturating_sub(first_ktime_ns) < self.warmup_ns {
            self.warmup_discarded += 1;
            return Observation::DiscardedWarmup(class);
        }

        match class {
            IntervalClass::ShortLt1Ms => self.short_lt_1ms += 1,
            IntervalClass::GapGtStall => self.gaps_gt_stall += 1,
            IntervalClass::Active => self.push_active(interval_ns),
        }
        Observation::Counted(class)
    }

    fn push_active(&mut self, interval_ns: u64) {
        if self.samples.len() >= self.config.max_samples {
            if let Some(evicted) = self.samples.pop_front() {
                self.sum_ns -= u128::from(evicted);
                if evicted > JANK_GT_12MS_NS {
                    self.jank_gt_12ms = self.jank_gt_12ms.saturating_sub(1);
                }
                if evicted > JANK_GT_16_7MS_NS {
                    self.jank_gt_16_7ms = self.jank_gt_16_7ms.saturating_sub(1);
                }
            }
        }
        self.samples.push_back(interval_ns);
        self.sum_ns += u128::from(interval_ns);
        if interval_ns > JANK_GT_12MS_NS {
            self.jank_gt_12ms += 1;
        }
        if interval_ns > JANK_GT_16_7MS_NS {
            self.jank_gt_16_7ms += 1;
        }
    }

    /// Number of active-frame intervals currently retained.
    #[must_use]
    pub fn active_frames(&self) -> u64 {
        self.samples.len() as u64
    }

    /// Number of intervals discarded during warm-up.
    #[must_use]
    pub fn warmup_discarded(&self) -> u64 {
        self.warmup_discarded
    }

    /// Count of retained active frames strictly longer than 12 ms.
    #[must_use]
    pub fn jank_gt_12ms(&self) -> u64 {
        self.jank_gt_12ms
    }

    /// Count of retained active frames strictly longer than 16.7 ms.
    #[must_use]
    pub fn jank_gt_16_7ms(&self) -> u64 {
        self.jank_gt_16_7ms
    }

    /// Count of all post-warm-up intervals strictly longer than `stall_ms`.
    #[must_use]
    pub fn gaps_gt_stall(&self) -> u64 {
        self.gaps_gt_stall
    }

    /// Count of all post-warm-up intervals strictly shorter than 1 ms.
    #[must_use]
    pub fn short_lt_1ms(&self) -> u64 {
        self.short_lt_1ms
    }

    fn sorted_samples(&self) -> Vec<u64> {
        let mut sorted: Vec<u64> = self.samples.iter().copied().collect();
        sorted.sort_unstable();
        sorted
    }

    /// Nearest-rank percentile (`1..=100`) in milliseconds.
    ///
    /// Uses the standard nearest-rank definition: for `n` samples and
    /// percentile `p`, select the `ceil(p * n / 100)`-th smallest sample
    /// (1-based). Returns `None` when no active frames are retained.
    #[must_use]
    pub fn percentile_ms(&self, percentile: u32) -> Option<f64> {
        if self.samples.is_empty() {
            return None;
        }
        let sorted = self.sorted_samples();
        let n = sorted.len();
        let p = percentile.clamp(1, 100) as usize;
        let rank = (p * n).div_ceil(100).clamp(1, n);
        Some(sorted[rank - 1] as f64 / NS_PER_MS as f64)
    }

    /// Minimum retained active frame in milliseconds.
    #[must_use]
    pub fn min_ms(&self) -> Option<f64> {
        self.samples
            .iter()
            .copied()
            .min()
            .map(|ns| ns as f64 / NS_PER_MS as f64)
    }

    /// Maximum retained active frame in milliseconds.
    #[must_use]
    pub fn max_ms(&self) -> Option<f64> {
        self.samples
            .iter()
            .copied()
            .max()
            .map(|ns| ns as f64 / NS_PER_MS as f64)
    }

    /// Mean retained active frame in milliseconds.
    #[must_use]
    pub fn avg_ms(&self) -> Option<f64> {
        if self.samples.is_empty() {
            None
        } else {
            Some(self.sum_ns as f64 / self.samples.len() as f64 / NS_PER_MS as f64)
        }
    }

    /// Effective FPS of retained active frames: `active_frames * 1e9 / sum_ns`.
    ///
    /// Equivalently `1000 / avg_ms`; loops/stalls (`> stall_ms`) are excluded
    /// from this active-frame rate and reported separately as `gaps_gt_stall`.
    #[must_use]
    pub fn eff_fps(&self) -> f64 {
        if self.samples.is_empty() || self.sum_ns == 0 {
            0.0
        } else {
            self.samples.len() as f64 * NS_PER_SEC / self.sum_ns as f64
        }
    }

    /// Build a [`Summary`] snapshot. Missing values (no active frames) are `0.0`.
    #[must_use]
    pub fn summary(
        &self,
        pid: i32,
        package: impl Into<String>,
        duration_ms: u64,
    ) -> Summary {
        Summary {
            pid,
            package: package.into(),
            duration_ms,
            active_frames: self.active_frames(),
            eff_fps: self.eff_fps(),
            p50_ms: self.percentile_ms(50).unwrap_or(0.0),
            p95_ms: self.percentile_ms(95).unwrap_or(0.0),
            p99_ms: self.percentile_ms(99).unwrap_or(0.0),
            min_ms: self.min_ms().unwrap_or(0.0),
            max_ms: self.max_ms().unwrap_or(0.0),
            avg_ms: self.avg_ms().unwrap_or(0.0),
            jank_gt_12ms: self.jank_gt_12ms(),
            jank_gt_16_7ms: self.jank_gt_16_7ms(),
            gaps_gt_stall: self.gaps_gt_stall(),
            short_lt_1ms: self.short_lt_1ms(),
            warmup_discarded: self.warmup_discarded(),
        }
    }
}

fn escape_json(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    for ch in input.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => {
                let _ = write!(out, "\\u{:04x}", c as u32);
            }
            c => out.push(c),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn approx(actual: f64, expected: f64) {
        assert!(
            (actual - expected).abs() < 1e-9,
            "expected {expected}, got {actual}"
        );
    }

    #[test]
    fn percentiles_min_max_avg_eff_fps_on_120hz_with_jank_spikes() {
        // 96 frames at ~120 Hz (8.333 ms) and 4 jank spikes (12.5, 12.5, 17, 25 ms).
        let intervals_ns: Vec<u64> = std::iter::repeat_n(8_333_333_u64, 96)
            .chain([12_500_000, 12_500_000, 17_000_000, 25_000_000])
            .collect();
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 1000,
        });
        let mut t = 1_000_000_000_u64;
        for interval in &intervals_ns {
            t += *interval;
            assert_eq!(
                stats.observe(t, *interval),
                Observation::Counted(IntervalClass::Active)
            );
        }

        assert_eq!(stats.active_frames(), 100);
        assert_eq!(stats.warmup_discarded(), 0);

        // Sorted: indices 0..=95 => 8_333_333; 96,97 => 12_500_000;
        // 98 => 17_000_000; 99 => 25_000_000.
        // Nearest-rank: rank(p) = ceil(p * 100 / 100) = p.
        approx(stats.percentile_ms(50).unwrap(), 8_333_333.0 / 1e6);
        approx(stats.percentile_ms(95).unwrap(), 8_333_333.0 / 1e6);
        approx(stats.percentile_ms(99).unwrap(), 17_000_000.0 / 1e6);
        approx(stats.min_ms().unwrap(), 8.333333);
        approx(stats.max_ms().unwrap(), 25.0);

        let sum_ns: u128 = intervals_ns.iter().map(|v| u128::from(*v)).sum();
        let expected_avg = sum_ns as f64 / 100.0 / 1e6;
        approx(stats.avg_ms().unwrap(), expected_avg);
        let expected_fps = 100.0 * 1_000_000_000.0 / sum_ns as f64;
        approx(stats.eff_fps(), expected_fps);
        assert!((stats.eff_fps() - 115.340_258_005_638_13).abs() < 1e-9);

        assert_eq!(stats.jank_gt_12ms(), 4);
        assert_eq!(stats.jank_gt_16_7ms(), 2);
        assert_eq!(stats.gaps_gt_stall(), 0);
        assert_eq!(stats.short_lt_1ms(), 0);
    }

    #[test]
    fn percentiles_are_exact_nearest_rank_on_1_to_100ms() {
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 1000,
        });
        let mut t = 0_u64;
        // Insert in descending order to prove sorting happens.
        for ms in (1..=100_u64).rev() {
            t += ms * NS_PER_MS;
            stats.observe(t, ms * NS_PER_MS);
        }
        assert_eq!(stats.active_frames(), 100);
        approx(stats.percentile_ms(50).unwrap(), 50.0);
        approx(stats.percentile_ms(95).unwrap(), 95.0);
        approx(stats.percentile_ms(99).unwrap(), 99.0);
        approx(stats.percentile_ms(100).unwrap(), 100.0);
        approx(stats.percentile_ms(1).unwrap(), 1.0);
        approx(stats.min_ms().unwrap(), 1.0);
        approx(stats.max_ms().unwrap(), 100.0);
        approx(stats.avg_ms().unwrap(), 50.5);
        approx(stats.eff_fps(), 100.0 * 1000.0 / 5050.0);
    }

    #[test]
    fn gap_classification_boundaries() {
        assert_eq!(IntervalClass::classify(0, 200), IntervalClass::ShortLt1Ms);
        assert_eq!(
            IntervalClass::classify(999_999, 200),
            IntervalClass::ShortLt1Ms
        );
        assert_eq!(IntervalClass::classify(1_000_000, 200), IntervalClass::Active);
        assert_eq!(IntervalClass::classify(8_333_333, 200), IntervalClass::Active);
        assert_eq!(
            IntervalClass::classify(200_000_000, 200),
            IntervalClass::Active
        );
        assert_eq!(
            IntervalClass::classify(200_000_001, 200),
            IntervalClass::GapGtStall
        );
        assert_eq!(
            IntervalClass::classify(1_000_000_000, 200),
            IntervalClass::GapGtStall
        );

        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 100,
        });
        let inputs = [
            500_000_u64,     // short
            1_000_000,       // active
            8_333_333,       // active
            200_000_000,     // active (exact stall boundary)
            200_000_001,     // gap
            1_000_000_000,   // gap
            0,               // short
        ];
        let mut t = 0_u64;
        for input in inputs {
            t += input.max(1);
            stats.observe(t, input);
        }
        assert_eq!(stats.short_lt_1ms(), 2);
        assert_eq!(stats.active_frames(), 3);
        assert_eq!(stats.gaps_gt_stall(), 2);
        approx(stats.min_ms().unwrap(), 1.0);
        approx(stats.max_ms().unwrap(), 200.0);
        approx(
            stats.avg_ms().unwrap(),
            (1_000_000.0 + 8_333_333.0 + 200_000_000.0) / 3.0 / 1e6,
        );
    }

    #[test]
    fn jank_counters_are_strict_and_only_cover_active_frames() {
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 100,
        });
        let inputs = [
            12_000_000_u64, // not > 12 ms
            12_000_001,     // > 12 ms
            16_700_000,     // not > 16.7 ms
            16_700_001,     // > 12 and > 16.7 ms
            200_000_000,    // active, > 16.7 ms
            250_000_000,    // gap: excluded from jank counters
            500_000,        // short: excluded
        ];
        let mut t = 0_u64;
        for input in inputs {
            t += input.max(1);
            stats.observe(t, input);
        }
        assert_eq!(stats.active_frames(), 5);
        assert_eq!(stats.jank_gt_12ms(), 4);
        assert_eq!(stats.jank_gt_16_7ms(), 2);
        assert_eq!(stats.gaps_gt_stall(), 1);
        assert_eq!(stats.short_lt_1ms(), 1);
    }

    #[test]
    fn warmup_window_discards_initial_burst_without_touching_counters() {
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 200,
            max_samples: 100,
        });
        let t0 = 5_000_000_000_u64;
        // Within warm-up: short, active, and huge gap all discarded.
        assert_eq!(
            stats.observe(t0, 500_000),
            Observation::DiscardedWarmup(IntervalClass::ShortLt1Ms)
        );
        assert_eq!(
            stats.observe(t0 + 100_000_000, 8_333_333),
            Observation::DiscardedWarmup(IntervalClass::Active)
        );
        assert_eq!(
            stats.observe(t0 + 199_999_999, 500_000_000),
            Observation::DiscardedWarmup(IntervalClass::GapGtStall)
        );
        assert_eq!(stats.active_frames(), 0);
        assert_eq!(stats.short_lt_1ms(), 0);
        assert_eq!(stats.gaps_gt_stall(), 0);
        assert_eq!(stats.jank_gt_12ms(), 0);
        assert_eq!(stats.warmup_discarded(), 3);

        // Exactly at warm-up boundary: counted.
        assert_eq!(
            stats.observe(t0 + 200_000_000, 8_333_333),
            Observation::Counted(IntervalClass::Active)
        );
        assert_eq!(
            stats.observe(t0 + 210_000_000, 1_000_000_000),
            Observation::Counted(IntervalClass::GapGtStall)
        );
        assert_eq!(
            stats.observe(t0 + 220_000_000, 250_000),
            Observation::Counted(IntervalClass::ShortLt1Ms)
        );
        assert_eq!(stats.active_frames(), 1);
        assert_eq!(stats.warmup_discarded(), 3);
        assert_eq!(stats.gaps_gt_stall(), 1);
        assert_eq!(stats.short_lt_1ms(), 1);
    }

    #[test]
    fn zero_warmup_counts_from_first_observation() {
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 10,
        });
        assert_eq!(
            stats.observe(123, 8_333_333),
            Observation::Counted(IntervalClass::Active)
        );
        assert_eq!(stats.active_frames(), 1);
        assert_eq!(stats.warmup_discarded(), 0);
    }

    #[test]
    fn bounded_ring_evicts_oldest_and_keeps_metrics_consistent() {
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 3,
        });
        let inputs = [1_000_000_u64, 25_000_000, 2_000_000, 3_000_000, 4_000_000];
        let mut t = 0_u64;
        for input in inputs {
            t += input;
            stats.observe(t, input);
        }
        // Ring retains the last three active inputs: 2, 3 and 4 ms.
        assert_eq!(stats.active_frames(), 3);
        approx(stats.min_ms().unwrap(), 2.0);
        approx(stats.max_ms().unwrap(), 4.0);
        approx(stats.avg_ms().unwrap(), 3.0);
        approx(stats.eff_fps(), 1000.0 / 3.0);
        // The 25 ms jank sample was evicted.
        assert_eq!(stats.jank_gt_12ms(), 0);
        assert_eq!(stats.jank_gt_16_7ms(), 0);

        // Push another jank frame and verify counters track the ring window.
        stats.observe(t + 20_000_000, 20_000_000);
        assert_eq!(stats.active_frames(), 3);
        approx(stats.min_ms().unwrap(), 3.0);
        approx(stats.max_ms().unwrap(), 20.0);
        assert_eq!(stats.jank_gt_12ms(), 1);
        assert_eq!(stats.jank_gt_16_7ms(), 1);
    }

    #[test]
    fn json_and_human_summaries_have_required_fields() {
        let mut stats = Stats::new(StatsConfig {
            stall_ms: 200,
            warmup_ms: 0,
            max_samples: 1000,
        });
        let mut t = 0_u64;
        for _ in 0..120 {
            t += 8_333_333;
            stats.observe(t, 8_333_333);
        }
        t += 500_000_000;
        stats.observe(t, 500_000_000);
        t += 500_000;
        stats.observe(t, 500_000);

        let summary = stats.summary(4321, "com.anland.consumer", 30_000);
        let json = summary.to_json_line();
        assert!(json.starts_with('{'));
        assert!(json.ends_with('}'));
        assert!(!json.contains('\n'));
        for key in [
            "\"pid\":4321",
            "\"package\":\"com.anland.consumer\"",
            "\"duration_ms\":30000",
            "\"active_frames\":120",
            "\"eff_fps\":120.00",
            "\"p50_ms\":8.333",
            "\"p95_ms\":8.333",
            "\"p99_ms\":8.333",
            "\"min_ms\":8.333",
            "\"max_ms\":8.333",
            "\"avg_ms\":8.333",
            "\"jank_gt_12ms\":0",
            "\"jank_gt_16_7ms\":0",
            "\"gaps_gt_stall\":1",
            "\"short_lt_1ms\":1",
        ] {
            assert!(json.contains(key), "missing {key} in {json}");
        }
        let live = summary.to_live_line();
        assert!(live.starts_with("[live]"));
        assert!(live.contains("eff_fps=120.00"));
        let human = summary.to_human_line();
        assert!(human.starts_with("[summary]"));
        assert!(human.contains("gaps_gt_stall=1"));
    }

    #[test]
    fn empty_summary_is_finite_and_zeroed() {
        let stats = Stats::new(StatsConfig::default());
        let summary = stats.summary(1, "pkg", 1000);
        assert_eq!(summary.active_frames, 0);
        assert_eq!(summary.eff_fps, 0.0);
        assert_eq!(summary.p50_ms, 0.0);
        assert_eq!(summary.p95_ms, 0.0);
        assert_eq!(summary.p99_ms, 0.0);
        assert_eq!(summary.min_ms, 0.0);
        assert_eq!(summary.max_ms, 0.0);
        assert_eq!(summary.avg_ms, 0.0);
        let json = summary.to_json_line();
        assert!(json.contains("\"eff_fps\":0.00"));
        assert!(!json.contains("NaN"));
        assert!(!json.contains("inf"));
    }

    #[test]
    fn json_escapes_package_string() {
        let stats = Stats::new(StatsConfig::default());
        let json = stats
            .summary(1, "weird\"pkg\\name\n", 0)
            .to_json_line();
        assert!(json.contains("\"package\":\"weird\\\"pkg\\\\name\\n\""));
        assert!(!json.contains('\n'));
    }
}
