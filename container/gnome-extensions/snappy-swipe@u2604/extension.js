/* extension.js - snappy-swipe@u2604
 *
 * Why this exists
 * ---------------
 * GNOME Shell 50 turns a 3-finger touchpad swipe into a workspace switch via
 * WorkspaceAnimationController, built on SwipeTracker
 * (js/ui/swipeTracker.js + js/ui/workspaceAnimation.js, both inside
 * /usr/lib/gnome-shell/libshell-18.so as a GResource).
 *
 * 3-finger audit / Stage B-PC changes (zero mutter rebuild):
 *
 *  1. GNOME's TouchpadSwipeGesture divides gesture deltas by its fixed
 *     TOUCHPAD_BASE_WIDTH=400 / HEIGHT=300 and its SwipeTracker's EventHistory
 *     appends raw deltas while _getEndProgress() treats the resulting velocity
 *     as progress/ms. That unit mismatch plus a 150ms history window that can
 *     be emptied by a late END (libinput's 100ms finger-switch debounce /
 *     trailing zero-delta release ticks) makes a flick lose momentum and snap
 *     back. This extension shadows the tracker instance's _updateGesture,
 *     _getEndProgress, _endGesture and _history with a physics-consistent
 *     progress-space implementation:
 *       - progress += delta * touchpadSpeed / distance  (bridge emits
 *         geometry-derived units with 2.5x deadzone compression; default
 *         touchpadSpeed=0.4 restores exact 1:1 full-travel progress)
 *       - velocity is computed in progress/ms from nonzero motion samples
 *         only; trailing zero-delta updates and late END timestamps are
 *         clamped/ignored so a flick keeps its momentum on lift-off
 *       - flick threshold + velocity multiplier + cancel threshold are
 *         explicit settings (defaults 0.0012 progress/ms, 1.15, 0.12)
 *       - projection uses the physical decay time tau=-1/ln(0.997)=333ms
 *
 *  2. Animation pace: org.gnome.desktop.interface enable-animations must be
 *     true so workspace switches animate at all (false makes
 *     environment.js _easeAnimatableProperty() collapse the settle to 0 ms).
 *     WorkspaceAnimationController._switchWorkspaceEnd() animates with
 *     Clutter.AnimationMode.EASE_OUT_CUBIC; the default settle-ms=300 caps the
 *     stock SwipeTracker duration (100-400 ms, WINDOW_ANIMATION_TIME=250 ms)
 *     to the same standard desktop pace measured on the x86 Ubuntu 26.04
 *     GNOME 50 host. Durations already below the cap (fast flicks) are left
 *     untouched. The state snapshot keeps its 30 s timer (T35 idle-CPU safe).
 *
 *  3. Existing settle cap / interruptible switch logic is preserved.
 */

import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Gio from 'gi://Gio';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const SCHEMA_ID = 'org.gnome.shell.extensions.snappy-swipe-u2604';

// >>> TP-PURE-MATH-BEGIN
const TP_BASE_WIDTH = 400;
const TP_BASE_HEIGHT = 300;
const TP_DECEL = 0.997;
const TP_TAU_MS = -1.0 / Math.log(TP_DECEL);
const TP_ANIMATION_BASE_VELOCITY = 0.002; // progress/ms
const TP_MIN_ANIMATION_MS = 100;
const TP_MAX_ANIMATION_MS = 400;
const TP_MAX_TAIL_MS = 24;
const TP_HISTORY_WINDOW_MS = 150;
const TP_NOMINAL_FRAME_MS = 8;
const TP_STATE_SCROLLING = 1;

function tpClamp(value, min, max) {
    return Math.min(Math.max(value, min), max);
}

function tpProgressDelta(rawDelta, distance, touchpadSpeed) {
    if (!Number.isFinite(rawDelta) || !Number.isFinite(distance) ||
        distance <= 0)
        return 0;
    return rawDelta * touchpadSpeed / distance;
}

function tpProjectEndProgress(progress, velocity, bounds, threshold,
    cancelThreshold, cancelProgress, velocityMultiplier, nearestProgress) {
    if (!Number.isFinite(velocity) || Math.abs(velocity) < threshold) {
        if (Math.abs(progress - cancelProgress) < cancelThreshold)
            return cancelProgress;
        return nearestProgress;
    }
    const vEff = velocity * velocityMultiplier;
    const absV = Math.abs(vEff);
    const pos = progress + Math.sign(vEff) * absV * TP_TAU_MS;
    return tpClamp(pos, bounds[0], bounds[1]);
}

