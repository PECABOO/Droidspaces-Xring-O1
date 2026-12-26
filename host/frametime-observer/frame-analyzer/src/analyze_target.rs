/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2024 shadow3aaa@gitbub.com
 *
 * This file is part of frame-analyzer-ebpf.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
use std::{collections::VecDeque, ptr, time::Duration};

use frame_analyzer_ebpf_common::FrameSignal;

use crate::{FrameEvent, uprobe::UprobeHandler};

// Track the global queueBuffer cadence instead of per-buffer cadence.
// On devices with deep buffer queues, per-buffer deltas can alias to 1/N FPS.
const MIN_FRAME_NS: u64 = 1_000_000;
const MAX_FRAME_NS: u64 = 200_000_000;

pub struct AnalyzeTarget {
    pub uprobe: UprobeHandler,
    last_ktime_ns: Option<u64>,
    frametimes: VecDeque<Duration>,
}

impl AnalyzeTarget {
    pub fn new(uprobe: UprobeHandler) -> Self {
        Self {
            uprobe,
            last_ktime_ns: None,
            frametimes: VecDeque::with_capacity(144),
        }
    }

    /// Read one raw event from this target's ring buffer.
    ///
    /// The returned [`FrameEvent`] carries the unfiltered interval since the previous
    /// queueBuffer event for this PID. `interval` is `None` for the very first event.
    /// Unlike [`Self::update`], intervals `< 1 ms` and `> 200 ms` are *not* dropped.
    pub fn update_raw(&mut self) -> Option<FrameEvent> {
        let signal = {
            let mut ring = self.uprobe.ring().unwrap();
            let item = ring.next()?;
            unsafe { trans(&item) }
        };

        let interval = self.last_ktime_ns.map(|last_ns| {
            Duration::from_nanos(signal.ktime_ns.saturating_sub(last_ns))
        });

        // Keep the legacy filtered 144-frame window populated so existing
        // `Analyzer::recv` / `Analyzer::recv_timeout` callers are unaffected.
        if let Some(interval) = interval {
            let frametime_ns = u64::try_from(interval.as_nanos()).unwrap_or(u64::MAX);
            if (MIN_FRAME_NS..=MAX_FRAME_NS).contains(&frametime_ns) {
                if self.frametimes.len() >= 144 {
                    self.frametimes.pop_back();
                }
                self.frametimes.push_front(interval);
            }
        }
        self.last_ktime_ns = Some(signal.ktime_ns);

        Some(FrameEvent {
            ktime_ns: signal.ktime_ns,
            interval,
        })
    }

    /// Legacy filtered update: consumes one event and returns the newest
    /// in-range (`1 ms..=200 ms`) frametime, matching upstream behavior.
    pub fn update(&mut self) -> Option<Duration> {
        self.update_raw()?;
        self.frametimes.front().copied()
    }
}

const unsafe fn trans(buf: &[u8]) -> FrameSignal {
    unsafe { ptr::read_unaligned(buf.as_ptr().cast::<FrameSignal>()) }
}
