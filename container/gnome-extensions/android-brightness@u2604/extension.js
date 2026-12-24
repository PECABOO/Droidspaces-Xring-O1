// Android Global Brightness - GNOME Shell 50 Quick Settings slider
//
// Bridges the Android panel's global brightness into GNOME Shell by talking to the
// host-side u2604-brightnessd daemon over the bind-mounted Unix socket
// /opt/mb-sock/brightness.sock.
//
// All I/O is asynchronous (Gio.SocketClient + *_async) so the compositor main loop
// is never blocked, even if the daemon is slow or missing.

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {QuickSlider, SystemIndicator} from 'resource:///org/gnome/shell/ui/quickSettings.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const SOCKET_PATH = '/opt/mb-sock/brightness.sock';
const SOCKET_TIMEOUT_SEC = 2; // Gio.SocketClient timeout is in seconds
const DEBOUNCE_MS = 60;
const REFRESH_SECONDS = 2;
const WRITE_COOLDOWN_MS = 1200;

const MIN_PERCENT = 1;
const MAX_PERCENT = 100;

/**
 * Minimal async, single-in-flight client for the brightness daemon.
 * One command per connection: write "<CMD>\n", read one reply line, close.
 */
class BrightnessClient {
    constructor(path) {
        this._path = path;
        this._address = Gio.UnixSocketAddress.new(path);
        this._cancellable = new Gio.Cancellable();
        this._queue = [];
        this._inflight = false;
        this._disposed = false;
    }

    /**
     * Queue a command.
     *
     * @param {string} command - one-line ASCII command, e.g. "GET" or "SET 42"
     * @param {Function} callback - called with (replyStringOrNull, errorOrNull)
     */
    send(command, callback) {
        if (this._disposed) {
            callback(null, new Error('client disposed'));
            return;
        }
        this._queue.push({command, callback});
        this._pump();
    }

    _pump() {
        if (this._inflight || this._disposed || this._queue.length === 0)
            return;

        const job = this._queue.shift();
        this._inflight = true;

        const client = new Gio.SocketClient({timeout: SOCKET_TIMEOUT_SEC});
        let connection = null;

        const finish = (reply, error) => {
            if (connection) {
                try {
                    connection.close(null);
                } catch {
                    // already closed
                }
                connection = null;
            }
            this._inflight = false;
            if (!this._disposed)
                job.callback(reply, error ?? null);
            this._pump();
        };

        client.connect_async(this._address, this._cancellable, (source, res) => {
            try {
                connection = source.connect_finish(res);
            } catch (e) {
                finish(null, e);
                return;
            }

            if (!connection) {
                finish(null, new Error('no connection'));
                return;
            }

            const payload = new TextEncoder().encode(`${job.command}\n`);
            const bytes = new GLib.Bytes(payload);

            connection.get_output_stream().write_bytes_async(
                bytes, GLib.PRIORITY_DEFAULT, this._cancellable, (stream, writeRes) => {
                    try {
                        stream.write_bytes_finish(writeRes);
                    } catch (e) {
                        finish(null, e);
                        return;
                    }

                    this._readReply(connection, finish);
                });
        });
    }

    _readReply(connection, finish) {
        // Replies are tiny single lines ("OK 42\n"), so accumulate decoded text
        // until the terminating newline or EOF.
        let text = '';

        const readMore = () => {
            connection.get_input_stream().read_bytes_async(
                256, GLib.PRIORITY_DEFAULT, this._cancellable, (stream, res) => {
                    let bytes;
                    try {
                        bytes = stream.read_bytes_finish(res);
                    } catch (e) {
                        finish(null, e);
                        return;
                    }

                    if (!bytes || bytes.get_size() === 0) {
                        const reply = text.trim();
                        if (reply.length > 0)
                            finish(reply, null);
                        else
                            finish(null, new Error('empty reply'));
                        return;
                    }

                    text += new TextDecoder().decode(bytes.toArray());

                    if (text.includes('\n')) {
                        finish(text.trim(), null);
                        return;
                    }

                    readMore();
                });
        };

        readMore();
    }

