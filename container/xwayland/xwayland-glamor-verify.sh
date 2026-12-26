#!/bin/bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# =============================================================================
# xwayland-glamor-verify.sh — ONE-SHOT container-side session
#
# Everything below happens inside a SINGLE long `droidspaces run`, because many
# short container sessions make the host cgroup churn and have been observed to
# trigger stock-kernel memcg rstat stalls. Run it exactly once.
#
# What it does:
#   1. install the Anland-patched xwayland 2:24.1.10-1 (the build that carries
#      the XWAYLAND_GBM_DEVICE fallback patch), restore the smart
#      /usr/bin/Xwayland wrapper, apt-mark hold xwayland
#   2. clean restart of the PanVK desktop, record GS0 (gnome-shell PID)
#   3. rootless XWayland :0 glamor + mutter-x11-frames + xdpyinfo/glxinfo
#   4. glxgears live hardware rendering (~6s)
#   5. WPS Office live launch / window adoption / clean shutdown
#   6. post-health: GS1 == GS0, journal zero-crash scan
#
# HARD RULES
#   * no `pkill -f`, no `killall` — only exact PID / SID `kill -TERM`
#   * single long session
#   * no secrets printed
#   * /usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0 is NEVER touched
#
# Prerequisite: the patched xwayland .deb and the smart wrapper must already be
# staged in $STAGE. The .deb is NOT shipped in this repository — build it from
# SuperTurtleDev/anland producers/kde/ubuntu2604_v5/xwayland.patch, or reuse the
# one already installed on your device.
# =============================================================================
set -u

LOG="${LOG:-/opt/mb-sock/xwayland-glamor-verify.log}"
exec > >(tee -a "$LOG") 2>&1

export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export LC_ALL=C.UTF-8
export DEBIAN_FRONTEND=noninteractive

T0_ISO=$(date -Iseconds)
echo "=================================================================="
echo "=== XWAYLAND GLAMOR FIX + FULL VERIFY  START $T0_ISO ==="
echo "=================================================================="

hr() { echo; echo "############ $* ############"; }

LIB=/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0
STAGE="${STAGE:-/opt/mb-sock}"
DEB="${DEB:-$STAGE/xwayland_24.1.10-1_arm64.deb}"
WRAP_SRC="${WRAP_SRC:-$STAGE/Xwayland}"
SESSION_USER="${SESSION_USER:-ubuntu}"
UID_NUM="${UID_NUM:-1000}"

# =====================================================================
# STEP 0 — PRE-FLIGHT (read-only)
# =====================================================================
hr "0. PRE-FLIGHT"
echo "-- current Xwayland files --"
ls -l /usr/bin/Xwayland /usr/bin/Xwayland.real 2>&1
echo "-- current installed version --"
dpkg-query -W -f='${Package} ${Version} ${Status}\n' xwayland 2>&1
echo "-- current binary patch marker --"
echo "marker_XWAYLAND_GBM_DEVICE(now)=$(strings -a /usr/bin/Xwayland.real 2>/dev/null | grep -c XWAYLAND_GBM_DEVICE || true)"
echo "-- artifacts --"
ls -l "$DEB" "$WRAP_SRC" 2>&1
echo "-- libmutter (MUST NOT BE TOUCHED) --"
sha256sum "$LIB"
echo "-- desktop conf --"
cat /etc/ubuntu2604-desktop.conf 2>&1

# =====================================================================
# STEP 1 — INSTALL PATCHED xwayland + RESTORE SMART WRAPPER
# =====================================================================
hr "1. INSTALL PATCHED xwayland + RESTORE SMART WRAPPER"

echo "-- 1a. back up current wrapper + real binary --"
mkdir -p /tmp/xw-prev
cp -a /usr/bin/Xwayland       /tmp/xw-prev/Xwayland.wrapper 2>/dev/null && echo "backed up wrapper"
cp -a /usr/bin/Xwayland.real  /tmp/xw-prev/Xwayland.real     2>/dev/null && echo "backed up real"
ls -l /tmp/xw-prev/ 2>&1

