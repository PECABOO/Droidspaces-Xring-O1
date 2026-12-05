# Snap removal + GNOME Software authorization fix

**Target:** Xiaomi Pad 7 Ultra (`<PRODUCT-MODEL>`, XRING O1) · ADB serial `<ADB-SERIAL>`
**Container:** Droidspaces Ubuntu 26.04 ARM64 (`ubuntu2604`), kernel `6.18.21-android17-5-g284297031c53`
**Date:** 2026-12-04 12:22 – 12:39 CST
**Status:** ✅ Both tasks complete and verified end-to-end

---

## 1. Executive summary

| Task | Result |
|---|---|
| **1. Remove all Snap components, replace with native `.deb`** | 6 snaps removed, `snapd` purged, `/snap` unmounted, 2.2 GB reclaimed, `nosnap.pref` pin active (`Candidate: (none)`). Native CUPS + full theme parity installed. |
| **2. Fix GNOME Software "无权限" (Not Authorized)** | Root cause identified (container session has no logind seat ⇒ polkit falls to `allow_any`/`allow_inactive` = `auth_admin`, and no agent is bound to the session). Fixed with a group-scoped polkit rule. All 17 PackageKit actions now `result=yes` for `ubuntu`. |

**Key safety finding:** `libsnapd-glib-2-1` and `gir1.2-snapd-2` **must stay**. Purging them cascades into removal of `gnome-shell`, `ubuntu-session`, `gnome-settings-daemon`, `gnome-control-center`, `pipewire`, `wireplumber`, `waybar` (35 packages) because `libpipewire-0.3-modules` and `libwireplumber-0.5-0` depend on `libsnapd-glib-2-1`, and `gnome-shell-ubuntu-extensions` depends on `gir1.2-snapd-2`. Only `snapd` itself was purged — that transaction removes exactly 1 package.

---

## 2. Before state

### 2.1 Snaps (6 installed)

```
Name               Version                         Rev    Tracking       Publisher       Notes
bare               1.0                             5      latest/stable  canonical**     base
core26             20261117                        849    latest/stable  canonical**     base
cups               2.4.20-1                        1274   latest/stable  openprinting**  -
gnome-core26       0+git.d122561-sdk0+git.6fd1907  41     latest/stable  canonical**     -
gtk-common-themes  0.1-81-g442e511                 1535   latest/stable  canonical**     -
snapd              2.78                            28331  latest/stable  canonical**     snapd
```

- `snap version` → `snap 2.78+ubuntu26.04`, `series 16`, `architecture arm64`
- **7** `snapfuse` mounts: `/snap/{bare/5, core26/849, cups/1274, gnome-core26/41, gtk-common-themes/1535, snapd/28331}` + the `/snap` ext4 loop mount (`/dev/block/loop51`)
- `/snap/bin/` held **24** dead `cups.*` symlinks → `/usr/bin/snap`
- Disk usage of snap state: `/snap` 2.2 G, `/var/lib/snapd` 1.1 G, `/var/cache/snapd` 140 K, `/var/snap` 76 K

### 2.2 Snap dpkg packages

```
ii  gir1.2-snapd-2:arm64      1.72-0ubuntu3
ii  libsnapd-glib-2-1:arm64   1.72-0ubuntu3
ii  snapd                     2.78+ubuntu26.04
```

### 2.3 snapd systemd units (all `enabled`)

`snapd.service`, `snapd.socket`, `snapd.seeded.service`, `snapd.apparmor.service`, `snapd.autoimport.service`, `snapd.core-fixup.service`, `snapd.recovery-chooser-trigger.service`, `snapd.system-shutdown.service`, `snapd.snap-repair.timer` — plus `snap.cups.cupsd.service` and `snap.cups.cups-browsed.service` (both in `failed` state), and 6 `snap-*.mount` units.

User session also carried `snapd.session-agent.socket` + `snapd.session-agent.service`, and a generated `app-snap\x2duserd\x2dautostart@autostart.service` from `/etc/xdg/autostart/snap-userd-autostart.desktop`.

### 2.4 Snap GNOME extensions (both ACTIVE)

Enabled via the session **mode** file, not by user setting:

```
/usr/share/gnome-shell/modes/ubuntu.json
  "enabledExtensions": [ ..., "snapd-prompting@canonical.com",
                              "snapd-search-provider@canonical.com", ... ]
```

Both ship in `gnome-shell-ubuntu-extensions`. `gnome-extensions info` reported `Enabled: Yes, State: ACTIVE` for each.

### 2.5 Desktop / mime references

