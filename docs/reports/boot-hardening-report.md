# Boot-hardening: Anland display-socket auto-heal + volume-sync boot autostart

**Date:** 2026-12-04
**Target:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, XRING O1), ADB serial `<ADB-SERIAL>`
**Container:** Droidspaces Ubuntu 26.04 ARM64 `ubuntu2604`
**Constraint honoured:** NO reboot, NO flash, NO suspend. Every test below is live and non-destructive.

---

## Summary

| # | Problem | Root cause found | Status |
|---|---|---|---|
| 1 | `gnome-shell` ~95 s timeout loop after cold boot because `com.anland.consumer` cannot connect to `/data/local/tmp/display_daemon.sock` | Droidspaces mints a new `anland-<hash>.sock` per boot; the two stable aliases are never re-pointed | **Fixed + running live** |
| 2 | `u2604-volume-sync.service` observed `inactive` after cold reboot | Unit was `WantedBy=graphical-session.target` **and** `PartOf=graphical-session.target`. That target is only reached after gnome-shell reports READY — which never happens while #1 is broken | **Fixed + enabled** |

Both were the *same* underlying incident: the display socket was stale, gnome-shell never reached
`graphical-session.target`, so anything gated on that target silently never started. #1 is the cause,
#2 was a second victim of it.

---

## Task 1 — Anland display socket auto-heal

### 1.1 Investigation

Files inspected (to match existing style, pidfile and logging conventions):

- `/data/adb/modules/u2604_mali_host/service.sh`
- `/data/adb/u2604-mali-host/supervisor.sh`
- `/data/adb/u2604-mali-host/brightness-supervisor.sh`
- `/data/adb/u2604-mali-host/touchpad-grab-supervisor.sh`

Established conventions, all reused verbatim:

| Convention | Value |
|---|---|
| shebang | `#!/system/bin/sh` |
| pidfiles | `/data/adb/u2604-mali-host/<name>.pid`, plain `echo $$ >` |
| PID-reuse guard | `grep -q "<script>.sh" "/proc/$pid/cmdline"` |
| launch | `setsid … </dev/null >/dev/null 2>&1 &` |
| log dir | `/data/local/tmp/mb-sock-ubuntu2604/` |

**Tool availability** was probed on the device (`/system/bin`, toybox 0.8.13-android):
`readlink`, `stat`, `ss`, `awk`, `sed`, `grep`, `tr`, `sort`, `chcon`, `mv`, `ln`, `date`, `setsid`
all present. `flock` exists but **does not work from `/system/bin/sh`** (always reports
"Bad file descriptor"), so it is not used — the single-instance guard is pidfile + cmdline instead.

**Socket facts measured on the live device:**

```
$ ls -la /data/local/Droidspaces/Net/
srw-rw-rw-  anland-1830002b15dac77bedaea4a6921003d8.sock   <- stale leftovers from earlier boots
srw-rw-rw-  anland-1ff41e0bcd8f5b0f15a3972724af1804.sock
srw-rw-rw-  anland-63cd1d69d3edec6cd500cdea195f9808.sock
srw-rw-rw-  anland-709c547e56dd62c6e9900209a28403f7.sock
srw-rw-rw-  anland-7e0934773af828ff7e19cbc3db293af6.sock   <- the ONLY one listening
srw-rw-rw-  anland-84168b1bfd17f3129095bace01e48d90.sock
srw-rw-rw-  anland-ab00edc95c3bf926c839162369d56a3f.sock
```

`/proc/net/unix` disambiguates them unambiguously — the dead files are simply absent from the
LISTEN list:

```
$ grep anland /proc/net/unix
0000000000000000: 00000003 ... 0001 03 194431 /data/local/Droidspaces/Net/anland-7e09….sock
0000000000000000: 00000002 ... 0001 01 116476 /data/local/Droidspaces/Net/anland-7e09….sock
                                                       ^^ state 01 = LISTEN, 03 = connected
```