echo "-- 1b. temporarily move both out of dpkg's way --"
# /usr/bin/Xwayland is a dpkg-owned path; the wrapper currently sits there.
# Move it away so dpkg can unpack its own file without a conflict error.
mv -f /usr/bin/Xwayland      /tmp/xw-prev/Xwayland.wrapper.moved 2>/dev/null && echo "moved wrapper"
mv -f /usr/bin/Xwayland.real /tmp/xw-prev/Xwayland.real.moved    2>/dev/null && echo "moved real"

echo "-- 1c. dpkg -i --force-downgrade --"
dpkg -i --force-downgrade "$DEB" > /tmp/xw-dpkg.log 2>&1
DPKG_RC=$?
echo "dpkg_rc=$DPKG_RC"
tail -n 25 /tmp/xw-dpkg.log

if [ "$DPKG_RC" -ne 0 ]; then
    echo "-- dpkg reported problems; attempting apt-get -f install --"
    apt-get -f install -y --no-install-recommends > /tmp/xw-aptfix.log 2>&1
    echo "apt_fix_rc=$?"
    tail -n 25 /tmp/xw-aptfix.log
    dpkg -i --force-downgrade "$DEB" > /tmp/xw-dpkg2.log 2>&1
    echo "dpkg_retry_rc=$?"
    tail -n 20 /tmp/xw-dpkg2.log
fi

echo "-- 1d. verify the freshly unpacked binary carries the patch --"
ls -l /usr/bin/Xwayland 2>&1
echo "marker_XWAYLAND_GBM_DEVICE(new)=$(strings -a /usr/bin/Xwayland 2>/dev/null | grep -c XWAYLAND_GBM_DEVICE || true)"
strings -a /usr/bin/Xwayland 2>/dev/null \
  | grep -iE 'XWAYLAND_GBM_DEVICE|GBM Wayland interfaces|DRM_FORMAT_MOD_INVALID' | head

echo "-- 1e. move patched binary to Xwayland.real, install smart wrapper --"
mv -f /usr/bin/Xwayland /usr/bin/Xwayland.real && echo "moved -> Xwayland.real"
install -m 0755 "$WRAP_SRC" /usr/bin/Xwayland && echo "installed smart wrapper"
ls -l /usr/bin/Xwayland /usr/bin/Xwayland.real 2>&1

echo "-- 1f. apt-mark hold xwayland --"
apt-mark hold xwayland 2>&1 | tail -n 5

echo "-- 1g. STEP-1 ACCEPTANCE --"
S1_MARK=$(strings -a /usr/bin/Xwayland.real 2>/dev/null | grep -c XWAYLAND_GBM_DEVICE || true)
S1_VER=$(dpkg-query -W -f='${Version} ${Status}\n' xwayland 2>&1)
echo "S1_marker_hits=$S1_MARK"
echo "S1_dpkg_query=[$S1_VER]"
echo "S1_hold=$(apt-mark showhold 2>/dev/null | grep -c '^xwayland$' || true)"
echo "S1_wrapper_mode=$(stat -c '%a' /usr/bin/Xwayland 2>/dev/null)"
if [ "$S1_MARK" -ge 1 ] && [ "$S1_VER" = "2:24.1.10-1 hold ok installed" ]; then
    echo "S1_RESULT=PASS"
else
    echo "S1_RESULT=FAIL"
fi

# =====================================================================
# STEP 2 — CLEAN RESTART OF THE PanVK DESKTOP, RECORD GS0
# =====================================================================
hr "2. CLEAN RESTART PanVK DESKTOP + GS0"

echo "-- 2a. pre-restart Xwayland state (read-only) --"
# gnome-shell owns Xwayland; killing the desktop session below takes it down.
ps -eo pid,ppid,etimes,comm,args | grep -E '[X]wayland|[m]utter-x11-frames' | cut -c1-160 \
  || echo "(no Xwayland / frames running)"

echo "-- 2b. u2604-gpu-stack panvk (clean restart) --"
u2604-gpu-stack panvk 2>&1 | tail -n 10
echo "gpu_stack_rc=$?"

echo "-- 2c. wait for gnome-shell (max 20s) --"
GS0=""
for _ in $(seq 1 30); do
    GS0=$(pgrep -x gnome-shell | head -n 1 || true)
    [ -n "$GS0" ] && break
    sleep 0.5