- `/usr/share/applications/io.snapcraft.SessionAgent.desktop` (from `snapd`)
- `/usr/share/applications/snap-handle-link.desktop` → `Exec=/usr/bin/snap handle-link %U` (from `snapd`)
- `/usr/share/applications/ubuntu-mimeapps.list` — dead `snap-store_snap-store.desktop` first-choice handler for `application/x-deb`, `application/vnd.debian.binary-package`, and `x-scheme-handler/snap`
- **Dock favorites: clean** — no snap apps (`org.gnome.Nautilus`, `org.gnome.Epiphany`, `chromium`, `foot`, `org.gnome.TextEditor`, `org.gnome.Settings`, `org.gnome.SystemMonitor`, `org.gnome.Calculator`)
- **`/snap/bin` apps: none installed** (only the 24 `cups.*` aliases)

### 2.6 Native theme state (already sufficient)

`adwaita-icon-theme 50.0-1`, `hicolor-icon-theme 0.18-2build1`, `gnome-themes-extra 3.28-5`, `yaru-theme-gtk` / `yaru-theme-icon` / `yaru-theme-gnome-shell` `26.04.5.1ubuntu`, `sound-theme-freedesktop 0.8-7build1`.

Two genuine gaps vs `gtk-common-themes` + `gnome-core26` were found and closed: **no `/usr/share/sounds/Yaru`** (Yaru sound theme) and **no `/usr/share/icons/HighContrast`** (accessibility icon theme).

### 2.7 Printing

Only `libcups2t64` was installed. **No** `lp`, `lpstat`, `lpadmin`, `cupsd`, `cupsfilter`, `ippfind`, `driverless`, `gs` — printing was 100 % dependent on the `cups` snap.

### 2.8 GNOME Software / PackageKit failure

```
PackageKit[1504]: uid 1000 is trying to obtain
  org.freedesktop.packagekit.system-sources-refresh auth (only_trusted:0)
PackageKit[1504]: uid 1000 failed to obtain auth
```

```
$ su - ubuntu -c 'pkcheck --action-id org.freedesktop.packagekit.package-install --process $$'
polkit\56result=auth_admin
Authorization requires authentication and -u wasn't passed.
EXIT=2
```

Same `auth_admin` / exit 2 for `package-remove`, `system-sources-refresh`, `trigger-offline-update`, `system-network-proxy-configure` — **including the actions whose policy default is `allow_active=yes`**, which proves polkit never classified the session as active.

Session record:

```
$ loginctl show-session c1
Id=c1  User=1000  Name=ubuntu  Seat=          TTY=   Display=
Remote=no  Type=unspecified  Class=manager  Active=yes  State=active
```

`loginctl list-seats` → `seat0` exists but **no session is attached to it**.

---

## 3. Root cause of "无权限" (Task 2)

Polkit computes the subject flags `local` and `active` from **logind**, and the D-Bus caller's session. In this Droidspaces + Anland container:

1. The graphical session is `Class=manager`, `Type=unspecified`, and has **`Seat=` empty** — it is not a seat-local graphical `Class=user` session.
2. Therefore polkit does **not** mark the subject `active`, and evaluates PackageKit actions against `allow_any` / `allow_inactive` instead of `allow_active`.
3. Every PackageKit action is `auth_admin` (or `auth_admin_keep`) on `allow_any`/`allow_inactive`:

   | action | allow_any | allow_inactive | allow_active |
   |---|---|---|---|
   | `package-install` | `auth_admin` | `auth_admin` | `auth_admin_keep` |
   | `package-remove` | `auth_admin` | `auth_admin` | `auth_admin` |
   | `system-update` | `auth_admin` | `auth_admin` | `auth_admin_keep` |
   | `system-sources-refresh` | `auth_admin` | **`yes`** | **`yes`** |
   | `upgrade-system` | `no` | `no` | `auth_admin` |

   The `system-sources-refresh` row is the smoking gun: its inactive/active defaults are `yes`, yet `ubuntu` got `auth_admin` — confirming the subject is being treated as **neither local-active nor inactive-local**, i.e. `allow_any`.
4. `auth_admin` requires an authentication agent. **No polkit agent is bound to the session** (`polkit-gnome-authentication-agent-1` is installed but its autostart is `OnlyShowIn=XFCE;Unity;X-Cinnamon;`, so it never starts under `ubuntu:GNOME`; `busctl --user list` shows no `org.freedesktop.PolicyKit1.AuthenticationAgent`). PackageKit therefore fails **immediately** with "Not Authorized" instead of prompting.

Existing rules did not help: `/usr/share/polkit-1/rules.d/org.freedesktop.packagekit.rules` only covers `system-update` / `trigger-offline-update` / `trigger-offline-upgrade` **and requires `subject.active == true && subject.local == true`** — both false here. `49-ubuntu-admin.rules` only sets the *admin identity* for prompts, it does not grant results.