class TouchpadProgressHistory {
    constructor(getTouchpadSpeed, getBaseDistance) {
        this._getTouchpadSpeed = getTouchpadSpeed;
        this._getBaseDistance = getBaseDistance;
        this._baseDistance = TP_BASE_WIDTH;
        this._data = [];
    }

    reset() {
        this._data = [];
    }

    setBaseDistance(distance) {
        if (Number.isFinite(distance) && distance > 0)
            this._baseDistance = distance;
    }

    append(time, delta) {
        const d = Number.isFinite(delta) ? delta : 0;
        const t = Number.isFinite(time) ? time : 0;
        this._data.push({time: t, delta: d});
        if (this._data.length > 256)
            this._data.splice(0, this._data.length - 256);
    }

    _progressDelta(entry) {
        return entry.delta * this._getTouchpadSpeed() / this._baseDistance;
    }

    trim(endTime) {
        if (!this._data.length)
            return;
        let lastMotionTime = -1;
        for (let i = this._data.length - 1; i >= 0; i--) {
            if (this._progressDelta(this._data[i]) !== 0) {
                lastMotionTime = this._data[i].time;
                break;
            }
        }
        let effectiveEnd = Number.isFinite(endTime) ? endTime : 0;
        if (lastMotionTime >= 0) {
            const gap = effectiveEnd - lastMotionTime;
            // libinput only ends a swipe immediately when all fingers lift;
            // a delayed END (finger-switch debounce) sits <150ms after the
            // last motion and is clamped to a nominal tail so the 150ms
            // velocity window keeps the real motion. A genuinely stationary
            // hold (>150ms) is left alone and decays to zero velocity.
            if (gap > TP_MAX_TAIL_MS && gap <= TP_HISTORY_WINDOW_MS)
                effectiveEnd = lastMotionTime + TP_MAX_TAIL_MS;
        }
        const cutoff = effectiveEnd - TP_HISTORY_WINDOW_MS;
        let start = 0;
        while (start < this._data.length && this._data[start].time < cutoff)
            start++;
        if (start >= this._data.length)
            start = Math.max(0, this._data.length - 1);
        this._data.splice(0, start);
    }

    calculateVelocity() {
        if (!this._data.length)
            return 0;
        let first = -1;
        let last = -1;
        let sum = 0;
        let lastNonZero = -1;
        for (let i = 0; i < this._data.length; i++) {
            const p = this._progressDelta(this._data[i]);
            if (p !== 0)
                lastNonZero = i;
        }
        if (lastNonZero < 0)
            return 0;
        for (let i = 0; i <= lastNonZero; i++) {
            const p = this._progressDelta(this._data[i]);
            if (first < 0 && p === 0)
                continue;
            if (first < 0)
                first = i;
            last = i;
            sum += p;
        }
        if (first < 0)
            return 0;
        const period = this._data[last].time - this._data[first].time;
        if (period <= 0) {
            // Single motion sample (or begin+update same millisecond): treat
            // it as one nominal 125Hz frame so a short flick still has speed.
            const nonzeroCount = this._data
                .slice(first, lastNonZero + 1)
                .filter(e => this._progressDelta(e) !== 0).length;
            if (nonzeroCount <= 1)
                return sum / TP_NOMINAL_FRAME_MS;
            return sum / (nonzeroCount * TP_NOMINAL_FRAME_MS);
        }
        return sum / period;
    }
}
// <<< TP-PURE-MATH-END