done
if [ -z "${GS0:-}" ]; then
    for _ in $(seq 1 10); do
        GS0=$(pgrep -x gnome-shell | head -n 1 || true)
        [ -n "$GS0" ] && break
        sleep 1
    done
fi
echo "GS0=${GS0:-NONE}"

# let the shell settle (extensions, Xwayland socket setup)
sleep 6

echo "-- 2d. GS0 details --"
GS0=$(pgrep -x gnome-shell | head -n 1 || true)
echo "GS0_FINAL=${GS0:-NONE}"
[ -n "${GS0:-}" ] && echo "GS0_cmdline=$(tr '\0' ' ' < /proc/$GS0/cmdline)" || true
[ -n "${GS0:-}" ] && echo "GS0_start=$(ps -o lstart= -p $GS0)" || true

echo "-- 2e. gnome-shell libmutter + panvk mapping --"
if [ -n "${GS0:-}" ]; then
    echo "map_libmutter_hits=$(grep -c 'libmutter-18.so' /proc/$GS0/maps 2>/dev/null || true)"
    grep -oE '/[^ ]*libmutter-18[^ ]*' /proc/$GS0/maps 2>/dev/null | sort -u | sed 's/^/  /'
    echo "map_panvk_vulkan_hits=$(grep -c 'libvulkan_panfrost.so' /proc/$GS0/maps 2>/dev/null || true)"
    grep -oE '/[^ ]*libvulkan_panfrost[^ ]*' /proc/$GS0/maps 2>/dev/null | sort -u | sed 's/^/  /'
fi

echo "-- 2f. gnome-shell required env --"
if [ -n "${GS0:-}" ]; then
    tr '\0' '\n' < /proc/$GS0/environ 2>/dev/null \
      | grep -E '^(XWAYLAND_GBM_DEVICE|U2604_ACTIVE_GPU_STACK|PANVK_KBASE_DRI3_IDLE_FENCE|PANVK_ROOT|VK_ICD_FILENAMES|VK_DRIVER_FILES|GALLIUM_DRIVER|MESA_LOADER_DRIVER_OVERRIDE|GBM_BACKENDS_PATH|LIBGL_DRIVERS_PATH|LD_LIBRARY_PATH|WAYLAND_DISPLAY|XDG_RUNTIME_DIR|DBUS_SESSION_BUS_ADDRESS)=' \
      | sort | sed 's/^/  /'
    echo "env_XWAYLAND_GBM_DEVICE=$(tr '\0' '\n' < /proc/$GS0/environ 2>/dev/null | grep -c '^XWAYLAND_GBM_DEVICE=/dev/dri/card0$' || true)"
fi
echo "-- 2g. gpu-stack status --"
u2604-gpu-stack status 2>&1 | head -n 22

# =====================================================================
# BUILD THE CLIENT ENV FROM THE LIVE gnome-shell ENVIRONMENT
# =====================================================================
hr "2h. BUILD CLIENT RUNNER (real desktop session env)"
# private 0600 temp file (readable by the session user only after the chown below)
GSENV=$(mktemp /tmp/xw_gsenv.XXXXXX)
trap 'rm -f "$GSENV"' EXIT
chmod 600 "$GSENV"
: > "$GSENV"
if [ -n "${GS0:-}" ]; then
  tr '\0' '\n' < /proc/$GS0/environ 2>/dev/null \
    | grep -E '^(U2604_ACTIVE_GPU_STACK|PANVK_ROOT|PANVK_KBASE_DEVICE|PANVK_KBASE_DRI3_IDLE_FENCE|PAN_KMOD_RESTRICT_TO_BACKENDS|VK_DRIVER_FILES|VK_ICD_FILENAMES|LD_LIBRARY_PATH|LIBGL_DRIVERS_PATH|GBM_BACKENDS_PATH|GALLIUM_DRIVER|MESA_LOADER_DRIVER_OVERRIDE|MESA_SHADER_CACHE_MAX_SIZE|WAYLAND_DISPLAY|DBUS_SESSION_BUS_ADDRESS|LANG|LANGUAGE|LC_MESSAGES|LC_TIME|TZ|HOME|USER|LOGNAME|PATH|XDG_CURRENT_DESKTOP|GNOME_SHELL_SESSION_MODE|XDG_DATA_DIRS|QT_IM_MODULE|QT_IM_MODULES|GTK_IM_MODULE|ANLAND_SOCKET|ANLAND_INVERT_HSCROLL|ANLAND_INVERT_VSCROLL|XWAYLAND_GBM_DEVICE)=' \
    | sed 's/^\([A-Za-z_][A-Za-z0-9_]*\)=\(.*\)$/\1="\2"/' >> "$GSENV"