Columns are `addr ref proto flags type st inode path`, so `$(NF-2)` is the state and `$(NF-1)` the
inode. This is what the watcher keys on — **disk mtime is never trusted over the kernel's LISTEN list.**

**Permissions / SELinux context** (verified, so `com.anland.consumer` can always connect):

```
srw-rw-rw- 1 root root u:object_r:system_data_file:s0   /data/local/Droidspaces/Net/anland-7e09….sock
lrwxrwxrwx 1 root root u:object_r:shell_data_file:s0    /data/local/tmp/display_daemon.sock -> …
lrwxrwxrwx 1 root root u:object_r:shell_data_file:s0    /data/local/tmp/ubuntu2604-display.sock -> …
drwxrwx--x 54 shell shell u:object_r:shell_data_file:s0 /data/local/tmp
```

The broker socket is already `0666`. The aliases must stay `shell_data_file` (that is what
`/data/local/tmp` uses and what the consumer's own domain is allowed to follow), so the watcher
re-asserts exactly that label with `chcon -h` on every link it writes.

`/data/local/Droidspaces/Pids/ubuntu2604.asock` holds the authoritative per-boot path:
`/data/local/Droidspaces/Net/anland-7e0934773af828ff7e19cbc3db293af6.sock`. The `droidspaces` binary
confirms the design (`strings`): `[Anland] launching display daemon on %s`, `%s/anland-%s.sock`,
`[Anland] display socket bind-mounted to /run/display.sock`.

### 1.2 New file — `/data/adb/u2604-mali-host/anland-sock-watch.sh`

Mirrored at `~/build/xring-o1/boot-hardening/anland-sock-watch.sh`
(md5 `9544bc70f45d6621d74556c4fec91642`, 9925 bytes, `0755`).

**Target selection, in strict priority order:**

1. The path in `Pids/ubuntu2604.asock` — but only if it is **currently in LISTEN state**.
2. Otherwise the newest `anland-*.sock` that is **currently in LISTEN state**.
3. Otherwise an existing alias that is still in LISTEN state (daemon restarting; keep it).
4. Otherwise, *only if both aliases are already broken*, a socket file on disk that is **younger
   than `FRESH_SECS=120`**. An old leftover can never be picked.

**Hard guarantees built in:**

- **A stale disk file can never win.** Selection is driven by `/proc/net/unix`, not `ls -t`. Tested
  explicitly (sandbox T1 below).
- **A valid symlink is never overwritten with an empty/broken target.** Healing is skipped entirely
  unless `TARGET` is non-empty *and* `[ -S "$TARGET" ]`. When nothing listens, nothing is touched.
- **Atomic swap.** `ln -sfn "$T" "$L.tmp.$$"` then `mv -f` — a `rename(2)`, so a consumer connecting
  at that instant sees either the old or the new target, never a missing path.
- **No process is ever signalled.** No `pkill`, no `killall`, no `kill` at all in the script.
- **Two-speed loop for low CPU.** Fast path every 2 s uses *only shell builtins* (`read` of the tiny
  asock file plus two `-ef` tests, zero forks). The `/proc/net/unix` verification runs at least every
  5 ticks, and always whenever the fast path fails.

Measured CPU after the optimisation: **5 ticks / 20 s ≈ 0.25 % of one core**
(before the optimisation it was 7 ticks / 10 s ≈ 0.7 %; both are fine, but the fast path is ~3× cheaper).

### 1.3 `service.sh` registration

Backed up first, byte-identical (`md5 74871919ca9ae2c31303609b190fe4ae`):

```
/data/adb/modules/u2604_mali_host/service.sh.bak-anlandsock
```

New file: `/data/adb/modules/u2604_mali_host/service.sh`
(md5 `4a7d2cfc05e788b23b7d64fe31450e8a`, 2610 bytes, `0755`).

The change is **purely additive** — a single new block, placed **before** the Mali block. This
positioning matters: the Mali block ends with `exit 0`, so a block appended after it would never run
on a boot where Mali is already up.

```diff
@@ -9,6 +9,21 @@
 # verifies that /proc/<pid>/cmdline still contains the supervisor's script name.
 
+# --- Anland display socket alias watcher ---
+# Deliberately first, and before the Mali block's `exit 0`: after a cold boot
+# /data/local/tmp/display_daemon.sock does not exist and
+# /data/local/tmp/ubuntu2604-display.sock points at the pre-reboot
+# anland-<hash>.sock, so com.anland.consumer cannot connect and gnome-shell
+# burns a ~95 s Type=notify timeout per round until both aliases are re-pointed
+# at the socket Droidspaces created for this boot. The watcher does that in ~2 s
+# and keeps doing it after any container restart.
+if [ -x "$PERSIST/anland-sock-watch.sh" ]; then
+    _asup=$(cat "$PERSIST/anland-sock-watch.pid" 2>/dev/null)
+    if [ -z "$_asup" ] || ! grep -q "anland-sock-watch.sh" "/proc/$_asup/cmdline" 2>/dev/null; then
+        setsid "$PERSIST/anland-sock-watch.sh" </dev/null >/dev/null 2>&1 &
+    fi
+fi
+
 # --- Android global brightness bridge ---
```

It uses the **exact** guard shape as the other three blocks: pidfile read, empty-or-cmdline-mismatch
test, `setsid … </dev/null >/dev/null 2>&1 &`, pidfile `/data/adb/u2604-mali-host/anland-sock-watch.pid`.

`sh -n` verified on **both** scripts, locally (`sh`, `dash`) and on the device.

### 1.4 Live tests (no reboot) — all PASS

**Heal test on the real paths**, run against the live broker
`anland-7e0934773af828ff7e19cbc3db293af6.sock` while `com.anland.consumer` was attached:

```
ACTIVE live broker = /data/local/Droidspaces/Net/anland-7e0934773af828ff7e19cbc3db293af6.sock
consumer attached before: yes

### TEST A: L2 -> dummy non-existent path
before: /data/local/tmp/__dummy_nonexistent__.sock  exists=no
after : /data/local/Droidspaces/Net/anland-7e09….sock  exists=yes          PASS A

### TEST B: rm L1 entirely
before: missing=yes
after : /data/local/Droidspaces/Net/anland-7e09….sock  exists=yes          PASS B

### TEST C: both wrong at once (worst-case cold-boot shape)
before: L1=anland-ab00edc9….sock  L2=anland-ab00edc9….sock   (both stale)
after : L1=anland-7e093477….sock  L2=anland-7e093477….sock                 PASS C

consumer attached after: yes
```

Log lines produced (exactly the required timestamped transition record):

```
2026-12-04 15:27:49 repaired /data/local/tmp/ubuntu2604-display.sock: /data/local/tmp/__dummy_nonexistent__.sock -> /data/local/Droidspaces/Net/anland-7e09….sock
2026-12-04 15:27:53 repaired /data/local/tmp/display_daemon.sock: MISSING -> /data/local/Droidspaces/Net/anland-7e09….sock
2026-12-04 15:27:56 repaired /data/local/tmp/display_daemon.sock: /data/local/Droidspaces/Net/anland-ab00edc9….sock -> /data/local/Droidspaces/Net/anland-7e09….sock
2026-12-04 15:27:56 repaired /data/local/tmp/ubuntu2604-display.sock: /data/local/Droidspaces/Net/anland-ab00edc9….sock -> /data/local/Droidspaces/Net/anland-7e09….sock
```

Repair latency was **2–4 s** (2 s poll). The consumer stayed attached throughout — the display was
never interrupted.

**Sandbox suite** (isolated `net/` + `tmp/` + `run/`, real AF_UNIX listeners created with
`toybox nc -U -l -s`), run to exercise paths that cannot be safely forced on the live socket:

```
### T0 boot: both links seeded                                        PASS
### T1 stale-on-disk must never win (asock -> dead+newest file)      PASS stale rejected
### T2 broken links with NOTHING listening -> no guessing            PASS: no bogus target created
### T3 new live broker appears -> both links heal to it              PASS
### T4 single-instance guard                                         PASS refused instantly, pidfile unchanged
### T5 idempotency: no churn while healthy                           PASS: zero log lines while healthy
### T6 TERM removes its own pidfile                                  PASS: pidfile cleaned on TERM
```

T1 is the important one: the `asock` file was pointed at a socket that had been killed *and then
`touch`ed* so it was the newest file on disk. The watcher still chose the genuinely listening socket.

**`service.sh` idempotency** — invoked three times total against the live system:

```
=== daemon PIDs BEFORE (baseline) ===
sup.pid                    2354
brightness-sup.pid         2318
touchpad-sup.pid           2330
anland-sock-watch.pid      22305

=== run service.sh twice more ===
watcher pidfile: 5087 -> 5087
PASS: watcher not duplicated/restarted
=== all watcher instances ===
 5087 sh /data/adb/u2604-mali-host/anland-sock-watch.sh

=== the 3 daemons unchanged? ===
sup.pid                2354
brightness-sup.pid     2318
touchpad-sup.pid       2330
```

The three pre-existing daemons kept their **original PIDs** across every re-invocation, and exactly
one watcher exists. Final live state: watcher PID `9486`, `PPID=1` (properly detached), 1 instance.

### 1.5 Files changed — Task 1

| Path | Action | md5 |
|---|---|---|
| `/data/adb/u2604-mali-host/anland-sock-watch.sh` | **new** (`0755`) | `9544bc70f45d6621d74556c4fec91642` |
| `/data/adb/modules/u2604_mali_host/service.sh` | **edited** (additive, `0755`) | `4a7d2cfc05e788b23b7d64fe31450e8a` |
| `/data/adb/modules/u2604_mali_host/service.sh.bak-anlandsock` | **new backup** of the pre-edit file | `74871919ca9ae2c31303609b190fe4ae` |
| `~/build/xring-o1/boot-hardening/anland-sock-watch.sh` | **new** mirror | `9544bc70f45d6621d74556c4fec91642` |
| `~/build/xring-o1/boot-hardening/service.sh` | **new** mirror | `4a7d2cfc05e788b23b7d64fe31450e8a` |

Runtime files (created automatically): `/data/adb/u2604-mali-host/anland-sock-watch.pid`,
`/data/local/tmp/mb-sock-ubuntu2604/anland-sock-watch.log` (rotates itself at 256 KiB).

---

## Task 2 — `u2604-volume-sync.service` boot auto-start

### 2.1 Investigation

Original unit (`/etc/systemd/user/u2604-volume-sync.service`):

```ini
[Unit]
Description=u2604 bidirectional volume sync (HyperOS STREAM_MUSIC <-> GNOME PipeWire)
After=pipewire.service pipewire-pulse.service wireplumber.service
Wants=pipewire.service pipewire-pulse.service
PartOf=graphical-session.target          # <-- problem 2

[Service]
Type=simple
ExecStart=/usr/local/bin/u2604-volume-sync
Restart=always                           # <-- masks problem 2 as churn, not failure
RestartSec=2

[Install]
WantedBy=graphical-session.target        # <-- problem 1
```

`systemctl --user status` said `enabled`, and `graphical-session.target.wants/` did contain the
symlink — so `enable` was *not* the issue. The journal shows what actually happens:

```
Dec 04 14:51:28 ubuntu2604 systemd[163]: org.gnome.Shell@ubuntu.service: Failed with result 'timeout'.
Dec 04 14:51:28 ubuntu2604 systemd[163]: Dependency failed for gnome-session@ubuntu.target
Dec 04 14:51:28 ubuntu2604 systemd[163]: Stopping u2604-volume-sync.service ...
Dec 04 14:51:29 ubuntu2604 systemd[163]: Stopped  u2604-volume-sync.service
```

and `/var/log/u2604-volume-sync.log` shows a SIGTERM every ~100 s, exactly matching gnome-shell's
notify timeout:

```
=== deltas between shutdowns (seconds) ===
100 99 99 100 100 99 100 100 17 104 77
```

Three distinct defects, all confirmed:

1. **`WantedBy=graphical-session.target`** — that target is `RefuseManualStart=yes` and is only
   reached once gnome-shell reports READY. While Task 1's stale socket blocked gnome-shell, the
   target was *never reached*, so the unit was never pulled in → `inactive` after reboot.
2. **`PartOf=graphical-session.target`** — every `gnome-session-shutdown.target` activation SIGTERMed
   the service. That killed the `pactl subscribe` child each time and re-ran `startup_sync()` on
   restart, which **rewrites the sink volume** — the audible-churn risk.
3. **`Restart=always`** — restarted even after a deliberate stop, hiding the real problem.

Also verified there is **no genuine graphical dependency**: `grep -nE "DISPLAY|WAYLAND|X11|gdk|gtk"`
over `/usr/local/bin/u2604-volume-sync` returns nothing. The program only uses `pactl` and a Unix
socket to `/opt/mb-sock/brightness.sock`. It does not need a session at all.

Environment facts supporting `default.target`: `user@1000.service` is `active`, `Linger=yes`
(`/var/lib/systemd/linger/ubuntu` exists), `default.target` is `active`, and PipeWire is socket
activated (`pipewire.socket` + `pipewire-pulse.socket` are in `sockets.target.wants/`, both `active`).

### 2.2 Fixed unit

Backed up to `/root/u2604-volume-sync.backup/u2604-volume-sync.service.orig` (plus the old
`graphical-session.target.wants` symlink) before any change.

```ini
[Unit]
Description=u2604 bidirectional volume sync (HyperOS STREAM_MUSIC <-> GNOME PipeWire)
Wants=pipewire.service pipewire-pulse.service wireplumber.service
After=pipewire.service pipewire-pulse.service wireplumber.service

[Service]
Type=simple
ExecStart=/usr/local/bin/u2604-volume-sync
Restart=on-failure
RestartSec=3
Environment=PYTHONUNBUFFERED=1
StandardOutput=append:/var/log/u2604-volume-sync.log
StandardError=append:/var/log/u2604-volume-sync.log
Nice=5

[Install]
WantedBy=default.target
```

Deliberate choices:

- **`WantedBy=default.target`** — always reached, with or without a GNOME session.
- **`PartOf` removed entirely** — a session teardown no longer touches it.
- **`Restart=on-failure`** — exact for this program: `main()` returns `0` after SIGTERM (deliberate
  stop) and `1` on a fatal error, so clean stops are not restarted and crashes always are.
  `RestartSec=3` gives PipeWire room to come back.
- **`After=`/`Wants=` kept** on pipewire/pipewire-pulse/wireplumber, so ordering is still correct.

The `[Unit]` section carries the full rationale as comments, and `Documentation=` points back to
this report. The file is mirrored at
`~/build/xring-o1/boot-hardening/u2604-volume-sync.service`
(md5 `378014ccb66e82c826455280d8c4b251`).

### 2.3 Apply + verify

```
=== install new unit from the bind-mounted dir ===
--- key directives now:
Wants=pipewire.service pipewire-pulse.service wireplumber.service
After=pipewire.service pipewire-pulse.service wireplumber.service
Restart=on-failure
RestartSec=3
WantedBy=default.target

=== enable at default.target (as ubuntu) ===
Created symlink '/home/ubuntu/.config/systemd/user/default.target.wants/u2604-volume-sync.service'
          → '/etc/systemd/user/u2604-volume-sync.service'.
```

The old `graphical-session.target.wants` symlink was removed by `systemctl --user disable` before
re-enabling, so the unit is registered in exactly one place.

Verification results — **all required checks pass**:

```
=== PartOf must now be EMPTY (this is the fix) ===
PartOf=
WantedBy=default.target
Restart=on-failure
RestartSec=3

=== is-active / is-enabled ===
active
enabled

=== ordering after pipewire-pulse confirmed? ===
pipewire.service
pipewire-pulse.service
wireplumber.service

=== unit file verification (systemd-analyze) ===
rc=0

=== dependency graph ===
u2604-volume-sync.service
● └─default.target
```

`PartOf` empty and the unit gone from
`systemctl --user list-dependencies --reverse graphical-session.target` — the churn source is gone.

**Crash-restart test** (`Restart=on-failure` must actually work):

```
main pid=24592  killing with SIGKILL (simulated crash)
new main pid=24817
PASS: restarted after crash
NRestarts=1   Result=success
```

**Boot-equivalent test** (proves `default.target` really pulls it in, with no session involved):

```
=== BOOT SIMULATION: stop the unit, then let default.target pull it back ===
after stop: inactive
--- start default.target (boot equivalent) ---
is-active:  active
is-enabled: enabled
```

**Churn test** — 40 s watch, previously one SIGTERM every ~100 s:

```
signal15 count before=69  mainpid=25277
signal15 count after =69  mainpid=25277
PASS: no SIGTERM churn in 40s (was one every ~100s before)
PASS: same process, never restarted
```

**Volume untouched — no audio played at any point:**

| Moment | Volume | Mute |
|---|---|---|
| Before any change | `48% / -19.00 dB` | `no` |
| After install + restart | `48% / -19.13 dB` | `no` |
| After crash test | `48% / -19.13 dB` | `no` |
| After boot simulation | `48% / -19.13 dB` | `no` |

Still 48 %, unmuted, identical on the Android side (`startup: Android vol=48% muted=0`). The
`-19.00` → `-19.13 dB` delta is pure `pactl` percentage→step quantisation from the program's own
`startup_sync()`, not a change of level. **Nothing was played** — only `pactl get-*` and
`set-sink-volume 48%` were ever issued.

### 2.4 Files changed — Task 2

| Path | Action |
|---|---|
| `/etc/systemd/user/u2604-volume-sync.service` (in `ubuntu2604`) | **replaced** — `WantedBy=default.target`, `PartOf` removed, `Restart=on-failure`, `RestartSec=3`, `Documentation=` |
| `/home/ubuntu/.config/systemd/user/default.target.wants/u2604-volume-sync.service` | **created** (`systemctl --user enable`) |
| `/home/ubuntu/.config/systemd/user/graphical-session.target.wants/u2604-volume-sync.service` | **removed** (`systemctl --user disable`) |
| `/root/u2604-volume-sync.backup/` | **new backup** of the original unit + old symlink |
| `~/build/xring-o1/boot-hardening/u2604-volume-sync.service` | **new** mirror |

---

## Redlines — all respected

- `HANDOFF.md` — **never opened**.
- No reboot, no flash, no `sleep`/suspend of tablet or host.
- No `pkill -f`, no `killall`. Every process stop used an exact PID read from a pidfile
  (`kill -TERM <pid>`, `kill -KILL <pid>` in the deliberate crash test).
- Untouched and re-verified after all work:

| Component | Check | Result |
|---|---|---|
| `u2604-mali-bridge` | `sup.pid` = 2354, `mali.sock` present | ✅ |
| `u2604-touchpad-grabd` | `touchpad-sup.pid` = 2330, sockets present | ✅ |
| `u2604-brightnessd` | `brightness-sup.pid` = 2318, `brightness.sock` present | ✅ |
| `u2604-touchpad-bridge.service` | container unit untouched | ✅ |
| `dsh-focus@local`, `clock-left@u2604`, `android-brightness@u2604`, `snappy-swipe@u2604` | not touched | ✅ |
| `/home/ubuntu/sdcard` | not touched | ✅ |
| `chromium`, `ibus` | not touched | ✅ |
| `50-u2604-packagekit.rules` | not touched | ✅ |
| `gnome-shell` | PID 1027, running | ✅ |
| `com.anland.consumer` | PID 31594, attached to live broker | ✅ |

---

## Rollback

### Task 1 — remove the socket watcher

```bash
# 1) stop the watcher (exact PID from its pidfile — never pkill)
adb -s <ADB-SERIAL> shell su -c \
  'W=$(cat /data/adb/u2604-mali-host/anland-sock-watch.pid); [ -d /proc/$W ] && kill -TERM $W'

# 2) restore the original service.sh (drops the registration block)
adb -s <ADB-SERIAL> shell su -c \
  'cp -f /data/adb/modules/u2604_mali_host/service.sh.bak-anlandsock \
         /data/adb/modules/u2604_mali_host/service.sh && chmod 0755 /data/adb/modules/u2604_mali_host/service.sh'

# 3) optionally remove the script, pidfile and log
adb -s <ADB-SERIAL> shell su -c \
  'rm -f /data/adb/u2604-mali-host/anland-sock-watch.sh \
         /data/adb/u2604-mali-host/anland-sock-watch.pid \
         /data/local/tmp/mb-sock-ubuntu2604/anland-sock-watch.log'
```

Verify the restore: `md5sum /data/adb/modules/u2604_mali_host/service.sh` must be
`74871919ca9ae2c31303609b190fe4ae`.

Rolling back only the registration (keeping the script available for manual runs) is step 1 + 2.

### Task 2 — restore the original unit

```bash
DS=/data/local/Droidspaces/bin/droidspaces
CFG=/data/local/Droidspaces/Containers/ubuntu2604/container.config

adb -s <ADB-SERIAL> shell su -c "$DS -C $CFG run -- /bin/bash -c '
  U=\$(id -u ubuntu)
  su - ubuntu -c \"XDG_RUNTIME_DIR=/run/user/\$U systemctl --user disable u2604-volume-sync.service\"
  install -o root -g root -m 0644 /root/u2604-volume-sync.backup/u2604-volume-sync.service.orig \
          /etc/systemd/user/u2604-volume-sync.service
  su - ubuntu -c \"XDG_RUNTIME_DIR=/run/user/\$U systemctl --user daemon-reload\"
  su - ubuntu -c \"XDG_RUNTIME_DIR=/run/user/\$U systemctl --user enable u2604-volume-sync.service\"
  su - ubuntu -c \"XDG_RUNTIME_DIR=/run/user/\$U systemctl --user restart u2604-volume-sync.service\"
'"
```

Note this restores the *old broken* behaviour (inactive after a reboot without a GNOME session).
A partial rollback that keeps the fix but reverts only the restart policy is also safe: change
`Restart=on-failure`/`RestartSec=3` back to `Restart=always`/`RestartSec=2` and `daemon-reload`.

---

## Notes / remaining observations

- **The two problems were one incident.** With the display socket stale, `graphical-session.target`
  is never reached, so *anything* gated on it silently never starts. The watcher (Task 1) is the real
  fix; the volume-sync change (Task 2) makes that unit immune to session failures in future. Worth
  auditing other user units for `WantedBy=graphical-session.target` if the same symptom reappears.
- **`/proc/net/unix` is the authority, not `ls -t`.** Verified on the live device that all 6 stale
  `anland-*.sock` files are absent from the LISTEN list, so the watcher's primary signal is exact.
- **Watcher log rotation** is self-managed (256 KiB → `.log.1`), so it cannot grow unbounded on a
  long-lived tablet.
- **`flock` is unusable from `/system/bin/sh` on this device** ("Bad file descriptor" for every
  variant tried, including inherited fd 9). The single-instance guarantee therefore relies on the
  pidfile + `/proc/<pid>/cmdline` check, matching the existing supervisors — and it was tested
  (sandbox T4: second copy exits in <1 s, pidfile unchanged).
- **First-boot ordering caveat:** the watcher may start before Droidspaces has created the broker
  socket. That is handled by design — with nothing listening it touches nothing and keeps polling,
  then heals within 2 s of the socket appearing.