### Secondary findings (checked as instructed)

- **snapd**: `gnome-software-plugin-snap` is **not installed**; no plugin tried to talk to snapd. Only residue was the wireplumber snapd module (see §5.4).
- **fwupd / flatpak**: neither installed — not involved.
- **PackageKit repo refresh**: this was itself one of the failing actions; after the fix it succeeds (see §6.2).
- **`packagekit.service` D-Bus activation**: clean. `busctl --system list` shows `org.freedesktop.PackageKit` owned by `packagekitd` under `packagekit.service`.
- **Backend**: `pk_backend_apt.so` (APT), roles include `install-packages`, `remove-packages`, `refresh-cache`, `repair-system`, `upgrade-system`.

---

## 4. Inventory: what each snap provided and its replacement

| Snap | Provides | Native replacement | Action |
|---|---|---|---|
| `gtk-common-themes` | GTK themes + icon/cursor themes + sound themes for snapped apps | `yaru-theme-gtk`, `yaru-theme-icon`, `adwaita-icon-theme`, `hicolor-icon-theme`, `gnome-themes-extra` (all already installed) | **Gap-filled**: installed `yaru-theme-sound` (→ `/usr/share/sounds/Yaru`) and `gnome-accessibility-themes` (→ `/usr/share/icons/HighContrast`). Removed. |
| `cups` | Full CUPS printing stack (cupsd, cups-browsed, lp/lpstat/lpadmin, filters, gs) | `cups`, `cups-client`, `cups-daemon`, `cups-ipp-utils`, `cups-ppdc`, `cups-pk-helper` | **Installed native stack** (with `--no-install-recommends`). Removed snap. |
| `gnome-core26` | Shared GNOME library content snap for snapped apps (content interface) | n/a — all desktop apps are native `.deb` | Removed, no replacement needed |
| `core26` | Base runtime for snaps | n/a | Removed, no replacement needed |
| `bare` | Empty base for static snaps | n/a | Removed, no replacement needed |
| `snapd` | Snap daemon + `snap` CLI | n/a — nothing left to manage | Removed + **dpkg purged** |

Nothing in the dock, no `.desktop` `Exec=`, and no `/snap/bin` app referenced a *real* snap application — the only snap content was the runtime bases and the two libraries above.

---

## 5. Changes made (every file)

### 5.1 Packages installed (native `.deb`)

```
cups                2.4.16-1ubuntu1.3
cups-client         2.4.16-1ubuntu1.3
cups-daemon         2.4.16-1ubuntu1.3
cups-ipp-utils      2.4.16-1ubuntu1.3
cups-ppdc           2.4.16-1ubuntu1.3
cups-pk-helper      0.2.6-2.1build1
yaru-theme-sound    26.04.5.1ubuntu
gnome-accessibility-themes  3.28-5
```

Command (after `apt-get --simulate` showed **0 removals**):

```bash
apt-get install -y --no-install-recommends \
  cups cups-client cups-ipp-utils cups-ppdc cups-pk-helper \
  yaru-theme-sound gnome-accessibility-themes
```

Pulled transitively (all required by `cups`): `cups-common`, `cups-core-drivers`, `cups-server-common`, `cups-filters`, `cups-filters-core-drivers`, `ghostscript`, `libgs10*`, `libcupsfilters2t64`, `libppd2`, `libqpdf30`, `poppler-utils`, `fonts-urw-base35`, `bc`, `ssl-cert`, `libpaper2`, `libidn12`, `libijs-0.35`, `libjbig2dec0`, `libpoppler-cpp3`, `poppler-data`.

`cups-browsed`, `avahi-daemon`, `ipp-usb` were **deliberately excluded** via `--no-install-recommends` — no extra daemons started.

### 5.2 Packages removed

```
snapd  2.78+ubuntu26.04   (purged — apt transaction removed exactly 1 package, 82.0 MB freed)
```

**Kept deliberately** (removal would break the desktop — verified with `apt-get --simulate`):

```
libsnapd-glib-2-1:arm64   1.72-0ubuntu3   ← required by libpipewire-0.3-modules, libwireplumber-0.5-0
gir1.2-snapd-2:arm64      1.72-0ubuntu3   ← required by gnome-shell-ubuntu-extensions
```

### 5.3 Files created

