// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Copyright (c) 2026 u2604-frametime contributors
 *
 * Based on frame-analyzer-ebpf (Copyright (c) 2024 shadow3aaa@gitbub.com),
 * licensed under GPL-3.0-or-later. See LICENSE and NOTICES.
 *
 * Non-blocking AF_UNIX SOCK_DGRAM telemetry sender for u2604-gpufreq-boostd
 * (T85: frame-time driven DVFS). Silently drops packets if the daemon is
 * absent or busy so the observer never blocks or crashes.
 */

use std::{
    collections::VecDeque,
    os::unix::net::UnixDatagram,
    path::{Path, PathBuf},
};

pub const FT_MAGIC: u32 = 0x5446_3455; // "U4FT" LE
pub const FT_VERSION: u16 = 1;
pub const FT_FLAG_IDLE: u16 = 1 << 0;
pub const FT_FLAG_STALL: u16 = 1 << 1;

pub const DEFAULT_BUDGET_US: u32 = 8_333;
pub const DEFAULT_WINDOW_FRAMES: usize = 6;
pub const MIN_BUDGET_US: u32 = 1_000;
pub const MAX_BUDGET_US: u32 = 200_000;

/// Fixed-size 40-byte little-endian C-ABI packet matching `struct u2604_ft_packet_v1`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FtPacketV1 {
    pub magic: u32,
    pub version: u16,
    pub flags: u16,
    pub mono_ns: u64,
    pub target_period_us: u32,
    pub p50_us: u32,
    pub p95_us: u32,
    pub max_us: u32,
    pub window_frames: u16,
    pub over_budget_frames: u16,
    pub consecutive_over: u16,
    pub reserved: u16,
}

const _: () = assert!(std::mem::size_of::<FtPacketV1>() == 40);

impl FtPacketV1 {
    /// Serialize into canonical 40-byte little-endian wire layout.
    #[must_use]
    pub fn to_le_bytes(&self) -> [u8; 40] {
        let mut buf = [0u8; 40];
        buf[0..4].copy_from_slice(&self.magic.to_le_bytes());
        buf[4..6].copy_from_slice(&self.version.to_le_bytes());
        buf[6..8].copy_from_slice(&self.flags.to_le_bytes());
        buf[8..16].copy_from_slice(&self.mono_ns.to_le_bytes());
        buf[16..20].copy_from_slice(&self.target_period_us.to_le_bytes());
        buf[20..24].copy_from_slice(&self.p50_us.to_le_bytes());
        buf[24..28].copy_from_slice(&self.p95_us.to_le_bytes());
        buf[28..32].copy_from_slice(&self.max_us.to_le_bytes());
        buf[32..34].copy_from_slice(&self.window_frames.to_le_bytes());
        buf[34..36].copy_from_slice(&self.over_budget_frames.to_le_bytes());
        buf[36..38].copy_from_slice(&self.consecutive_over.to_le_bytes());
        buf[38..40].copy_from_slice(&self.reserved.to_le_bytes());
        buf
    }
}

/// Sliding frame-time window that emits compact DVFS telemetry packets.
///
/// Emits on every full `window_frames` batch, or immediately when:
/// * `consecutive_over >= 2`, or
/// * a single active frame exceeds `1.5 * target_period_us`.
#[derive(Debug, Clone)]
pub struct TelemetryWindow {
    window_size: usize,
    budget_us: u32,
    samples_us: VecDeque<u32>,
    consecutive_over: u16,
    frames_since_emit: usize,
    active_since_idle: bool,
}

impl TelemetryWindow {
    #[must_use]
    pub fn new(window_size: usize, budget_us: u32) -> Self {
        let window_size = window_size.max(1);
        let budget_us = budget_us.clamp(MIN_BUDGET_US, MAX_BUDGET_US);
        Self {
            window_size,
            budget_us,
            samples_us: VecDeque::with_capacity(window_size),
            consecutive_over: 0,
            frames_since_emit: 0,
            active_since_idle: false,
        }
    }

    #[must_use]
    pub fn has_unreported_activity(&self) -> bool {
        self.active_since_idle
    }

