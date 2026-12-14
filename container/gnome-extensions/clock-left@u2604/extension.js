// Clock Left of Notch - GNOME Shell 50 extension
//
// The Xiaomi Pad 7 Ultra panel has a physical notch in the middle of the top edge.
// GNOME's default session mode puts the date/clock (dateMenu) in the panel's center
// box, which lands exactly underneath that notch and becomes unreadable.
//
// This extension relocates the *same* dateMenu actor into the panel's left box,
// immediately to the right of the workspace/activities switcher, so it sits right
// next to the top-left button and stays fully visible.
//
// Nothing is re-created: the actor keeps its own menu, so clicking the clock still
// opens the calendar / notifications popover (the panel recomputes the popover
// arrow side from the box the container currently lives in).

import GLib from 'gi://GLib';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

// The panel builds its indicators asynchronously during startup; retry until the
// dateMenu exists instead of giving up on the first attempt.
const RETRY_MS = 250;
const MAX_ATTEMPTS = 60; // ~15 s

export default class ClockLeftExtension extends Extension {
    enable() {
        this._retryId = 0;
        this._attempts = 0;
        this._moved = false;
        this._container = null;
        this._sessionModeId = 0;
        this._menuOpenId = 0;

        // A session-mode switch makes the panel re-run _updateBox() and would put
        // the clock back into the center box; re-apply our placement afterwards.
        this._sessionModeId = Main.sessionMode.connect('updated', () => {
            this._moved = false;
            this._place();
        });

        this._place();
    }

    /**
     * Move the date/clock container into the left box, right after the
     * workspace/activities switcher.
     *
     * @returns {boolean} true when the actor is where we want it
     */
    _place() {
        const dateMenu = Main.panel.statusArea.dateMenu;
        const container = dateMenu?.container ?? null;
        const leftBox = Main.panel._leftBox ?? null;

        if (!container || !leftBox) {
            this._scheduleRetry();
            return false;
        }

        if (container.get_parent() === leftBox) {
            // Already placed (e.g. re-entrant call); still make sure the ordering
            // is right in case another indicator was inserted in between.
            const activities = Main.panel.statusArea.activities?.container ?? null;
            const idx = activities
                ? leftBox.get_children().indexOf(activities) + 1
                : 1;
            const current = leftBox.get_children().indexOf(container);
            if (current === idx || current === idx - 1) {
                this._moved = true;
                return true;
            }
        }

        this._container = container;

        const parent = container.get_parent();
        if (parent)
            parent.remove_child(container);

        const activities = Main.panel.statusArea.activities?.container ?? null;
        let idx = activities ? leftBox.get_children().indexOf(activities) + 1 : 1;
        if (idx < 0)
            idx = 0;
        if (idx > leftBox.get_children().length)
            idx = leftBox.get_children().length;

        leftBox.insert_child_at_index(container, idx);
        container.show();

        // Keep a log line proving the popover still works from its new home.
        if (this._menuOpenId === 0 && dateMenu.menu) {
            this._menuOpenId = dateMenu.menu.connect('open-state-changed', (_m, isOpen) => {
                console.log(`[clock-left] dateMenu popover isOpen=${isOpen}`);
            });
        }

        this._moved = true;
        console.log(`[clock-left] dateMenu moved to panel left box at index ${idx}`);
        return true;
    }

    _scheduleRetry() {
        if (this._retryId !== 0)
            return;
        if (this._attempts >= MAX_ATTEMPTS) {
            console.warn('[clock-left] gave up waiting for Main.panel.statusArea.dateMenu');
            return;
        }

        this._attempts++;
        this._retryId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, RETRY_MS, () => {
            this._retryId = 0;
            if (this._place())
                return GLib.SOURCE_REMOVE;
            this._scheduleRetry();
            return GLib.SOURCE_REMOVE;
        });
        GLib.Source.set_name_by_id(this._retryId, '[clock-left] retry');
    }

    disable() {
        if (this._retryId !== 0) {
            GLib.source_remove(this._retryId);
            this._retryId = 0;
        }

        if (this._sessionModeId !== 0) {
            Main.sessionMode.disconnect(this._sessionModeId);
            this._sessionModeId = 0;
        }

        if (this._menuOpenId !== 0) {
            try {
                Main.panel.statusArea.dateMenu?.menu?.disconnect(this._menuOpenId);
            } catch {
                // menu already gone
            }
            this._menuOpenId = 0;
        }

        // Put the clock back where GNOME expects it: index 0 of the center box.
        const container = Main.panel.statusArea.dateMenu?.container ?? this._container;
        const centerBox = Main.panel._centerBox ?? null;

        if (container && centerBox) {
            const parent = container.get_parent();
            if (parent)
                parent.remove_child(container);
            centerBox.insert_child_at_index(container, 0);
            container.show();
        }

        this._container = null;
        this._moved = false;
    }
}