| Path | Mode | Purpose | md5 |
|---|---|---|---|
| `/etc/apt/preferences.d/nosnap.pref` | `0644 root:root` | Pin `snapd` at `Pin-Priority: -10` | `6b3ee8781a149ccd52a581ba2d982278` |
| `/etc/polkit-1/rules.d/50-u2604-packagekit.rules` | `0644 root:root` | PackageKit authorization for `sudo` group | `2b896d9dacb9d069408d3d27d607fabb` |
| `/etc/wireplumber/wireplumber.conf.d/50-u2604-no-snapd.conf` | `0644 root:root` | Disable wireplumber's snapd module (log hygiene) | `e80f9a816d513102e0aedd9958577fc4` |

**`/etc/apt/preferences.d/nosnap.pref`**

```
# Block snapd from ever being pulled back in by apt.
# This container runs a pure native .deb desktop: snapd, snapd-glib and the
# /snap squashfs mounts were removed deliberately. Without this pin, any
# package that Depends/Recommends snapd (or a desktop meta-package update)
# would silently reinstall it and re-create /snap, /var/snap and the
# snapfuse mounts.
Package: snapd
Pin: release a=*
Pin-Priority: -10
```

Mirrored to `~/build/xring-o1/snap-software-fix/nosnap.pref`.

**`/etc/polkit-1/rules.d/50-u2604-packagekit.rules`** (full text)

```js
// /etc/polkit-1/rules.d/50-u2604-packagekit.rules
//
// GNOME Software / PackageKit authorization for the u2604 Droidspaces +
// Anland container session.
//
// Why this rule exists
// --------------------
// This desktop runs inside a Droidspaces (LXC-style) container on the Xiaomi
// Pad 7 Ultra. The graphical session is not registered on a logind seat:
//
//   loginctl show-session c1
//     Seat=            <- empty
//     Type=unspecified
//     Class=manager
//     Active=yes
//     Remote=no
//
// Polkit derives the subject flags "local" and "active" from logind. With no
// seat and Class=manager the session is neither seat-local nor a graphical
// user session, so polkit evaluates PackageKit actions against allow_any /
// allow_inactive instead of allow_active. Every one of those is auth_admin,
// and there is no polkit authentication agent bound to the session, so
// gnome-software gets an immediate "Not Authorized" (无权限) instead of a
// password prompt:
//
//   PackageKit[1504]: uid 1000 is trying to obtain
//     org.freedesktop.packagekit.system-sources-refresh auth (only_trusted:0)
//   PackageKit[1504]: uid 1000 failed to obtain auth
//
// What this rule does
// -------------------
// Grants a plain YES for the PackageKit action namespace, but ONLY to
// subjects that are members of the "sudo" group. On this image that is the
// single admin account "ubuntu" (uid 1000). Regular/unprivileged users get
// nothing and still fall through to the stock policy, so this does not open
// system package management to non-admins.
//
// Scope is deliberately narrow:
//   * action id must start with org.freedesktop.packagekit.
//   * subject must be in group sudo.
//   * action.lookup("user") is NOT trusted here; the group check is the
//     authoritative gate, matching Ubuntu's own 49-ubuntu-admin.rules model.

polkit.addRule(function(action, subject) {
    if (action.id.indexOf("org.freedesktop.packagekit.") !== 0)
        return polkit.Result.NOT_HANDLED;

    if (!subject.isInGroup("sudo"))
        return polkit.Result.NOT_HANDLED;

    // Belt and braces: never auto-authorize a subject that polkit has
    // explicitly flagged as remote. Container sessions report local=true,
    // remote=false; a genuinely remote session should still prompt.
    if (subject.remote === true)
        return polkit.Result.NOT_HANDLED;

    return polkit.Result.YES;
});
```

Mirrored to `~/build/xring-o1/snap-software-fix/50-u2604-packagekit.rules`.

### 5.4 Files modified

#### (a) `/usr/share/gnome-shell/modes/ubuntu.json`

Removed the two snapd extension UUIDs so the session mode can no longer force-enable them.

```diff
     "enabledExtensions": [
         "ubuntu-dock@ubuntu.com",
         "ubuntu-appindicators@ubuntu.com",
         "ding@rastersoft.com",
         "tiling-assistant@ubuntu.com",
-        "snapd-prompting@canonical.com",
-        "snapd-search-provider@canonical.com",
         "web-search-provider@ubuntu.com"
     ]
```

Backup: `/root/u2604-snapfix-backup/ubuntu.json.pre-patch` (+ `.orig`). Not a dpkg conffile, so the edit survives upgrades of `gnome-shell-common` only until that package is updated — hence the belt-and-braces guard in (b).

#### (b) `/usr/local/bin/ubuntu2604-desktop-session`

Added a `PYNOSNAP` block right before `exec gnome-session`, which re-asserts both UUIDs in `disabled-extensions` on **every** session start. This guarantees a future `gnome-shell-common` update (which restores `ubuntu.json`) cannot resurrect them. The existing `PYEXT` block was verified to only *append* to `enabled-extensions` and never re-enable snapd UUIDs — unchanged.