    destroy() {
        this._disposed = true;
        this._queue = [];
        try {
            this._cancellable.cancel();
        } catch {
            // ignore
        }
    }
}

const AndroidBrightnessSlider = GObject.registerClass(
class AndroidBrightnessSlider extends QuickSlider {
    _init(client) {
        super._init({
            iconName: 'display-brightness-symbolic',
            menuEnabled: false,
        });

        this._client = client;
        this._syncing = false;
        this._debounceId = 0;
        this._destroyed = false;
        this._menu = null;
        this._menuOpenId = 0;

        // Live refresh while the Quick Settings menu is open.
        this._refreshId = 0;
        this._dragging = false;
        this._dragBeginSignalId = 0;
        this._dragEndSignalId = 0;
        this._lastWriteAt = 0;

        this.slider.accessible_name = 'Android brightness';

        this._sliderChangedId = this.slider.connect('notify::value', () => {
            this._onSliderChanged();
        });

        // Track dragging so the 2 s refresh never yanks the handle out from
        // under the user's finger.
        this._dragBeginSignalId = this.slider.connect('drag-begin', () => {
            this._dragging = true;
        });
        this._dragEndSignalId = this.slider.connect('drag-end', () => {
            this._dragging = false;
        });

        // Sync whenever the Quick Settings menu is opened, so brightness changes
        // made on the Android side show up immediately.
        this._connectMenuSignal();

        this.syncFromDaemon();
    }

    /**
     * The Quick Settings menu is created asynchronously by the panel, so resolve
     * it lazily instead of caching a possibly-missing reference at construction.
     *
     * @returns {object|null} the QuickSettingsMenu, if available
     */
    _getMenu() {
        return Main.panel.statusArea.quickSettings?.menu ?? null;
    }

    _connectMenuSignal() {
        const menu = this._getMenu();
        if (menu === this._menu)
            return;

        if (this._menu && this._menuOpenId !== 0) {
            this._menu.disconnect(this._menuOpenId);
            this._menuOpenId = 0;
            this._stopRefresh();
        }

        this._menu = menu;
        if (this._menu) {
            this._menuOpenId = this._menu.connect('open-state-changed', (m, isOpen) => {
                if (isOpen) {
                    this._connectMenuSignal();
                    this.syncFromDaemon();
                    this._startRefresh();
                } else {
                    this._stopRefresh();
                }
            });
        }
    }

    /**
     * Start the 2 s live-refresh loop. Runs only while the Quick Settings menu is
     * open: if HyperOS brightness is changed externally (Control Center, tablet
     * brightness keys, auto-brightness) the slider follows along in real time.
     */
    _startRefresh() {
        if (this._refreshId !== 0 || this._destroyed)
            return;

        this._refreshId = GLib.timeout_add_seconds(
            GLib.PRIORITY_DEFAULT, REFRESH_SECONDS, () => {
                if (this._destroyed) {
                    this._refreshId = 0;
                    return GLib.SOURCE_REMOVE;
                }
                this._refreshTick();
                return GLib.SOURCE_CONTINUE;
            });
        GLib.Source.set_name_by_id(this._refreshId, '[android-brightness] live refresh');
    }

    _stopRefresh() {
        if (this._refreshId !== 0) {
            GLib.source_remove(this._refreshId);
            this._refreshId = 0;
        }
    }

    _refreshTick() {
        // Never fight an active drag or a write that is still settling.
        if (this._dragging || this._syncing)
            return;
        if (Date.now() - this._lastWriteAt < WRITE_COOLDOWN_MS)
            return;

        this.syncFromDaemon();
    }

    _onSliderChanged() {
        if (this._syncing || this._destroyed)
            return;

        if (this._debounceId !== 0) {
            GLib.source_remove(this._debounceId);
            this._debounceId = 0;
        }

        this._debounceId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, DEBOUNCE_MS, () => {
            this._debounceId = 0;
            if (this._destroyed)
                return GLib.SOURCE_REMOVE;

            const percent = Math.round(this.slider.value * MAX_PERCENT);
            const clamped = Math.min(MAX_PERCENT, Math.max(MIN_PERCENT, percent));

            this._lastWriteAt = Date.now();
            this._client.send(`SET ${clamped}`, (reply, error) => {
                if (error || this._destroyed)
                    return;
                this._lastWriteAt = Date.now();
                const applied = this._parsePercent(reply);
                if (applied !== null)
                    this._setSliderValue(applied);
            });

            return GLib.SOURCE_REMOVE;
        });
    }

    _parsePercent(reply) {
        if (!reply)
            return null;
        const match = /^OK\s+(-?\d+)/.exec(reply);
        if (!match)
            return null;
        return Math.min(MAX_PERCENT, Math.max(0, parseInt(match[1], 10)));
    }

    _setSliderValue(percent) {
        const value = percent / MAX_PERCENT;
        if (Math.abs(this.slider.value - value) < 0.0001)
            return;

        this._syncing = true;
        try {
            this.slider.value = value;
        } finally {
            this._syncing = false;
        }
    }

    syncFromDaemon() {
        if (this._destroyed)
            return;

        this._client.send('GET', (reply, error) => {
            if (error || this._destroyed)
                return;
            const percent = this._parsePercent(reply);
            if (percent !== null)
                this._setSliderValue(percent);
        });
    }

    /**
     * Report the widget state once, so the extension's health can be checked from
     * the journal without needing to open the Quick Settings menu.
     */
    logReadyState() {
        const grid = this._getMenu()?._grid ?? null;
        const inGrid = grid ? grid.get_children().includes(this) : false;
        const parent = this.get_parent();

        // Proof of the layout contract: full width (column-span 2) and the grid
        // index immediately after the Volume (output) slider.
        let colSpan = -1;
        let myIndex = -1;
        let volumeIndex = -1;
        let width = -1;
        try {
            if (grid && inGrid) {
                // Read the span exactly the way GNOME's own QuickSettingsLayout
                // ._getColSpan() does: via the LayoutMeta object. (Calling
                // child_get_property() from GJS fails with "At least 4 arguments
                // required", so it is deliberately not used.)
                const meta = grid.layout_manager.get_child_meta(grid, this);
                colSpan = meta?.columnSpan ?? meta?.column_span ?? -1;

                const children = grid.get_children();
                myIndex = children.indexOf(this);
                const volumeItem = Main.panel.statusArea.quickSettings
                    ?._volumeOutput?.quickSettingsItems?.at(-1) ?? null;
                volumeIndex = volumeItem ? children.indexOf(volumeItem) : -1;
                width = this.width;
            }
        } catch (e) {
            log(`[android-brightness] introspection skipped: ${e.message}`);
        }

        console.log(
            `slider ready: inGrid=${inGrid} parent=${parent ? parent.constructor.name : 'none'} ` +
            `value=${this.slider.value.toFixed(3)} ` +
            `visible=${this.visible} mapped=${this.mapped} ` +
            `menuHooked=${this._menuOpenId !== 0} ` +
            `refreshTimer=${this._refreshId !== 0} ` +
            `colSpan=${colSpan} gridIndex=${myIndex} volumeIndex=${volumeIndex} ` +
            `belowVolume=${volumeIndex >= 0 && myIndex === volumeIndex + 1} width=${width}`);
    }

    destroy() {
        this._destroyed = true;

        this._stopRefresh();

        if (this._debounceId !== 0) {
            GLib.source_remove(this._debounceId);
            this._debounceId = 0;
        }

        if (this._menuOpenId !== 0 && this._menu) {
            this._menu.disconnect(this._menuOpenId);
            this._menuOpenId = 0;
        }
        this._menu = null;

        if (this._dragBeginSignalId !== 0) {
            this.slider.disconnect(this._dragBeginSignalId);
            this._dragBeginSignalId = 0;
        }
        if (this._dragEndSignalId !== 0) {
            this.slider.disconnect(this._dragEndSignalId);
            this._dragEndSignalId = 0;
        }
        this._dragging = false;

        if (this._sliderChangedId !== 0) {
            this.slider.disconnect(this._sliderChangedId);
            this._sliderChangedId = 0;
        }

        super.destroy();
    }
});