    /// Record one active frame interval (in nanoseconds).
    /// Returns `Some(packet)` when a telemetry packet should be sent now.
    pub fn push_active(&mut self, mono_ns: u64, interval_ns: u64) -> Option<FtPacketV1> {
        let us = u32::try_from(interval_ns / 1_000).unwrap_or(u32::MAX);
        if us > self.budget_us {
            self.consecutive_over = self.consecutive_over.saturating_add(1);
        } else {
            self.consecutive_over = 0;
        }

        if self.samples_us.len() >= self.window_size {
            self.samples_us.pop_front();
        }
        self.samples_us.push_back(us);
        self.frames_since_emit = self.frames_since_emit.saturating_add(1);
        self.active_since_idle = true;

        let single_spike = u64::from(us) * 2 > u64::from(self.budget_us) * 3;
        let urgent = self.consecutive_over >= 2 || single_spike;
        let batch_ready = self.frames_since_emit >= self.window_size;

        if !(urgent || batch_ready) {
            return None;
        }

        self.frames_since_emit = 0;
        let mut sorted: Vec<u32> = self.samples_us.iter().copied().collect();
        sorted.sort_unstable();
        let n = sorted.len();
        let p50_us = sorted[(50 * n).div_ceil(100).clamp(1, n) - 1];
        let p95_us = sorted[(95 * n).div_ceil(100).clamp(1, n) - 1];
        let max_us = *sorted.last().unwrap_or(&0);
        let over_budget_frames = self
            .samples_us
            .iter()
            .filter(|&&v| v > self.budget_us)
            .count()
            .min(u16::MAX as usize) as u16;

        let severe_spike = u64::from(max_us) * 10 > u64::from(self.budget_us) * 18;
        let mut flags = 0u16;
        if self.consecutive_over >= 4 || severe_spike {
            flags |= FT_FLAG_STALL;
        }

        Some(FtPacketV1 {
            magic: FT_MAGIC,
            version: FT_VERSION,
            flags,
            mono_ns,
            target_period_us: self.budget_us,
            p50_us,
            p95_us,
            max_us,
            window_frames: n.min(u16::MAX as usize) as u16,
            over_budget_frames,
            consecutive_over: self.consecutive_over,
            reserved: 0,
        })
    }

    /// Build an idle notification packet and reset transient streak state.
    pub fn make_idle_packet(&mut self, mono_ns: u64) -> FtPacketV1 {
        self.samples_us.clear();
        self.consecutive_over = 0;
        self.frames_since_emit = 0;
        self.active_since_idle = false;
        FtPacketV1 {
            magic: FT_MAGIC,
            version: FT_VERSION,
            flags: FT_FLAG_IDLE,
            mono_ns,
            target_period_us: self.budget_us,
            p50_us: 0,
            p95_us: 0,
            max_us: 0,
            window_frames: 0,
            over_budget_frames: 0,
            consecutive_over: 0,
            reserved: 0,
        }
    }
}

/// Non-blocking Unix datagram sender that silently ignores transient receiver errors.
pub struct TelemetrySender {
    sock: UnixDatagram,
    dest: PathBuf,
}

impl TelemetrySender {
    /// Open an unbound non-blocking `AF_UNIX` `SOCK_DGRAM` socket targeting `dest`.
    pub fn new(dest: impl AsRef<Path>) -> std::io::Result<Self> {
        let sock = UnixDatagram::unbound()?;
        sock.set_nonblocking(true)?;
        Ok(Self {
            sock,
            dest: dest.as_ref().to_path_buf(),
        })
    }