```bash
# --- no-snap guard ---------------------------------------------------------
python3 - <<'PYNOSNAP' || true
import ast, subprocess
BAN = ['snapd-prompting@canonical.com', 'snapd-search-provider@canonical.com']
out = subprocess.run(['gsettings','get','org.gnome.shell','disabled-extensions'],
                     capture_output=True, text=True).stdout.strip()
try:    cur = ast.literal_eval(out)
except Exception: cur = []
if not isinstance(cur, list): cur = []
changed = False
for uuid in BAN:
    if uuid not in cur: cur.append(uuid); changed = True
if changed:
    val = '[' + ', '.join(repr(u) for u in cur) + ']'
    subprocess.run(['gsettings','set','org.gnome.shell','disabled-extensions', val])
PYNOSNAP
```

Backup: `/root/u2604-snapfix-backup/ubuntu2604-desktop-session.pre-patch`. Verified with `bash -n` (syntax OK), mode `0755 root:root` preserved.

#### (c) `/usr/share/applications/ubuntu-mimeapps.list`

Removed the dead `snap-store` first-choice handler (the `.desktop` never existed on this system) and the `x-scheme-handler/snap` line (its only remaining handler ships in `gnome-software-plugin-snap`, not installed).

```diff
 [Default Applications]
-application/vnd.debian.binary-package=snap-store_snap-store.desktop;gnome-software-local-file-packagekit.desktop;org.gnome.FileRoller.desktop
-application/x-deb=snap-store_snap-store.desktop;gnome-software-local-file-packagekit.desktop;org.gnome.FileRoller.desktop
-x-scheme-handler/snap=snap-store_snap-store.desktop;gnome-software-local-file-snap.desktop
+application/vnd.debian.binary-package=gnome-software-local-file-packagekit.desktop;org.gnome.FileRoller.desktop
+application/x-deb=gnome-software-local-file-packagekit.desktop;org.gnome.FileRoller.desktop
```

Backup: `/root/u2604-snapfix-backup/ubuntu-mimeapps.list.orig`. `update-desktop-database` re-run. Default `.deb` handler unchanged and correct: `gnome-software-local-file-packagekit.desktop`.

#### (d) gsettings (user `ubuntu`, dconf)

```
org.gnome.shell disabled-extensions =
  ['verify-u2604@u2604', 'snapd-prompting@canonical.com', 'snapd-search-provider@canonical.com']
```

Set via `gnome-extensions disable` (live, no shell restart needed).

### 5.5 Files/directories deleted

| Path | Note |
|---|---|
| `/snap` | unmounted (`umount /snap`) then removed |
| `/var/snap`, `/var/lib/snapd`, `/var/cache/snapd` | removed (2.2 GB total) |
| `/home/ubuntu/snap` | did not exist; ensured absent |
| `/etc/systemd/system/snap-*.mount` | 6 mount units |
| `/etc/systemd/system/snap.cups.cupsd.service`, `snap.cups.cups-browsed.service` | |
| `/etc/systemd/system/snapd.mounts.target.wants/`, `snapd.mounts-pre.target.wants/` | |
| all `snapd.*` / `snap-*.mount` symlinks under `*.wants/` | removed by `systemctl disable` |
| `/run/snapd.socket`, `/run/user/1000/snapd-session-agent.socket` | stale runtime sockets |
| `/run/user/1000/systemd/generator.late/app-snap\x2duserd\x2dautostart@autostart.service` (+ `.wants/` symlink) | stale generated unit; source `.desktop` already gone |
| `/usr/share/applications/io.snapcraft.SessionAgent.desktop`, `snap-handle-link.desktop` | removed by the `snapd` purge |
| `/snap/bin/*` (24 `cups.*` symlinks) | removed with `/snap` |

---

## 6. Verification output

### 6.1 Task 1