fi
cat >> "$GSENV" <<EOF
XDG_RUNTIME_DIR="/run/user/$UID_NUM"
DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$UID_NUM/bus"
WAYLAND_DISPLAY="wayland-anland"
__EGL_VENDOR_LIBRARY_FILENAMES="/opt/u2604-panvk/share/glvnd/egl_vendor.d/50_mesa.json"
__GLX_VENDOR_LIBRARY_NAME="mesa"
EOF
chmod 600 "$GSENV"
echo "--- $GSENV ---"
cat "$GSENV"

CLIENT=/tmp/xw_client.sh
cat > "$CLIENT" <<'CLIENT_EOF'
#!/bin/bash
set -u
hr() { echo; echo "---- $* ----"; }

echo "CLIENT uid=$(id -u) user=$(id -un)"
echo "CLIENT DISPLAY=$DISPLAY WAYLAND_DISPLAY=$WAYLAND_DISPLAY"
echo "CLIENT XAUTHORITY=${XAUTHORITY:-unset}"
echo "CLIENT U2604_ACTIVE_GPU_STACK=${U2604_ACTIVE_GPU_STACK:-unset} GALLIUM_DRIVER=${GALLIUM_DRIVER:-unset}"
echo "CLIENT XWAYLAND_GBM_DEVICE=${XWAYLAND_GBM_DEVICE:-unset}"

# ------------------------------------------------------- 3. XWAYLAND :0 GLAMOR
hr "3. TRIGGER ROOTLESS XWAYLAND :0 + GLAMOR CHECK"
T_A=$(date +%s%3N)
timeout 10 xdpyinfo > /tmp/xw_xdpyinfo.out 2>&1
XRC=$?
T_B=$(date +%s%3N)
echo "xdpyinfo rc=$XRC elapsed=$((T_B-T_A))ms"
sed -n '1,8p' /tmp/xw_xdpyinfo.out
echo "-- extensions of interest --"
# NOTE: xdpyinfo prints one bare extension name per line, i.e. the name is at
# END OF LINE with no trailing space. Use an anchored, whole-line match:
#     grep -cxE '^ +EXT$'
# An earlier revision used `grep -cE "^ *$e "` (name followed by a space),
# which can never match and reported 0 for every extension.
for e in DRI3 GLX Present MIT-SHM XWAYLAND XFIXES RANDR; do
  printf '  %-9s : %s\n' "$e" "$(grep -cxE "^ +$e\$" /tmp/xw_xdpyinfo.out)"
done
grep -E '^ *number of extensions' /tmp/xw_xdpyinfo.out || true
grep -E 'dimensions:' /tmp/xw_xdpyinfo.out || true

echo "-- live Xwayland process(es) --"
XPIDS=$(pgrep -x Xwayland 2>/dev/null | tr '\n' ' ')
[ -z "$XPIDS" ] && XPIDS=$(pgrep -x Xwayland.real 2>/dev/null | tr '\n' ' ')
echo "XWAYLAND_PIDS=[$XPIDS]"
SHM_BAD=0
GBM_HITS=0
VK_HITS=0
for x in $XPIDS; do
  CL=$(tr '\0' ' ' < /proc/$x/cmdline 2>/dev/null)
  echo "  pid=$x comm=$(cat /proc/$x/comm 2>/dev/null) ppid=$(ps -o ppid= -p $x 2>/dev/null | tr -d ' ')"
  echo "  cmdline=[$CL]"
  case " $CL " in *" -shm "*) echo "  >>> HAS -shm (GLAMOR NOT ENABLED) <<<"; SHM_BAD=1;; *) echo "  >>> NO -shm (glamor path) <<<";; esac
  echo "  gpu libs mapped:"
  grep -oE '/[^ ]*(libvulkan_panfrost|libvulkan_droidbridge|libEGL_mesa|libgallium|libgbm|swrast|zink|dri_gbm)[^ ]*' /proc/$x/maps 2>/dev/null | sort -u | sed 's/^/    /'
  G=$(grep -c 'dri_gbm.so' /proc/$x/maps 2>/dev/null || true)
  V=$(grep -c 'libvulkan_panfrost.so' /proc/$x/maps 2>/dev/null || true)
  echo "  dri_gbm_hits=$G libvulkan_panfrost_hits=$V"
  [ "${G:-0}" -gt 0 ] && GBM_HITS=1
  [ "${V:-0}" -gt 0 ] && VK_HITS=1
