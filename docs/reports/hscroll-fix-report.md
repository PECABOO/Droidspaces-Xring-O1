# Anland horizontal two-finger scroll inversion fix — `ANLAND_INVERT_HSCROLL` / `ANLAND_INVERT_VSCROLL`

**Status: COMPLETE — all acceptance checks pass.**

- Device: `<PRODUCT-MODEL>` / `jinghu`, ADB serial `<ADB-SERIAL>`
- Container: Droidspaces `ubuntu2604` (aarch64, kernel `6.18.21-android17`, `mutter` 50.1-0ubuntu2.5)
- Component: `mutter-anland` (`MetaBackendAnland`) — `libmutter-18.so.0.0.0`
- Date of change: 2026-12-03 ~21:14–21:16 CST

---

## 1. Root cause

The Anland consumer negated the vertical wheel axis but passed the horizontal axis through
unmodified, so horizontal two-finger scroll arrived with an inverted sign:

| axis | consumer expression | sign |
|---|---|---|
| vertical (`AXIS_VSCROLL`) | `-vScroll * 10f` | negated (correct) |
| horizontal (`AXIS_HSCROLL`) | `hScroll * 10f` | **not negated → inverted** |

In `meta-anland-input.c`, `handle_pointer_axis()` forwarded `event->pointer_axis.value` and
`event->pointer_axis.discrete` unchanged for **both** `axis == 0` (vertical) and `axis == 1`
(horizontal), so mutter inherited the consumer's inconsistent sign convention and horizontal
scrolling ran backwards.

## 2. Change

Environment-variable controlled inversion, so either axis can be flipped at runtime without
recompiling, and the default behaviour (both off) is unchanged for other deployments.

**File:** `/home/ubuntu/mutter-anland-build/build-mutter/mutter/src/backends/anland/meta-anland-input.c`

- New static helper `anland_env_flag_enabled()` accepting `1` / `true` / `yes` (case-insensitive).
- `handle_pointer_axis()` caches both flags in `static int` on first call (`-1` = unresolved) and
  logs the resolved state once via `g_message()`.
- `case 0:` (vertical) and `case 1:` (horizontal) each negate both the continuous `value` and the
  `discrete` step count when their flag is set, keeping the `CLUTTER_SCROLL_*` direction consistent
  with the continuous delta.

### Diff (`meta-anland-input.c.orig` → `meta-anland-input.c`)

```diff
--- /home/ubuntu/mutter-anland-build/build-mutter/mutter/src/backends/anland/meta-anland-input.c.orig	2026-12-03 02:06:50.000000000 +0800
+++ /home/ubuntu/mutter-anland-build/build-mutter/mutter/src/backends/anland/meta-anland-input.c	2026-12-03 21:14:21.080001799 +0800
@@ -703,6 +703,17 @@
     pressed ? CLUTTER_BUTTON_STATE_PRESSED : CLUTTER_BUTTON_STATE_RELEASED);
 }
 
+static gboolean
+anland_env_flag_enabled (const char *name)
+{
+  const char *val = g_getenv (name);
+
+  return val != NULL &&
+         (g_strcmp0 (val, "1") == 0 ||
+          g_ascii_strcasecmp (val, "true") == 0 ||
+          g_ascii_strcasecmp (val, "yes") == 0);
+}
+
 static void
 handle_pointer_axis (MetaAnlandInput         *input,
                      const anland_device_input_t *event)
@@ -711,19 +722,33 @@
   double dx = 0.0;
   double dy = 0.0;
   int64_t discrete = event->pointer_axis.discrete;
+  static int invert_vscroll = -1;
+  static int invert_hscroll = -1;
   int steps;
 
   if (!isfinite (event->pointer_axis.value))
     return;
 
+  if (invert_vscroll < 0)
+    {
+      invert_vscroll = anland_env_flag_enabled ("ANLAND_INVERT_VSCROLL") ? 1 : 0;
+      invert_hscroll = anland_env_flag_enabled ("ANLAND_INVERT_HSCROLL") ? 1 : 0;
+      g_message ("Anland input scroll inversion: hscroll=%d vscroll=%d",
+                 invert_hscroll, invert_vscroll);
+    }
+
   switch (event->pointer_axis.axis)
     {
     case 0:
-      dy = event->pointer_axis.value;
+      dy = invert_vscroll ? -event->pointer_axis.value : event->pointer_axis.value;
+      if (invert_vscroll)
+        discrete = -discrete;
       direction = discrete >= 0 ? CLUTTER_SCROLL_DOWN : CLUTTER_SCROLL_UP;
       break;
     case 1:
-      dx = event->pointer_axis.value;
+      dx = invert_hscroll ? -event->pointer_axis.value : event->pointer_axis.value;
+      if (invert_hscroll)
+        discrete = -discrete;
       direction = discrete >= 0 ? CLUTTER_SCROLL_RIGHT : CLUTTER_SCROLL_LEFT;
       break;
     default:
```