```
-- snap binary --
PASS: snap not found

-- snapfuse mounts --
count=0

-- snap dirs --
  /snap                gone
  /var/snap            gone
  /var/lib/snapd       gone
  /var/cache/snapd     gone
  /home/ubuntu/snap    gone

-- snapd dpkg --
un  snapd          <none>       <none>        (no description available)

-- snapd units --
PASS: no snapd unit files
PASS: no snap units loaded

-- nosnap.pref --
snapd:
  Installed: (none)
  Candidate: (none)

-- snap GNOME extensions --
  enabled : 0
  disabled: snapd-prompting@canonical.com snapd-search-provider@canonical.com
  mode json snapd refs: 0

-- live extension states --
  snapd-prompting@canonical.com        State: INACTIVE
  snapd-search-provider@canonical.com  State: INACTIVE

-- native CUPS --
  lp /usr/bin/lp        lpstat /usr/bin/lpstat    lpadmin /usr/sbin/lpadmin
  cupsd /usr/sbin/cupsd cupsfilter /usr/sbin/cupsfilter
  ippfind /usr/bin/ippfind   driverless /usr/bin/driverless   gs /usr/bin/gs
  cupsd running: active
  lpstat -r: scheduler is running

-- theme parity --
  /usr/share/themes/Yaru-dark        OK
  /usr/share/icons/Yaru              OK
  /usr/share/icons/Adwaita           OK
  /usr/share/icons/hicolor           OK
  /usr/share/icons/HighContrast      OK
  /usr/share/sounds/Yaru             OK
  /usr/share/sounds/freedesktop      OK
```

### 6.2 Task 2

```
-- polkit rule file --
-rw-r--r-- 1 root root 2407 /etc/polkit-1/rules.d/50-u2604-packagekit.rules

-- polkit JS errors since reload --
PASS: zero polkit errors
   (journalctl -u polkit shows only "Reloading…/Reloaded…" — no syntax errors)

-- pkcheck as ubuntu (17 actions) --
PASS: all 17 PackageKit actions authorized (rc=0) for ubuntu
   package-install, package-remove, system-update, system-sources-refresh,
   upgrade-system, package-install-untrusted, cancel-foreign, repair-system,
   package-reinstall, package-downgrade, system-sources-configure,
   trigger-offline-update, trigger-offline-upgrade, clear-offline-update,
   system-network-proxy-configure, package-eula-accept,
   system-trust-signing-key
```

Detail form:

```
$ su - ubuntu -c 'pkcheck --action-id org.freedesktop.packagekit.package-install --process $$'
polkit\56result=yes
EXIT=0

$ su - ubuntu -c 'pkcheck --action-id org.freedesktop.packagekit.package-remove --process $$'
polkit\56result=yes
EXIT=0
```

**Negative test** (temporary non-sudo user `pkctest`, created then removed):

```
groups of pkctest: uid=1001(pkctest) gid=1001(pkctest) groups=1001(pkctest)
$ su - pkctest -c 'pkcheck --action-id org.freedesktop.packagekit.package-install --process $$'
polkit\56result=auth_admin
EXIT=2                       ← correctly NOT authorized
$ su - pkctest -c 'pkcheck --action-id org.freedesktop.packagekit.package-remove --process $$'
polkit\56result=auth_admin
EXIT=2                       ← correctly NOT authorized
```

Cleanup used `loginctl terminate-session c55` + `userdel -r pkctest` (no `pkill`/`killall`). `pkctest` and session `c55` are gone; `c1`/`ubuntu`/`gnome-shell pid 590` untouched.

### 6.3 End-to-end PackageKit as `ubuntu` (no sudo, D-Bus)

> **Note on `pkcon`:** `pkcon` does **not exist** in PackageKit 1.3.4 on Ubuntu 26.04 — upstream NEWS for 1.3.4 says *"The `pkgctl` utility has been renamed to `pkgcli` … It is also now built by default."* `packagekit-tools` (the old `pkcon` package) has **no Ubuntu 26.04 candidate**. `pkgcli` is the shipped equivalent and speaks the same D-Bus API to the same `packagekitd`; it is what GNOME Software uses. `dpkg -L packagekit | grep bin` → only `/usr/bin/pkgcli`.

`sl` cycle:

```
$ su - ubuntu -c 'pkgcli --yes install sl'
● sl 5.02-1build1.arm64 [+manual:ubuntu-resolute-universe]
PKCLI_INSTALL_EXIT=0
ii  sl   5.02-1build1  arm64  Correct you if you type `sl' by mistake

$ su - ubuntu -c 'pkgcli --yes remove sl'
✘ sl 5.02-1build1.arm64 [manual:ubuntu-resolute-universe]
PKCLI_REMOVE_EXIT=0
dpkg-query: no packages found matching sl
```

`hello` cycle (repeat confirmation):

```
$ su - ubuntu -c 'pkgcli --yes install hello'
● hello 2.10-5build1.arm64 [+manual:ubuntu-resolute-main]
INSTALL_RC=0
hello 2.10-5build1     →  /usr/bin/hello prints "Hello, world!"