    /// Send a packet without blocking. All socket errors (`WouldBlock`, `NotFound`,
    /// `ConnectionRefused`, etc.) are silently ignored so the observer never stalls.
    pub fn send_packet(&self, pkt: &FtPacketV1) {
        let bytes = pkt.to_le_bytes();
        let _ = self.sock.send_to(&bytes, &self.dest);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{Duration, SystemTime, UNIX_EPOCH};

    #[test]
    fn packet_wire_layout_is_40_bytes_le() {
        let pkt = FtPacketV1 {
            magic: FT_MAGIC,
            version: FT_VERSION,
            flags: FT_FLAG_STALL,
            mono_ns: 0x0102_0304_0506_0708,
            target_period_us: 8_333,
            p50_us: 8_100,
            p95_us: 12_500,
            max_us: 18_000,
            window_frames: 6,
            over_budget_frames: 3,
            consecutive_over: 2,
            reserved: 0,
        };
        let b = pkt.to_le_bytes();
        assert_eq!(b.len(), 40);
        assert_eq!(&b[0..4], b"U4FT");
        assert_eq!(u16::from_le_bytes([b[4], b[5]]), 1);
        assert_eq!(u16::from_le_bytes([b[6], b[7]]), FT_FLAG_STALL);
        assert_eq!(
            u64::from_le_bytes(b[8..16].try_into().unwrap()),
            0x0102_0304_0506_0708
        );
        assert_eq!(u32::from_le_bytes(b[16..20].try_into().unwrap()), 8_333);
        assert_eq!(u32::from_le_bytes(b[20..24].try_into().unwrap()), 8_100);
        assert_eq!(u32::from_le_bytes(b[24..28].try_into().unwrap()), 12_500);
        assert_eq!(u32::from_le_bytes(b[28..32].try_into().unwrap()), 18_000);
        assert_eq!(u16::from_le_bytes([b[32], b[33]]), 6);
        assert_eq!(u16::from_le_bytes([b[34], b[35]]), 3);
        assert_eq!(u16::from_le_bytes([b[36], b[37]]), 2);
        assert_eq!(u16::from_le_bytes([b[38], b[39]]), 0);
    }

    #[test]
    fn window_emits_on_full_batch_and_immediate_triggers() {
        let mut w = TelemetryWindow::new(6, 8_333);
        // 5 normal frames -> no emit yet
        for i in 1..=5u64 {
            assert!(w.push_active(i * 8_000_000, 8_000_000).is_none());
        }
        // 6th normal frame -> batch emit
        let pkt = w.push_active(48_000_000, 8_000_000).expect("batch emit");
        assert_eq!(pkt.window_frames, 6);
        assert_eq!(pkt.over_budget_frames, 0);
        assert_eq!(pkt.consecutive_over, 0);
        assert_eq!(pkt.p95_us, 8_000);
        assert_eq!(pkt.flags, 0);

        // Single mild over-budget frame (< 1.5x) -> wait
        assert!(w.push_active(58_000_000, 10_000_000).is_none());
        // 2nd consecutive mild over-budget -> immediate emit WITHOUT FT_FLAG_STALL (hits BOOST_MED)
        let pkt2 = w.push_active(68_000_000, 10_000_000).expect("consecutive over");
        assert_eq!(pkt2.consecutive_over, 2);
        assert_eq!(pkt2.over_budget_frames, 2);
        assert_eq!(pkt2.flags & FT_FLAG_STALL, 0);

        // 3rd consecutive mild over-budget -> still no FT_FLAG_STALL
        let pkt2b = w.push_active(78_000_000, 10_000_000).expect("3 consecutive over");
        assert_eq!(pkt2b.consecutive_over, 3);
        assert_eq!(pkt2b.flags & FT_FLAG_STALL, 0);

        // 4th consecutive mild over-budget -> sets FT_FLAG_STALL (sustained stall)
        let pkt2c = w.push_active(88_000_000, 10_000_000).expect("4 consecutive over");
        assert_eq!(pkt2c.consecutive_over, 4);
        assert_ne!(pkt2c.flags & FT_FLAG_STALL, 0);

        // Normal frame resets consecutive_over
        assert!(w.push_active(96_000_000, 7_500_000).is_none());
        // Single severe spike (> 1.8x budget = 14,999 us) -> immediate emit with FT_FLAG_STALL
        let pkt3 = w.push_active(112_000_000, 16_000_000).expect("spike emit");
        assert_eq!(pkt3.max_us, 16_000);
        assert_eq!(pkt3.consecutive_over, 1);
        assert_ne!(pkt3.flags & FT_FLAG_STALL, 0);
    }

    #[test]
    fn idle_packet_clears_state() {
        let mut w = TelemetryWindow::new(6, 8_333);
        assert!(w.push_active(10_000_000, 10_000_000).is_none());
        assert!(w.has_unreported_activity());
        let idle = w.make_idle_packet(20_000_000);
        assert_eq!(idle.flags, FT_FLAG_IDLE);
        assert_eq!(idle.window_frames, 0);
        assert_eq!(idle.consecutive_over, 0);
        assert!(!w.has_unreported_activity());
    }

    #[test]
    fn sender_delivers_dgram_and_ignores_missing_peer() {
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!("u2604-ft-test-{}-{stamp}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let sock_path = dir.join("frametime.sock");

        // Missing peer must be silently ignored.
        let sender = TelemetrySender::new(&sock_path).unwrap();
        let pkt = FtPacketV1 {
            magic: FT_MAGIC,
            version: FT_VERSION,
            target_period_us: 8_333,
            p50_us: 8_000,
            p95_us: 8_200,
            max_us: 8_300,
            window_frames: 6,
            ..Default::default()
        };
        sender.send_packet(&pkt);

        // Live peer receives exact 40-byte payload.
        let rx = UnixDatagram::bind(&sock_path).unwrap();
        rx.set_read_timeout(Some(Duration::from_millis(500))).unwrap();
        sender.send_packet(&pkt);
        let mut buf = [0u8; 128];
        let (n, _) = rx.recv_from(&mut buf).unwrap();
        assert_eq!(n, 40);
        assert_eq!(&buf[0..40], &pkt.to_le_bytes());

        let _ = std::fs::remove_dir_all(&dir);
    }
}