export default class SnappySwipeExtension extends Extension {
    enable() {
        this._settings = this.getSettings(SCHEMA_ID);
        this._ctrl = null;
        this._saved = null;
        this._wmSignalId = 0;
        this._settingsIds = [];
        this._lastSwitchMs = 0;
        this._switches = 0;
        this._interrupts = 0;
        this._lastGnomeDuration = 0;
        this._lastAppliedDuration = 0;
        this._stageSwipes = 0;
        this._stageLastFingers = 0;
        this._stageLastPhase = -1;
        this._stageSignalId = 0;
        this._stateTimerId = 0;
        this._hooked = false;
        this._begins = 0;
        this._settleSeen = 0;
        this._capped = 0;
        this._phaseCounts = {};
        this._sampleUpdates = 0;
        this._trackerIds = [];
        this._tkBegin = 0;
        this._tkUpdate = 0;
        this._tkEnd = 0;
        this._tkProgress = 0;
        this._patchedTrackers = [];
        this._touchpadGestureTracked = 0;

        this._settingsIds = [
            this._settings.connect('changed::enabled', () => this._writeState()),
            this._settings.connect('changed::settle-ms', () => this._writeState()),
            this._settings.connect('changed::interruptible', () => this._writeState()),
            this._settings.connect('changed::rearm-on-lift', () => this._writeState()),
            this._settings.connect('changed::touchpad-speed', () => this._writeState()),
            this._settings.connect('changed::velocity-multiplier', () => this._writeState()),
            this._settings.connect('changed::cancel-threshold', () => this._writeState()),
            this._settings.connect('changed::flick-threshold', () => this._writeState()),
        ];

        this._hooked = this._install();
        if (!this._hooked) {
            this._log('workspace animation controller not available yet; '
                      + 'will not touch the shell');
            return;
        }

        /*
         * Passive observer, BUBBLE phase: the workspace tracker uses CAPTURE,
         * so this cannot influence gesture handling. It exists purely to tell
         * "the event never arrived" apart from "the tracker rejected it".
         */
        this._stageSignalId = global.stage.connect('event::touchpad',
            (actor, event) => {
                if (event.type() !== Clutter.EventType.TOUCHPAD_SWIPE)
                    return Clutter.EVENT_PROPAGATE;
                this._stageSwipes++;
                this._stageLastFingers = event.get_touchpad_gesture_finger_count();
                this._stageLastPhase = event.get_gesture_phase();
                const ph = event.get_gesture_phase();
                this._phaseCounts[ph] = (this._phaseCounts[ph] ?? 0) + 1;
                const [ddx, ddy] = event.get_gesture_motion_delta_unaccelerated();
                if (ph === 1 && this._sampleUpdates < 6) {
                    this._sampleUpdates++;
                    console.log(`[snappy-swipe] UPDATE dxu=${ddx} dyu=${ddy} ` +
                                `fingers=${event.get_touchpad_gesture_finger_count()}`);
                }
                if (this._stageSwipes % 10 === 0)
                    this._writeState();
                return Clutter.EVENT_PROPAGATE;
            });

        const wsm = global.workspace_manager;
        this._wmSignalId = wsm.connect('active-workspace-changed', () => {
            this._log(`active workspace -> ${wsm.get_active_workspace_index()}`);
            this._writeState();
        });

        this._writeState();
        /*
         * Refresh the snapshot periodically. T35 perf-trim throttles this
         * 1s timer to 30s by string match; we ship 30s directly so T35 leaves
         * it untouched and the idle cadence stays zero-added-wakeups beyond
         * one 30s snapshot.
         */
        this._stateTimerId = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 30, () => {
            this._writeState();
            return GLib.SOURCE_CONTINUE;
        });