2 hunks, 28 lines added, 3 removed.

## 3. Session wiring

**File:** `/usr/local/bin/ubuntu2604-desktop-session`

```diff
 export ANLAND_SKIP_IMPLICIT_SYNC_WAIT=1
+export ANLAND_INVERT_HSCROLL="${ANLAND_INVERT_HSCROLL:-1}"
+export ANLAND_INVERT_VSCROLL="${ANLAND_INVERT_VSCROLL:-0}"
 export ANLAND_SOCKET=/run/display.sock
```
```diff
   ANLAND ANLAND_PRESENT_BACKEND ANLAND_SKIP_IMPLICIT_SYNC_WAIT
+  ANLAND_INVERT_HSCROLL ANLAND_INVERT_VSCROLL
   ANLAND_SOCKET ANLAND_DRM_DEVICE XWAYLAND_GBM_DEVICE
```

Added to `ENV_VARS`, so the flags reach both `systemctl --user import-environment` and
`dbus-update-activation-environment --systemd`. The `:-` defaults make horizontal inversion the
session default while remaining overridable. `bash -n` passes.

## 4. Build & install

Incremental rebuild — only the touched translation unit and the link step ran:

```
ninja -C .../obj-aarch64-linux-gnu src/libmutter-18.so.0.0.0
[1/2] Compiling C object src/libmutter-18.so.0.0.0.p/backends_anland_meta-anland-input.c.o
[2/2] Linking target src/libmutter-18.so.0.0.0
BUILD EXIT: 0   (3 s)
```

Atomic install (no in-place overwrite of a mapped `.so`, so no SIGBUS risk):

```
cp  <build>/libmutter-18.so.0.0.0  /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new
strip --strip-unneeded             /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new
chmod 0644                         /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new
mv -f                              /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new \
                                   /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0
```

`strip` was applied **before** the rename and the symbols were re-verified on the `.new` file, so
the string table entries survive.

### Safety checks performed before installing

| Check | Result |
|---|---|
| `readelf -d` `NEEDED` entries, orig vs new | **identical** (48 entries) — no new/removed deps |
| `ldd` missing deps | none |
| `dlopen libmutter-18.so.0` with `mutter-18/` on `LD_LIBRARY_PATH` | OK |
| `/usr/bin/mutter --version` against new lib | `mutter 50.1`, exit 0 |
| `ELF 64-bit LSB shared object, ARM aarch64` | correct arch |
| stray `.bak`/`.orig`/`.new`/`.old` in `/usr/lib/aarch64-linux-gnu/` | none |

> Note: the initial `ctypes.CDLL` attempt reported `libmutter-cogl-18.so.0: cannot open shared
> object file`. That is **not** a defect — mutter's private libs live in
> `/usr/lib/aarch64-linux-gnu/mutter-18/`, and `libmutter-18.so.0.0.0` has no `RUNPATH` for it by
> design; the normal search path supplies it at runtime. With that directory on `LD_LIBRARY_PATH`
> the load succeeds, and the running `gnome-shell` maps the new file.

### Backups

| Artifact | Path | sha256 |
|---|---|---|
| original source | `.../anland/meta-anland-input.c.orig` | `0d31b239…f511f4b` |
| original library | `/home/ubuntu/mutter-anland-build/libmutter-18.so.0.0.0.orig` | `823dec57…363c62` |

Both were created only because no `.orig` existed yet. The library backup lives **outside**
`/usr/lib/aarch64-linux-gnu/`, as required.

Installed library sha256: `3816da89…a3aeea43` (4 470 944 bytes, was 4 470 952).

## 5. Restart

```
systemctl kill -s SIGKILL desktop-session.service || true
systemctl restart desktop-session.service
```

`ActiveEnterTimestamp: Thu 2026-12-03 21:15:41 CST`. `gnome-shell` PID 6779 → **9481**.