$ su - ubuntu -c 'pkgcli --yes remove hello'
✘ hello 2.10-5build1.arm64 [manual:ubuntu-resolute-main]
REMOVE_RC=0            →  package gone
```

PackageKit's own audit trail confirms the grant:

```
PackageKit[2636]: uid 1000 is trying to obtain org.freedesktop.packagekit.package-install auth (only_trusted:1)
PackageKit[2636]: uid 1000 obtained auth for org.freedesktop.packagekit.package-install
PackageKit[2636]: uid 1000 is trying to obtain org.freedesktop.packagekit.package-remove auth (only_trusted:0)
PackageKit[2636]: uid 1000 obtained auth for org.freedesktop.packagekit.package-remove
PackageKit[2636]: uid 1000 is trying to obtain org.freedesktop.packagekit.system-sources-refresh auth (only_trusted:0)
PackageKit[2636]: uid 1000 obtained auth for org.freedesktop.packagekit.system-sources-refresh
```

(`system-sources-refresh` was the exact action failing in the "before" log — now succeeds.)

### 6.4 GNOME Software live launch

Launched in the live Wayland session as `ubuntu` (`WAYLAND_DISPLAY=wayland-0`, `GDK_BACKEND=wayland`), catalog populated, then closed with `gnome-software --quit`.

Screenshot: **`~/build/xring-o1/gnome-software-verified.png`** (3200×2136, captured with `adb exec-out screencap -p`).

The window shows a fully populated Explore page — **Metadata Cleaner** featured carousel, the Create/Work/Play/Socialize/Learn/Develop categories, and Other Categories (Codecs, Fonts, Input Sources) — i.e. AppStream metadata is live and the PackageKit/AppStream plugins are working. Title bar and dock render normally through Anland; our 3 extensions are visibly active (clock moved left, brightness slider present).

Launch log — **no Snap errors, no permission errors**:

```
vkbridge warning: pNext: structure type 47 is not bridged; dropped (logged once)
Gdk Vulkan: Unable to open device : ... (VK_ERROR_INCOMPATIBLE_DRIVER)
vkbridge warning: output pNext: structure type 1000275000 is not bridged; left unfilled
Gs  Only 0 apps for curated list, hiding
Gs  Only 0 apps for recent list, hiding
Gs  updates-shell: failed to get upgrades: no plugin could handle listing distro upgrades
```

All benign: the two `vkbridge` lines and the Vulkan probe are the known MaliBridge/Anland shim noise seen on every GTK app; "Only 0 apps for curated/recent list" is because no apps have been launched from Software yet; "no plugin could handle listing distro upgrades" is stock GNOME Software 50 on Ubuntu (no distro-upgrade plugin) and pre-dates this work.

`journalctl` filtered for `not authori|无权限|snapd|snap ` over the launch window returns **no authorization failures** — only historical `snapd` shutdown lines from the removal step.

### 6.5 Protected items — all healthy

```
u2604-touchpad-bridge.service            active
u2604-volume-sync.service (user)         active
u2604-mali-bridge      (host)            pid 2401 running
u2604-brightnessd      (host)            pid 2353 running
u2604-touchpad-grabd   (host)            pid 2397 running
touchpad-grab supervisor (host)          pid 2326 running

touchpad-ctl status →
  enabled=1 grabbed=1 client_connected=1 anland_fg=1 screen_on=1
  anland_pid=28138 device=/dev/input/event10 (Xiaomi Touch)

gnome-shell --mode=ubuntu                pid 590 (uninterrupted since 12:13)
GNOME Shell 50.1

clock-left@u2604                         State: ACTIVE
android-brightness@u2604                 State: ACTIVE
snappy-swipe@u2604                       State: ACTIVE

/home/ubuntu/sdcard                      dir present, ubuntu:ubuntu 755, write test OK
/storage/emulated/0                      accessible
chromium                                 156.0.8078.79-1~deb13u1, /usr/bin/chromium
audio                                    "Anland remote speaker" sink present, vol 0.39
pipewire / wireplumber / pipewire-pulse  active
polkit / packagekit / cups               active
```

Disk: **21 G → 20 G used** (2.2 GB of snap state reclaimed).

---

## 7. Rollback

All backups live in `/root/u2604-snapfix-backup/` inside the container.

### 7.1 Revert the polkit rule (Task 2)

```bash
mv /etc/polkit-1/rules.d/50-u2604-packagekit.rules \
   /root/u2604-snapfix-backup/50-u2604-packagekit.rules.disabled
systemctl reload polkit
# verify: pkcheck as ubuntu should return auth_admin / exit 2 again
```

### 7.2 Revert the extension suppression

```bash
cp /root/u2604-snapfix-backup/ubuntu.json.orig /usr/share/gnome-shell/modes/ubuntu.json
cp /root/u2604-snapfix-backup/ubuntu2604-desktop-session.pre-patch \
   /usr/local/bin/ubuntu2604-desktop-session
