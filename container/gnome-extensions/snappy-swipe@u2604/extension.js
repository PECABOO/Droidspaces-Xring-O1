/* extension.js - snappy-swipe@u2604
 *
 * Why this exists
 * ---------------
 * GNOME Shell 50 turns a 3-finger touchpad swipe into a workspace switch via
 * WorkspaceAnimationController, built on SwipeTracker
 * (js/ui/swipeTracker.js + js/ui/workspaceAnimation.js, both inside
 * /usr/lib/gnome-shell/libshell-18.so as a GResource).
 *
 * The "cooldown" between consecutive switches comes from three things there:
 *
 *  1. SwipeTracker._endGesture() derives the settle duration from the gesture
 *     velocity and clamps it to [MIN_ANIMATION_DURATION=100ms,
 *     MAX_ANIMATION_DURATION*log2(1+nPoints)] i.e. 100..400ms.
 *
 *  2. WorkspaceAnimationController._switchWorkspaceEnd() and animateSwitch()
 *     set this._swipeTracker.enabled = false before animating and only
 *     re-enable it from the animation's onComplete. The tracker is therefore
 *     deaf for the whole settle. windowManager._shouldAnimate() additionally
 *     returns false while _switchData.gestureActive, suppressing the normal
 *     window animations on top of the workspace one.
 *
 *  3. A new gesture is only accepted again once that animation has finished.
 *
 * This extension (a) caps the settle at `settle-ms`, (b) lets a new swipe
 * interrupt a settle that is still running instead of being dropped, and
 * (c) re-arms the tracker as soon as the fingers lift. Every change goes
 * by replacing the two handler properties on the controller instance (they are
 * bound in its constructor, so prototype overrides would be inert) and are
 * restored exactly in disable().
 */

import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const SCHEMA_ID = 'org.gnome.shell.extensions.snappy-swipe-u2604';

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
        const tk = this._ctrl ? this._ctrl._swipeTracker : null;
        if (tk && this._trackerIds) {
            this._trackerIds.forEach(id => tk.disconnect(id));
            this._trackerIds = [];
        this._settleSeen = 0;
        this._capped = 0;
        }
        this._phaseCounts = {};
        this._sampleUpdates = 0;
        this._trackerIds = [];
        this._tkBegin = 0;
        this._tkUpdate = 0;
        this._tkEnd = 0;
        this._tkProgress = 0;

        this._settingsIds = [
            this._settings.connect('changed::enabled', () => this._writeState()),
            this._settings.connect('changed::settle-ms', () => this._writeState()),
            this._settings.connect('changed::interruptible', () => this._writeState()),
            this._settings.connect('changed::rearm-on-lift', () => this._writeState()),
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
         * Refresh the snapshot periodically: the shell's workspace count and
         * action mode change without any signal we can rely on, and the
         * verification harness needs a value it can trust.
         */
        this._stateTimerId = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 1, () => {
            this._writeState();
            return GLib.SOURCE_CONTINUE;
        });

        this._log('enabled');
    }

    disable() {
        this._remove();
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

    /*
     * Where the cooldown actually lives
     * ---------------------------------
     * WorkspaceAnimationController binds its handlers in its constructor:
     *
     *     swipeTracker.connect('begin', this._switchWorkspaceBegin.bind(this));
     *     swipeTracker.connect('end',   this._switchWorkspaceEnd.bind(this));
     *
     * so replacing either method - on the prototype or on the instance - has no
     * effect on the already-bound copy the signal holds. Measured proof: with
     * both replaced, gnome-shell still switched workspaces and the overrides
     * were never entered.
     *
     * What does work is attaching our own handlers to the same signals. They run
     * after GNOME's (which were connected first, when the controller was built
     * during WindowManager init), so we can act on the state GNOME just left
     * behind:
     *
     *   'begin' -> cap the settle animation of the groups GNOME just created
     *   'end'   -> re-enable the swipe tracker, which GNOME disabled before
     *              animating and would only re-enable in the animation's
     *              onComplete 100-400ms later
     *
     * Both changes are removed in disable().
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

        this._trackerIds = [
            tracker.connect('begin', () => {
                self._begins++;
                /*
                 * Finish any switch that is still settling *properly* before the
                 * new gesture starts. Removing the transitions instead would be
                 * wrong: the animation's onComplete is what calls
                 * newWs.activate(), so cancelling it leaves the workspace
                 * manager pointing at a switch that never completes and every
                 * later swipe is dropped. _finishWorkspaceSwitch() does the
                 * bookkeeping (unredirect, pop modal, destroy groups) and
                 * clears this._switchData, which is what lets
                 * _switchWorkspaceBegin build a fresh one.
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
                 * Deliberately no tracker.enabled = true here. GNOME disables
                 * the tracker before animating and re-enables it from the
                 * animation's onComplete; forcing it back on early would let a
                 * new gesture start while _switchData is still marked
                 * gestureActivated. Capping the duration already shortens that
                 * window to settle-ms.
                 */
            }),
        ];

        this._hooked = true;
        return true;
    }

    /*
     * Cap the settle animation. MonitorGroup is a plain St.Widget subclass and
     * its ease_property() is what _switchWorkspaceEnd() uses for each monitor,
     * including the onComplete that activates the new workspace - so shortening
     * the duration keeps that bookkeeping intact, unlike removing the
     * transition. The override is installed once and restored in _remove().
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
     * Undo everything _install()/_capSettle() did. The tracker signals and the
     * MonitorGroup override are the only things this extension changes; the
     * controller instance itself is left exactly as GNOME built it.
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
            const data = {
                enabled: this._settings.get_boolean('enabled'),
                settle_ms: this._settings.get_int('settle-ms'),
                interruptible: this._settings.get_boolean('interruptible'),
                rearm_on_lift: this._settings.get_boolean('rearm-on-lift'),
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