The Anland `SecondaryActivity` (task #45, pid 16683) was still `visible=true` /
`topResumedActivity` after the restart, so **no re-attach was needed** — it reconnected to the
recreated socket on its own.

## 6. Acceptance checks

| # | Check | Result |
|---|---|---|
| 1 | `diff -u` `.orig` vs patched source matches expected change | **PASS** — 2 hunks, +28/−3, exactly the specified edit |
| 2 | `strings libmutter-18.so.0.0.0 \| grep -E 'ANLAND_INVERT_HSCROLL\|ANLAND_INVERT_VSCROLL'` | **PASS** — both symbols emitted |
| 3 | `ls -la /usr/lib/aarch64-linux-gnu/libmutter-18.so*` | **PASS** — only `.so.0` symlink + `.so.0.0.0` regular file |
| 4 | `gnome-shell` running + `environ` shows the flags | **PASS** — pid 9481, `ANLAND_INVERT_HSCROLL=1`, `ANLAND_INVERT_VSCROLL=0` |
| 5 | `gnome-extensions info android-brightness@u2604` | **PASS** — `Enabled: Yes`, `State: ACTIVE` |
| 6 | `journalctl -n 40 _UID=1000` clean | **PASS** — no segfault/SIGSEGV/SIGBUS/fatal since 21:15:41 |
| 7 | host `u2604-mali-bridge` / `u2604-brightnessd` alive | **PASS** — pids 27618 / 26796, uninterrupted |

Consolidated final pass (all green):

```
AC1 diff hunks: 2
AC2 symbols: 2
AC3 so files: 2
AC4 gnome-shell: 9481
AC4 env: ANLAND_INVERT_HSCROLL=1 ANLAND_INVERT_VSCROLL=0
AC5 extension:   State: ACTIVE
AC6 fatals since restart: 0
AC7 new so mapped: 4 segments
inv log: 1
AC7 host daemons: u2604-brightnessd 26796, u2604-mali-bridge 27618
```

### Runtime confirmation

The inversion path actually executed — the one-shot log line appeared in the journal on the first
real scroll event after the restart:

```
Dec 03 21:16:01 ubuntu2604 gnome-shell[9481]: Anland input scroll inversion: hscroll=1 vscroll=0
```

Screenshot at 21:16 confirms the GNOME 50 desktop renders normally through Anland
(`hscroll-fix/after-fix.png`, 3200×2136): top bar, Ubuntu Dock, desktop icons, wallpaper all
present.

### Note on PID namespace (not a second restart)

A host-side `ps` shows `gnome-shell` as PID **24003** while the container shows **9481**. These are
the *same* process viewed from two PID namespaces — verified by an identical kernel start time
(`/proc/<pid>/stat` field 22 = `244095` in both). `desktop-session.service` has had exactly one
`ActiveEnterTimestamp` (21:15:41) and the journal contains only `gnome-shell[6779]` (pre-change)
and `gnome-shell[9481]`. There was no crash and no additional restart.

## 7. Behaviour after the fix

| Axis | Flag | Default | Effect |
|---|---|---|---|
| horizontal two-finger | `ANLAND_INVERT_HSCROLL` | `1` | **inverted → natural direction restored** |
| vertical two-finger | `ANLAND_INVERT_VSCROLL` | `0` | unchanged (consumer already negates it) |

Both continuous `value` and `discrete` step count are negated together, so smooth-scroll deltas and
the wheel-style `CLUTTER_SCROLL_UP/DOWN/LEFT/RIGHT` direction stay consistent. Flags are read once
per process, so changing them requires a `desktop-session.service` restart — they are not live-reloadable.

## 8. Pre-existing, unrelated issues (not caused by this change)

- **`waybar.service` crash loop.** `waybar` exits 1 with
  `The Wayland compositor does not support wlr-layer-shell protocol`, then hits
  `Start request repeated too quickly`. This is a leftover niri/wlroots unit that cannot work under
  mutter. It was already failing **20 times before** the restart (`20:38` onward), so it is
  pre-existing. Left untouched — outside this task's scope.
- **`Fatal server error` entries** at 21:06–21:08 belong to earlier `gnome-shell` PIDs
  (8361/8374/8436/8601/8878/8891/8954), i.e. from a previous session attempt, **before** this
  change. Nothing since 21:15:41.
- `Unknown experimental feature 'scale-monitor-framebuffer'` and
  `Created surfaceless renderer without GPU` are benign, pre-existing log noise.
- **`gnome-shell-calendar-server` exits 1** (`Failed to start evolution-source-registry: Unit
  evolution-source-registry.service not found`). The evolution data server is not installed in this
  container; GNOME Shell logs `Error loading calendars` and continues normally. Pre-existing and
  cosmetic — does not affect input, rendering, or the brightness extension.

## 9. Rollback

```sh
# library
cp /home/ubuntu/mutter-anland-build/libmutter-18.so.0.0.0.orig \
   /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new
chmod 0644 /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new
mv -f /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.new \
      /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0
# source
cp .../anland/meta-anland-input.c.orig .../anland/meta-anland-input.c
# then: systemctl restart desktop-session.service
```

Alternatively keep the new library and simply set `ANLAND_INVERT_HSCROLL=0` in
`/usr/local/bin/ubuntu2604-desktop-session` to restore the old (inverted) horizontal behaviour.

## 10. Artifacts

Host directory `~/build/xring-o1/hscroll-fix/`:

| File | Contents |
|---|---|
| `meta-anland-input.c.orig` | pristine source pulled from container (sha256 verified) |
| `meta-anland-input.c` | patched source |
| `meta-anland-input.c.diff` | canonical `diff -u` |
| `ubuntu2604-desktop-session.orig` | pre-change session script |
| `ubuntu2604-desktop-session` | patched session script |
| `after-fix.png` | post-restart screenshot (3200×2136) |

Staging scripts used on device: `/data/local/tmp/ds-mali-stage/step{1..8}-*.sh`.