const AndroidBrightnessIndicator = GObject.registerClass(
class AndroidBrightnessIndicator extends SystemIndicator {
    _init(client) {
        super._init();

        this._item = new AndroidBrightnessSlider(client);
        this.quickSettingsItems.push(this._item);
    }

    destroy() {
        this.quickSettingsItems.forEach(item => item.destroy());
        this.quickSettingsItems = [];
        this._item = null;
        super.destroy();
    }
});

export default class AndroidBrightnessExtension extends Extension {
    enable() {
        this._client = new BrightnessClient(SOCKET_PATH);
        this._indicator = new AndroidBrightnessIndicator(this._client);

        const quickSettings = Main.panel.statusArea.quickSettings;
        quickSettings.addExternalIndicator(this._indicator, 2);

        // addExternalIndicator() appends near the bottom; move the full-width
        // slider directly below the volume slider so it matches native GNOME.
        this._placeBelowVolume(quickSettings);

        const item = this._indicator.quickSettingsItems[0];
        this._repositionMenuId = 0;
        if (quickSettings.menu) {
            this._repositionMenuId = quickSettings.menu.connect('open-state-changed', (_m, isOpen) => {
                if (isOpen)
                    this._placeBelowVolume(quickSettings);
            });
        }

        // One-shot health report for the journal (no polling, no timers left behind).
        this._readyTimerId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 1500, () => {
            this._readyTimerId = 0;
            this._placeBelowVolume(quickSettings);
            if (item && !item._destroyed)
                item.logReadyState();
            return GLib.SOURCE_REMOVE;
        });
    }

    /**
     * Place the brightness slider at full width (colSpan=2) directly below the
     * Volume (output) slider in the Quick Settings grid.
     *
     * @param {object} quickSettings - the QuickSettings panel item
     */
    _placeBelowVolume(quickSettings) {
        const item = this._indicator?.quickSettingsItems?.[0];
        const grid = quickSettings?.menu?._grid;
        if (!item || !grid || item.get_parent() !== grid)
            return;

        try {
            // Full width, identical to the Volume slider (N_QUICK_SETTINGS_COLUMNS = 2).
            grid.layout_manager.child_set_property(grid, item, 'column-span', 2);

            // In Clutter/QuickSettingsLayout, later child order = lower visual row.
            // Anchor on the *output* (speaker) volume slider first: that is the
            // one the user calls "the Volume slider". Only fall back to the input
            // (mic) slider when there is no output slider in the grid at all.
            const candidates = [
                quickSettings._volumeOutput?.quickSettingsItems?.at(-1),
                quickSettings._volumeInput?.quickSettingsItems?.at(-1),
                quickSettings._system?.quickSettingsItems?.at(-1),
            ];
            const anchor = candidates.find(c => c && c.get_parent() === grid) ?? null;
            if (anchor && anchor !== item)
                grid.set_child_above_sibling(item, anchor);
        } catch (e) {
            // Placement is cosmetic: never let it break the extension.
            log(`[android-brightness] placement skipped: ${e.message}`);
        }
    }

    disable() {
        if (this._readyTimerId) {
            GLib.source_remove(this._readyTimerId);
            this._readyTimerId = 0;
        }

        const menu = Main.panel.statusArea.quickSettings?.menu;
        if (this._repositionMenuId && menu) {
            menu.disconnect(this._repositionMenuId);
            this._repositionMenuId = 0;
        }

        // destroy() stops the live-refresh timer, but do it explicitly here too so
        // nothing survives disable() even if the indicator is already gone.
        const item = this._indicator?.quickSettingsItems?.[0];
        if (item && !item._destroyed)
            item._stopRefresh();

        if (this._indicator) {
            this._indicator.destroy();
            this._indicator = null;
        }

        if (this._client) {
            this._client.destroy();
            this._client = null;
        }
    }
}