done
echo "GLAMOR_SHM_FLAG_BAD=$SHM_BAD"
echo "XWAYLAND_MAP_DRI_GBM=$GBM_HITS"
echo "XWAYLAND_MAP_PANVK_VULKAN=$VK_HITS"

echo "-- Xwayland env (glamor-relevant) --"
for x in $XPIDS; do
  echo "  pid=$x env:"
  tr '\0' '\n' < /proc/$x/environ 2>/dev/null \
    | grep -E '^(XWAYLAND_GBM_DEVICE|NODEVICE_SELECT|U2604_ACTIVE_GPU_STACK|GBM_BACKENDS_PATH|LD_LIBRARY_PATH|VK_ICD_FILENAMES|GALLIUM_DRIVER|MESA_LOADER_DRIVER_OVERRIDE|LIBGL_DRIVERS_PATH)=' \
    | sort | sed 's/^/    /'
done

echo "-- mutter-x11-frames --"
FR=$(ps -eo pid,ppid,etimes,args | grep -E '[m]utter-x11-frames' || true)
if [ -n "$FR" ]; then echo "$FR"; echo "FRAMES_RUNNING=yes"; else echo "(launched lazily on first X11 window)"; echo "FRAMES_RUNNING=no"; fi

# ------------------------------------------------------------- 3b. glxinfo -B
hr "3b. glxinfo -B (via panvk-run)"
timeout 20 panvk-run glxinfo -B > /tmp/xw_glxinfo.out 2>&1
echo "glxinfo rc=$?"
cat /tmp/xw_glxinfo.out
echo "-- key assertions --"
grep -E 'direct rendering|OpenGL renderer|OpenGL version string|OpenGL core profile version|OpenGL ES profile version' /tmp/xw_glxinfo.out || true

# ------------------------------------------------------------- 4. glxgears
hr "4. glxgears LIVE HARDWARE RENDER (6s, exact-PID TERM)"
setsid panvk-run glxgears > /tmp/xw_glxgears.out 2>&1 &
echo "glxgears launcher pid=$!"
sleep 1
GG_REAL=$(pgrep -x glxgears | head -n 1 || true)
echo "glxgears real pid=${GG_REAL:-NONE}"
sleep 5
echo "-- glxgears output so far --"
cat /tmp/xw_glxgears.out 2>/dev/null
echo "-- alive after ~6s? --"
if [ -n "${GG_REAL:-}" ] && kill -0 "$GG_REAL" 2>/dev/null; then echo "ALIVE=yes"; else echo "ALIVE=no (exited early!)"; fi
echo "-- X window tree while glxgears up --"
timeout 6 xwininfo -root -tree 2>&1 | grep -E '^ +0x[0-9a-f]+ "' | grep -vE 'has no name|1x1|10x10' | head -n 12 || true
if [ -n "${GG_REAL:-}" ]; then
  GG_SID=$(ps -o sid= -p "$GG_REAL" 2>/dev/null | tr -d ' ')
  echo "SIGTERM -> glxgears pid=$GG_REAL sid=${GG_SID:-?}"
  kill -TERM "$GG_REAL" 2>/dev/null || true
  for i in 1 2 3 4 5 6 7 8; do sleep 0.5; kill -0 "$GG_REAL" 2>/dev/null || break; done
  if kill -0 "$GG_REAL" 2>/dev/null; then
    echo "still alive -> SIGTERM remaining sid members (exact pid)"
    for p in $(ps -o pid= --sid "$GG_SID" 2>/dev/null); do kill -TERM "$p" 2>/dev/null || true; done
    sleep 1
  fi
  if kill -0 "$GG_REAL" 2>/dev/null; then echo "SIGKILL -> $GG_REAL"; kill -KILL "$GG_REAL" 2>/dev/null || true; fi