        this._log('enabled');
    }

    disable() {
        this._remove();
        for (const entry of this._patchedTrackers) {
            try {
                entry.tracker._updateGesture = entry.origUpdateGesture;
                entry.tracker._getEndProgress = entry.origGetEndProgress;
                entry.tracker._endGesture = entry.origEndGesture;
                entry.tracker._history = entry.origHistory;
            } catch (e) {
                /* tracker already destroyed; nothing to undo */
            }
        }
        this._patchedTrackers = [];
        if (this._stateTimerId) {
            GLib.source_remove(this._stateTimerId);
            this._stateTimerId = 0;
        }
        if (this._stageSignalId) {
            global.stage.disconnect(this._stageSignalId);
            this._stageSignalId = 0;
        }
        this._hooked = false;
        this._begins = 0;
        const tk = this._ctrl ? this._ctrl._swipeTracker : null;
        if (tk && this._trackerIds) {
            this._trackerIds.forEach(id => tk.disconnect(id));
            this._trackerIds = [];
        }
        if (this._wmSignalId) {
            global.workspace_manager.disconnect(this._wmSignalId);
            this._wmSignalId = 0;
        }
        if (this._settingsIds) {
            this._settingsIds.forEach(id => this._settings.disconnect(id));
            this._settingsIds = [];
        }
        this._log('disabled');
        this._settings = null;
    }

    /* ------------------------------------------------------------------ */

    _controller() {
        const wm = Main.wm;
        if (!wm)
            return null;
        return wm._workspaceAnimation ?? null;
    }

    _touchpadSpeed() {
        if (!this._settings)
            return 0.4;
        return this._settings.get_double('touchpad-speed');
    }

    _velocityMultiplier() {
        if (!this._settings)
            return 1.15;
        return this._settings.get_double('velocity-multiplier');
    }

    _cancelThreshold() {
        if (!this._settings)
            return 0.12;
        return this._settings.get_double('cancel-threshold');
    }

    _flickThreshold() {
        if (!this._settings)
            return 0.0012;
        return this._settings.get_double('flick-threshold');
    }

    _patchTracker(tracker) {
        if (!tracker || typeof tracker._updateGesture !== 'function' ||
            typeof tracker._getEndProgress !== 'function' ||
            typeof tracker._endGesture !== 'function')
            return;
        if (this._patchedTrackers.some(e => e.tracker === tracker))
            return;

        const self = this;
        const origUpdateGesture = tracker._updateGesture;
        const origGetEndProgress = tracker._getEndProgress;
        const origEndGesture = tracker._endGesture;
        const origHistory = tracker._history;

        const isVertical = () => tracker.orientation === Clutter.Orientation.VERTICAL;
        const baseDistance = () => isVertical() ? TP_BASE_HEIGHT : TP_BASE_WIDTH;
        const history = new TouchpadProgressHistory(
            () => self._touchpadSpeed(), baseDistance);
        history.setBaseDistance(baseDistance());

        tracker._history = history;
        tracker._updateGesture = function (delta, distance) {
            if (this._state !== TP_STATE_SCROLLING)
                return;
            const dist = Number.isFinite(distance) && distance > 0
                ? distance : baseDistance();
            if (this._history && this._history.setBaseDistance)
                this._history.setBaseDistance(dist);
            const pDelta = tpProgressDelta(delta, dist, self._touchpadSpeed());
            this._progress += pDelta;
            this._progress = tpClamp(this._progress,
                ...this._getBounds(this._initialProgress));
            this.emit('update', this._progress);
        };
        tracker._getEndProgress = function (velocity, distance, isTouchpad) {
            if (!isTouchpad)
                return origGetEndProgress.call(this, velocity, distance, false);
            if (this._cancelled)
                return this._cancelProgress;
            const nearest = this._snapPoints[
                this._findClosestPoint(this._progress)];
            const v = Number.isFinite(velocity) ? velocity : 0;
            const vEff = v * self._velocityMultiplier();
            const projected = tpProjectEndProgress(
                this._progress, v,
                this._getBounds(this._initialProgress),
                self._flickThreshold(),
                self._cancelThreshold(),
                this._cancelProgress,
                self._velocityMultiplier(),
                nearest);
            if (Math.abs(v) < self._flickThreshold())
                return projected;
            const index = this._findPointForProjection(projected, vEff);
            return this._snapPoints[index];
        };
        tracker._endGesture = function (velocity, distance, isTouchpad) {
            if (this._state !== TP_STATE_SCROLLING)
                return;
            if ((this._allowedModes & Main.actionMode) === 0 || !this.enabled) {
                this._interrupt();
                return;
            }
            if (!isTouchpad) {
                origEndGesture.call(this, velocity, distance, false);
                return;
            }
            const v = Number.isFinite(velocity) ? velocity : 0;
            const endProgress = this._getEndProgress(v, distance, true);
            const vEff = v * self._velocityMultiplier();
            const delta = endProgress - this._progress;
            let duration = 0;
            if (Math.abs(delta) > 1e-6) {
                const speed = Math.max(Math.abs(vEff),
                    TP_ANIMATION_BASE_VELOCITY);
                const nPoints = Math.max(1, Math.ceil(Math.abs(delta)));
                const maxDuration = TP_MAX_ANIMATION_MS *
                    Math.log2(1 + nPoints);
                duration = tpClamp(Math.abs(delta) / speed * 3,
                    TP_MIN_ANIMATION_MS, maxDuration);
            }
            this._reset();
            this.emit('end', duration, endProgress);
        };

        this._patchedTrackers.push({
            tracker,
            origUpdateGesture,
            origGetEndProgress,
            origEndGesture,
            origHistory,
        });
    }

    /*
     * Where the cooldown actually lives
     * ---------------------------------
     * WorkspaceAnimationController binds its handlers in its constructor:
     *
     *     swipeTracker.connect('begin', this._switchWorkspaceBegin.bind(this));
     *     swipeTracker.connect('end',   this._switchWorkspaceEnd.bind(this));
     *
     * so replacing either method - on the prototype or on the instance - has no
     * effect on the already-bound copy the signal holds. We attach our own
     * handlers to the same signals. They run after GNOME's.
     */
    _install() {
        const controller = this._controller();
        if (!controller)
            return false;

        const tracker = controller._swipeTracker;
        if (!tracker)
            return false;

        const self = this;
        this._ctrl = controller;

        this._patchTracker(tracker);
        try {
            if (Main.overview?._swipeTracker)
                this._patchTracker(Main.overview._swipeTracker);
        } catch (e) {
            /* overview tracker optional */
        }

        this._trackerIds = [
            tracker.connect('begin', () => {
                self._begins++;
                /*
                 * Finish any switch that is still settling *properly* before the
                 * new gesture starts. Removing the transitions instead would be
                 * wrong: the animation's onComplete is what calls
                 * ws.activate(), so cancelling it leaves the workspace manager
                 * pointing at a switch that never completes.
                 */
                if (self._settings.get_boolean('interruptible') &&
                    controller._switchData &&
                    controller._switchData.gestureActivated) {
                    const sd = controller._switchData;
                    const group = sd.baseMonitorGroup;
                    if (group) {
                        const ws = group.findClosestWorkspace(group.progress);
                        if (ws && !ws.active)
                            ws.activate(global.get_current_time());
                    }
                    controller._finishWorkspaceSwitch(sd);
                    self._interrupts++;
                }
                /* Cap the settle on the group prototype before 'end' animates. */
                self._capSettle(controller);
            }),
            tracker.connect('update', (t, progress) => {
                self._tkUpdate++;
                self._tkProgress = progress;
            }),
            tracker.connect('end', (t, duration, endProgress) => {
                self._tkEnd++;
                self._switches++;
                self._lastGnomeDuration = duration;
                self._lastAppliedDuration = Math.min(
                    duration, self._settings.get_int('settle-ms'));
                const nowMs = GLib.get_monotonic_time() / 1000;
                const gap = self._lastSwitchMs ? nowMs - self._lastSwitchMs : -1;
                self._lastSwitchMs = nowMs;
                console.log(`[snappy-swipe] switch #${self._switches} `
                            + `gnome=${Math.round(duration)}ms `
                            + `gap=${gap < 0 ? 'first' : `${Math.round(gap)}ms`} `
                            + `endProgress=${endProgress}`);
                /*
                 * No tracker.enabled = true here: GNOME 50's
                 * _switchWorkspaceEnd does not disable the tracker, and
                 * _switchData.gestureActivated must stay coherent until the
                 * settle finishes (or is interrupted by the next 'begin').
                 * With enable-animations=true the settle runs 100-300 ms
                 * (CLUTTER_EASE_OUT_CUBIC), so _switchData stays pending until
                 * the animation's onComplete activates the workspace.
                 */
                if (self._settings.get_boolean('rearm-on-lift') &&
                    !t.enabled && !controller._switchData)
                    t.enabled = true;
            }),
        ];

        this._hooked = true;
        return true;
    }

    /*
     * Cap the settle animation. MonitorGroup is a plain St.Widget subclass and
     * its ease_property() is what _switchWorkspaceEnd() uses for each monitor,
     * including the onComplete that activates the new workspace.
     * With enable-animations=true (required for animation) this caps the
     * stock 100-400 ms velocity-dependent duration to settle-ms (default 300)
     * while leaving shorter duration values untouched.
     */
    _capSettle(controller) {
        if (this._mgProto || !this._settings.get_boolean('enabled'))
            return;

        const groups = controller._switchData?.monitors;
        if (!groups || groups.length === 0) {
            this._settleHookSkipped = (this._settleHookSkipped ?? 0) + 1;
            return;
        }

        const proto = Object.getPrototypeOf(groups[0]);
        if (typeof proto.ease_property !== 'function')
            return;

        const original = proto.ease_property;
        const self = this;

        proto.ease_property = function (prop, target, params) {
            if (self._settings && self._settings.get_boolean('enabled') &&
                prop === 'progress' && params && typeof params.duration === 'number') {
                const settle = self._settings.get_int('settle-ms');
                self._settleSeen = Math.max(self._settleSeen, params.duration);
                if (settle >= 0 && settle < params.duration) {
                    self._capped++;
                    params = {...params, duration: settle};
                }
            }
            return original.call(this, prop, target, params);
        };

        this._mgProto = proto;
        this._mgOriginal = original;
        this._settleHook = 1;
        console.log('[snappy-swipe] settle cap installed on '
                    + `${proto.constructor?.name ?? 'MonitorGroup'}.ease_property`);
    }

    /*
     * Undo everything _install()/_capSettle() did.
     */
    _remove() {
        if (this._mgProto && this._mgOriginal) {
            this._mgProto.ease_property = this._mgOriginal;
            this._mgProto = null;
            this._mgOriginal = null;
        }
        const tk = this._ctrl ? this._ctrl._swipeTracker : null;
        if (tk && this._trackerIds) {
            this._trackerIds.forEach(id => {
                try {
                    tk.disconnect(id);
                } catch (e) {
                    /* tracker already destroyed; nothing to undo */
                }
            });
        }
        this._trackerIds = [];
        this._ctrl = null;
        this._hooked = false;
    }

    _animationsEnabled() {
        try {
            const iface = new Gio.Settings({schema_id: 'org.gnome.desktop.interface'});
            return iface.get_boolean('enable-animations');
        } catch (e) {
            return null;
        }
    }

    /*
     * State file for automated verification: the journal is awkward to read
     * from outside the session, and org.gnome.Shell.Eval is disabled on
     * Ubuntu, so publish the counters on tmpfs instead.
     */
    _writeState() {
        if (!this._settings)
            return;
        try {
            const path = GLib.build_filenamev(
                [GLib.get_user_runtime_dir(), 'snappy-swipe-state.json']);
            const anims = this._animationsEnabled();
            const data = {
                enabled: this._settings.get_boolean('enabled'),
                settle_ms: this._settings.get_int('settle-ms'),
                interruptible: this._settings.get_boolean('interruptible'),
                rearm_on_lift: this._settings.get_boolean('rearm-on-lift'),
                touchpad_speed: this._touchpadSpeed(),
                velocity_multiplier: this._velocityMultiplier(),
                cancel_threshold: this._cancelThreshold(),
                flick_threshold: this._flickThreshold(),
                animations_enabled: anims,
                trackers_patched: this._patchedTrackers.length,
                switches: this._switches,
                interrupts: this._interrupts,
                last_gnome_duration_ms: Math.round(this._lastGnomeDuration),
                last_applied_duration_ms: Math.round(this._lastAppliedDuration),
                active_workspace: global.workspace_manager.get_active_workspace_index(),
                n_workspaces: global.workspace_manager.get_n_workspaces(),
                action_mode: Main.actionMode,
                overview_visible: Main.overview.visible,
                hooked: this._hooked,
                tracker_enabled: this._ctrl?._swipeTracker
                    ? this._ctrl._swipeTracker.enabled : null,
                switch_data: this._ctrl?._switchData ? 1 : 0,
                gesture_activated: this._ctrl?._switchData?.gestureActivated ? 1 : 0,
                begins: this._begins,
                stage_swipes: this._stageSwipes,
                stage_last_fingers: this._stageLastFingers,
                stage_last_phase: this._stageLastPhase,
                phase_counts: this._phaseCounts,
                settle_max_seen_ms: Math.round(this._settleSeen ?? 0),
                settle_capped: this._capped ?? 0,
                settle_hook: this._settleHook ?? 0,
                settle_hook_skipped: this._settleHookSkipped ?? 0,
                tracker_begin: this._tkBegin,
                tracker_update: this._tkUpdate,
                tracker_end: this._tkEnd,
                tracker_progress: this._tkProgress,
                sample_updates: this._sampleUpdates,
                layout_rows: global.workspace_manager.layout_rows,
            };
            GLib.file_set_contents(path, JSON.stringify(data));
        } catch (e) {
            this._log(`could not write state: ${e}`);
        }
    }

    _log(msg) {
        if (this._settings && this._settings.get_boolean('verbose'))
            console.log(`[snappy-swipe] ${msg}`);
    }
}