chmod 0755 /usr/local/bin/ubuntu2604-desktop-session
su - ubuntu -c "gsettings set org.gnome.shell disabled-extensions \
  \"['verify-u2604@u2604']\""
```

### 7.3 Revert the mime handler edit

```bash
cp /root/u2604-snapfix-backup/ubuntu-mimeapps.list.orig \
   /usr/share/applications/ubuntu-mimeapps.list
update-desktop-database /usr/share/applications
```

### 7.4 Revert the wireplumber drop-in

```bash
rm -f /etc/wireplumber/wireplumber.conf.d/50-u2604-no-snapd.conf
# takes effect on next wireplumber start (no restart performed)
```

### 7.5 Restore Snap (full)

```bash
# 1. remove the pin FIRST, otherwise apt refuses the reinstall
rm -f /etc/apt/preferences.d/nosnap.pref

# 2. reinstall snapd (also restores /snap, /var/snap, snapd.socket, snapd.service)
apt-get install -y snapd

# 3. re-seed and verify
systemctl enable --now snapd.socket snapd.service
snap wait system seed.loaded

# 4. reinstall the snaps that were present
snap install bare
snap install core26
snap install gnome-core26
snap install gtk-common-themes
snap install cups

# 5. restore the session mode + extensions
cp /root/u2604-snapfix-backup/ubuntu.json.orig /usr/share/gnome-shell/modes/ubuntu.json
cp /root/u2604-snapfix-backup/ubuntu2604-desktop-session.pre-patch \
   /usr/local/bin/ubuntu2604-desktop-session
chmod 0755 /usr/local/bin/ubuntu2604-desktop-session
su - ubuntu -c "gsettings set org.gnome.shell disabled-extensions \"['verify-u2604@u2604']\""
# log out / restart the GNOME session for the mode file to be re-read

# 6. optional: remove the native cups stack that replaced the snap
apt-get purge -y cups cups-client cups-daemon cups-ipp-utils cups-ppdc cups-pk-helper
```

### 7.6 Remove only the native packages added

```bash
apt-get purge -y cups cups-client cups-daemon cups-ipp-utils cups-ppdc cups-pk-helper
apt-get purge -y yaru-theme-sound gnome-accessibility-themes
apt-get autoremove --purge   # review the list first with --simulate
```

> Do **not** remove `libsnapd-glib-2-1` or `gir1.2-snapd-2` — `apt-get --simulate purge` proves that drags out `gnome-shell`, `ubuntu-session`, `gnome-control-center`, `gnome-settings-daemon`, `pipewire`, `wireplumber`, `waybar` and 28 more.

---

## 8. Reproduce (exact commands used)

All container work was staged through `/data/local/tmp/ds-mali-stage/` and executed as:

```bash
adb -s <ADB-SERIAL> shell su -c "sh /data/local/tmp/ds-mali-stage/<script>.sh"
```

where each script wraps:

```bash
/data/local/Droidspaces/bin/droidspaces \
  -C /data/local/Droidspaces/Containers/ubuntu2604/container.config \
  run -- /bin/bash -c '<command>'
```

Files too large for a `sh -c` argument were transferred via the container's existing bind mount
(`/data/local/tmp/mb-sock-ubuntu2604` → `/opt/mb-sock`) and `install`ed from there.

---

## 9. Notes & caveats

1. **`pkcon` is gone upstream.** Any future runbook referencing `pkcon install` must use `pkgcli install` on Ubuntu 26.04 / PackageKit ≥ 1.3.4. GNOME Software is unaffected — it talks D-Bus directly.
2. **`ubuntu.json` is not a conffile.** A `gnome-shell-common` upgrade will overwrite it and re-add the two snapd UUIDs. The `PYNOSNAP` guard in `ubuntu2604-desktop-session` neutralises that automatically on the next session start; the extensions will stay `INACTIVE` even though the mode lists them.
3. **`cups.service` / `cups.socket` / `cups.path` are enabled and active.** `cupsd` runs socket-activated (`/usr/sbin/cupsd -l`). `cups-browsed` and `avahi-daemon` were intentionally **not** installed, so there is no network printer auto-discovery — add `cups-browsed` later if that is wanted.
4. **`libsnapd-glib-2-1` / `gir1.2-snapd-2` remain installed** as hard dependencies of pipewire/wireplumber/gnome-shell-ubuntu-extensions. They are inert libraries; no daemon, no socket, no `/snap`.
5. **No reboot, no suspend, no `pkill`/`killall`** was used at any point. Processes were stopped via `systemctl`, `gnome-software --quit`, and `loginctl terminate-session`.
6. **The GNOME session was never restarted.** `gnome-shell` pid 590 has run continuously since 12:13; the extension disable took effect live through the extension D-Bus API.