fi
sleep 1
echo "-- glxgears final output --"
cat /tmp/xw_glxgears.out 2>/dev/null
echo "-- leftover glxgears: [$(pgrep -x glxgears 2>/dev/null | tr '\n' ' ')]"

# ------------------------------------------------------------- 5. WPS OFFICE
hr "5. WPS OFFICE LIVE LAUNCH + WINDOW ADOPTION + CLEAN SHUTDOWN"
setsid /usr/bin/wps </dev/null > /tmp/xw_wps.out 2>&1 &
echo "wps launcher (session leader) pid=$!"
W=""
waited=0
for _ in $(seq 1 15); do
  sleep 1
  waited=$((waited + 1))
  W=$(pgrep -x wpsoffice 2>/dev/null | head -n 1 || true)
  [ -n "$W" ] && break
done
echo "wpsoffice main pid=${W:-NONE} after ${waited}s"
if [ -z "${W:-}" ]; then
  echo "!! wpsoffice did not appear; wrapper output:"; head -n 30 /tmp/xw_wps.out 2>/dev/null
fi
sleep 6
echo "-- WPS process tree --"
ps -eo pid,ppid,sid,pgid,etimes,rss,stat,comm,args | grep -E '[k]ingsoft|[w]psoffice|[p]romecef|/office6/' | cut -c1-200 || echo "(none)"
echo "-- X11 top-level windows --"
timeout 8 xwininfo -root -tree 2>&1 | grep -E '^ +0x[0-9a-f]+ "' | grep -vE 'has no name|1x1|10x10' | head -n 20 || true
echo "-- explicit WPS window grep --"
timeout 8 xwininfo -root -tree 2>&1 | grep -iE 'WPS|wpsoffice|Kingsoft|金山' | head -n 12 || echo "(no WPS-titled X window matched)"
echo "-- mutter-side window list --"
timeout 10 gdbus call --session --dest org.dsh.Focus --object-path /org/dsh/Focus --method org.dsh.Focus.List 2>&1 | cut -c1-1200
echo "-- mutter-x11-frames after WPS window creation --"
ps -eo pid,ppid,etimes,args | grep -E '[m]utter-x11-frames' || echo "(mutter-x11-frames NOT running)"
echo "-- WPS alive after ~6s hold? --"
if [ -n "${W:-}" ] && kill -0 "$W" 2>/dev/null; then
  echo "WPS_ALIVE=yes etimes=$(ps -o etimes= -p $W 2>/dev/null | tr -d ' ')s"
else
  echo "WPS_ALIVE=no (crashed/exited early!)"
fi
echo "-- wps stderr/stdout tail --"
head -n 25 /tmp/xw_wps.out 2>/dev/null

# clean shutdown by exact PID / SID
if [ -n "${W:-}" ]; then
  WSID=$(ps -o sid= -p "$W" 2>/dev/null | tr -d ' ')
  echo "-- closing WPS: main pid=$W sid=${WSID:-?}; session members:"
  ps -o pid=,comm= --sid "$WSID" 2>/dev/null | tr '\n' ';'; echo
  kill -TERM "$W" 2>/dev/null && echo "SIGTERM -> $W"
  for i in $(seq 1 10); do sleep 1; kill -0 "$W" 2>/dev/null || break; done
  if kill -0 "$W" 2>/dev/null; then
    echo "main still alive -> SIGTERM remaining session members by exact pid"
    for p in $(ps -o pid= --sid "$WSID" 2>/dev/null); do kill -TERM "$p" 2>/dev/null || true; done
    sleep 3
  fi
  if kill -0 "$W" 2>/dev/null; then echo "SIGKILL -> $W"; kill -KILL "$W" 2>/dev/null || true; fi
