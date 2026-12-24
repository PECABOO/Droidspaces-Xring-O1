// Xiaomi Keyboard Caps Lock LED - GNOME Shell 50 extension
//
// Reads GNOME Shell / Mutter's true Caps Lock state from
// Clutter.Keymap.get_caps_lock_state() and pushes the exact 0/1 state to
// u2604-kbd-bridge over $XDG_RUNTIME_DIR/u2604-kbd-caps.sock. The bridge relays
// it to the host daemon (u2604-kbd-grabd) as U2604_KBD_MSG_SET_LED, which
// drives EV_LED/LED_CAPSL on the grabbed "Xiaomi Keyboard" evdev node.
//
// Event-driven only: one persistent local Unix socket, no polling, no timers
// while connected. A reconnect timer exists solely while the bridge is
// unreachable; every (re)connect sends the current true state, and every
// Clutter.Keymap "state-changed" signal sends the new true state.

import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const RETRY_MS = 1000;
const SOCKET_TIMEOUT_SEC = 2; // Gio.SocketClient timeout is in seconds

function capsSocketPath() {
    const env = GLib.getenv('U2604_KBD_CAPS_SOCK');
    if (env && env.length > 0)
        return env;

    const runtime = GLib.getenv('XDG_RUNTIME_DIR');
    if (runtime && runtime.length > 0)
        return GLib.build_filenamev([runtime, 'u2604-kbd-caps.sock']);

    return '/run/u2604-kbd-caps.sock';
}

export default class CapsLockLedExtension extends Extension {
    enable() {
        this._enabled = true;
        this._path = capsSocketPath();
        this._cancellable = new Gio.Cancellable();
        this._connection = null;
        this._connecting = false;
        this._writing = false;
        this._writePending = false;
        this._retryId = 0;
        this._keymap = null;
        this._stateChangedId = 0;
        this._lastState = false;

        try {
            // Clutter 18 (GNOME Shell 50): the keymap is owned by the default
            // seat; Clutter.Keymap has no static get_default().
            const backend = Clutter.get_default_backend();
            const seat = backend?.get_default_seat?.() ?? null;
            this._keymap = seat?.get_keymap?.() ?? null;
            if (!this._keymap && typeof Clutter.Keymap?.get_default === 'function')
                this._keymap = Clutter.Keymap.get_default();
        } catch (e) {
            console.warn(`[capslock-led] Clutter.Keymap unavailable: ${e.message}`);
            this._keymap = null;
        }

        if (!this._keymap) {
            console.warn('[capslock-led] disabled: no Clutter.Keymap');
            return;
        }

        this._lastState = !!this._keymap.get_caps_lock_state();
        this._stateChangedId = this._keymap.connect('state-changed', () => {
            if (!this._enabled || !this._keymap)
                return;

            const state = !!this._keymap.get_caps_lock_state();
            if (state === this._lastState) {
                // Clutter.Keymap emits state-changed for non-lock modifier
                // changes too; only the true Caps Lock state matters.
                if (!this._connection)
                    this._connect();
                return;
            }
            console.log(`[capslock-led] CapsLock state changed: ${state}`);
            this._lastState = state;
            this._sendCurrent();
        });

        console.log(`[capslock-led] enabled: initial caps=${this._lastState} sock=${this._path}`);
        this._connect();
    }

    _connect() {
        if (!this._enabled || this._connecting || this._connection)
            return;

        this._clearRetry();
        this._connecting = true;

        const address = Gio.UnixSocketAddress.new(this._path);
        const client = new Gio.SocketClient({timeout: SOCKET_TIMEOUT_SEC});

        client.connect_async(address, this._cancellable, (source, res) => {
            this._connecting = false;
            if (!this._enabled)
                return;

            let connection = null;
            try {
                connection = source.connect_finish(res);
            } catch (e) {
                this._scheduleRetry();
                return;
            }
            if (!connection) {
                this._scheduleRetry();
                return;
            }

            this._connection = connection;
            console.log(`[capslock-led] connected to ${this._path}`);
            this._startReadLoop(connection);
            this._sendCurrent();
        });
    }

    _startReadLoop(connection) {
        const stream = connection.get_input_stream();
        stream.read_bytes_async(128, GLib.PRIORITY_DEFAULT, this._cancellable, (source, res) => {
            if (!this._enabled || this._connection !== connection)
                return;

            let bytes = null;
            try {
                bytes = source.read_bytes_finish(res);
            } catch (e) {
                this._dropConnection(connection, `read: ${e.message}`);
                return;
            }

            if (!bytes || bytes.get_size() === 0) {
                this._dropConnection(connection, 'EOF');
                return;
            }

            this._startReadLoop(connection);
        });
    }

    _sendCurrent() {
        if (!this._enabled)
            return;

        if (this._keymap)
            this._lastState = !!this._keymap.get_caps_lock_state();

        if (!this._connection) {
            this._connect();
            return;
        }
        if (this._writing) {
            this._writePending = true;
            return;
        }
        this._writeState(this._connection, this._lastState);
    }

    _writeState(connection, state) {
        const payload = new TextEncoder().encode(`CAPSLOCK ${state ? 1 : 0}\n`);
        const bytes = new GLib.Bytes(payload);
        const stream = connection.get_output_stream();

        this._writing = true;
        stream.write_bytes_async(bytes, GLib.PRIORITY_DEFAULT, this._cancellable, (source, res) => {
            this._writing = false;
            if (!this._enabled || this._connection !== connection)
                return;

            try {
                source.write_bytes_finish(res);
            } catch (e) {
                this._dropConnection(connection, `write: ${e.message}`);
                return;
            }

            if (this._writePending) {
                this._writePending = false;
                this._sendCurrent();
            }
        });
    }

    _dropConnection(connection, why) {
        if (this._connection !== connection)
            return;

        this._connection = null;
        this._writing = false;
        this._writePending = false;
        try {
            connection.close(null);
        } catch {
            // already closed
        }
        if (!this._enabled)
            return;
        console.log(`[capslock-led] bridge disconnected (${why}); retrying`);
        this._scheduleRetry();
    }

    _scheduleRetry() {
        if (!this._enabled || this._retryId !== 0)
            return;

        this._retryId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, RETRY_MS, () => {
            this._retryId = 0;
            if (!this._enabled)
                return GLib.SOURCE_REMOVE;
            this._connect();
            return GLib.SOURCE_REMOVE;
        });
        GLib.Source.set_name_by_id(this._retryId, '[capslock-led] reconnect');
    }

    _clearRetry() {
        if (this._retryId !== 0) {
            GLib.source_remove(this._retryId);
            this._retryId = 0;
        }
    }

    disable() {
        this._enabled = false;
        this._clearRetry();

        if (this._stateChangedId !== 0 && this._keymap) {
            this._keymap.disconnect(this._stateChangedId);
            this._stateChangedId = 0;
        }
        this._keymap = null;

        if (this._cancellable) {
            this._cancellable.cancel();
            this._cancellable = null;
        }

        if (this._connection) {
            const connection = this._connection;
            this._connection = null;
            try {
                connection.close(null);
            } catch {
                // already closed
            }
        }
        this._connecting = false;
        this._writing = false;
        this._writePending = false;
    }
}