fi
sleep 2
echo "-- leftover WPS / kingsoft / promecef --"
ps -eo pid,etimes,stat,args | grep -E '[k]ingsoft|[w]psoffice|[p]romecef|/office6/' | cut -c1-160 || true
echo "(end leftover list)"
echo "-- zombie check (defunct) --"
ps -eo pid,ppid,stat,comm | awk '$3 ~ /^Z/' || true
echo "(end zombie list)"
echo "-- Xwayland still alive after WPS exit --"
pgrep -a Xwayland 2>/dev/null | cut -c1-170 || echo "(Xwayland exited)"
CLIENT_EOF
chmod 755 "$CLIENT"
chown "$SESSION_USER:$SESSION_USER" "$CLIENT" "$GSENV" 2>/dev/null || true

# =====================================================================
# RUN THE CLIENT BLOCK AS THE SESSION USER
# =====================================================================
hr "RUN CLIENT BLOCK AS $SESSION_USER (real session env, DISPLAY=:0)"
XAUTH=$(ls -1t /run/user/$UID_NUM/.mutter-Xwaylandauth.* 2>/dev/null | head -n 1 || true)
[ -z "$XAUTH" ] && XAUTH=$(ls -1t /run/user/$UID_NUM/.Xauthority 2>/dev/null | head -n 1 || true)
echo "XAUTHORITY=$XAUTH"
su "$SESSION_USER" -s /bin/bash -c "
  set -a
  . $GSENV
  set +a
  export DISPLAY=:0
  export XAUTHORITY='$XAUTH'
  exec /bin/bash $CLIENT
"
CLIENT_RC=$?
echo "CLIENT_RC=$CLIENT_RC"

# =====================================================================
# STEP 6 — POST HEALTH
# =====================================================================
hr "6. POST-TEST HEALTH"
GS1=$(pgrep -x gnome-shell | head -n 1 || true)
echo "GS0=${GS0:-NONE} GS1=${GS1:-NONE}"
echo "GS_SAME=$([ "${GS0:-x}" = "${GS1:-y}" ] && echo YES || echo NO)"
echo "-- leftover test processes --"
ps -eo pid,etimes,stat,comm,args | grep -E '[g]lxgears|[w]psoffice|[k]ingsoft|[p]romecef' | cut -c1-150 || true
echo "(end)"
echo "-- libmutter sha (MUST be unchanged) --"
sha256sum "$LIB"

hr "6b. CONTAINER JOURNAL SCAN (window = this run)"
T1_ISO=$(date -Iseconds)
echo "window: $T0_ISO -> $T1_ISO"
J=/tmp/xw_journal.out
journalctl --no-pager --since "$T0_ISO" > "$J" 2>&1
echo "journal_lines=$(wc -l < "$J")"
for pat in 'Failed to initialize glamor' 'Could not launch X11 frames client' 'GNOME Shell crashed' 'segfault' 'SIGSEGV' 'Fatal server error' 'core-dump' 'dumped core'; do
  n=$(grep -icF -- "$pat" "$J" 2>/dev/null || true)
  echo "  journal[$pat] = ${n:-0}"
done
echo "-- X11 / Xwayland / frames / glamor related journal lines --"
grep -iE 'Xwayland|X11 frames|mutter-x11-frames|glamor|X11 window' "$J" 2>/dev/null | tail -n 40 | cut -c1-230 || true
echo "(end x11 journal)"

hr "6c. FINAL SNAPSHOT"
echo "xwayland_pkg   : $(dpkg-query -W -f='${Version} ${Status}' xwayland 2>&1) hold=$(apt-mark showhold 2>/dev/null | grep -c '^xwayland$' || true)"
echo "real_marker    : $(strings -a /usr/bin/Xwayland.real 2>/dev/null | grep -c XWAYLAND_GBM_DEVICE || true)"
echo "Xwayland procs : $(pgrep -a Xwayland 2>/dev/null | tr '\n' '|' || echo none)"
echo "frames procs   : $(ps -eo pid,args | grep -E '[m]utter-x11-frames' | tr '\n' '|' || echo none)"
echo "libmutter sha  : $(sha256sum "$LIB" 2>/dev/null | cut -d' ' -f1)"
echo "=== XWAYLAND GLAMOR FIX + FULL VERIFY  DONE $(date -Iseconds) ==="
echo "=== RESULT_MARKER GS_SAME=$([ "${GS0:-x}" = "${GS1:-y}" ] && echo YES || echo NO) CLIENT_RC=$CLIENT_RC S1_RESULT=${S1_RESULT:-UNKNOWN} ==="
