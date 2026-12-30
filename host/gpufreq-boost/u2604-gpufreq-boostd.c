/*
 * u2604-gpufreq-boostd.c (v3.5) — Frame-Time Driven + Frequency-weighted Lazy
 * on-demand GPU + DDR + L3 boost daemon for XRING O1 (Xiaomi Pad 7 Ultra /
 * Mali-G925-Immortalis MC16).
 *
 * v3.5 upgrade (T85 — Frame-Time Driven DVFS):
 *  - Optional non-blocking AF_UNIX SOCK_DGRAM receiver (default
 *    /data/adb/u2604-mali-host/frametime.sock, 0600 root-only, overridable via
 *    --ft-sock <path> or env U2604_FT_SOCK) consuming 40-byte u2604_ft_packet_v1
 *    datagrams from u2604-frametime.
 *  - poll()-integrated main loop wakes in <1 ms on frametime stall packets
 *    instead of waiting for blind sleep timeouts.
 *  - Stale telemetry expires cleanly after 1500 ms (ft_active=0), falling back
 *    to pure util polling with zero behavior change.
 *  - Fast-Up: when container_up && screen_on && !thermal_cooldown && !warm_guard
 *    && !shell_soft && ft_active, consecutive_over >= 2 or p95_us > 1.15*budget
 *    bypasses MED_STREAK_ENTER to enter BOOST_MED immediately (or BOOST_MID /
 *    BOOST_HIGH on severe stalls), strictly obeying every thermal cap.
 *  - Smooth-Down: when ft_active && over_budget_frames == 0 && p95_us <
 *    0.78*budget, shortens calm step-down holdoff to 400 ms while keeping DDR
 *    awake floor and hysteresis intact.
 *  - Status exposes ft_active, ft_p95_us, ft_over, ft_boosts.
 *
 * v3.4 upgrade (T67 — verified XRING O1 DVFS gains):
 *  - Screen-on DDR 4200 MHz awake floor (resolved from live OPPs) held in
 *    IDLE/ACTIVE_DVFS/shell_soft for 3200x2136@120 Hz DPU zero-underflow;
 *    screen-off, container-stop, disable, hard cooldown and exit restore the
 *    captured stock DDR min exactly.
 *  - GPU 65-80% mid-boost band (ST_BOOST_MID): 960 MHz / DDR 8533 / L3 1440
 *    with 5% exit hysteresis to BOOST_MED at util < 60%; still promotes to
 *    BOOST_HIGH at demand >= 640 and demotes to ACTIVE_DVFS below MED exit.
 *  - Tightening-only SoC >= 70 C / battery >= 40.5 C warm pre-cap (clear at
 *    SoC <= 67 C and battery <= 39.5 C) holds ACTIVE_DVFS without tripping
 *    the hard thermal_guard; hard fail-closed guards remain 75/72 C and
 *    41/40 C. Status reports warm_guard=0|1.
 *
 * v3.3 upgrade (T58 — 120 Hz desktop boost latency + soft shell step-down):
 *  - Bright foreground (screen ON + container active): IDLE poll shortened to
 *    70 ms (env U2604_GPUFREQ_IDLE_POLL_MS, clamped 50..250 ms), IDLE enters
 *    ACTIVE_DVFS on the first qualifying sample (act_streak=1), ACTIVE_DVFS
 *    promotes to BOOST_MED at med_streak=2 (seeded to 1 on entry, i.e. two
 *    consecutive samples), and dvfs_period stays at 20 ms instead of cycling
 *    back to 100 ms. Screen-off / container-stopped keep the 5000 ms sleep.
 *  - Low-frequency saturation fast-path: util >= 90% with cur_freq < 440 MHz
 *    enters ACTIVE_DVFS immediately (idle anti-ping-pong at 208.9 MHz @ <= 75%
 *    is preserved) and pulses user_freq to 441.6 MHz when that OPP is present
 *    in available_frequencies.
 *  - DDR/L3 powersave-governor floors split into ACTIVE_DVFS (L3 768 MHz + DDR
 *    nearest OPP >= 2750 MHz), BOOST_MED (6400/1132.8 MHz), BOOST_HIGH
 *    (9600/1593.6 MHz), releasing to captured stock min on IDLE / screen-off /
 *    exit.
 *  - Shell thermal thresholds recalibrated to HIGH_MAX 45000 mC / MED_MAX
 *    47000 mC / CUTOFF 49000 mC (env-overridable, hard ceiling 50000 mC);
 *    shell-only cutoff soft-steps to ACTIVE_DVFS / stock 960 MHz cap while
 *    keeping dvfs_period=20. Hardware fail-closed redlines (SoC >= 75 C /
 *    <= 72 C, batt >= 41 C / <= 40 C) and GPU cutoff/sensor-failure cooldown
 *    are unchanged; dvfs_period returns to 100 only for those hard stops,
 *    screen-off, disable, or exit.
 *
 * Retains v3.2 behavior:
 *  - XRING O1 fail-closed SoC + battery thermal guards aligned with the
 *    XringThermalLevelCore / PlanCDvfsPolicyV95 hardware contract:
 *      * SoC  >= 75.0 C disables boost, resume <= 72.0 C (3 C hysteresis)
 *      * batt >= 41.0 C disables boost, resume <= 40.0 C (1 C hysteresis)
 *    Battery temperature is read from the battery thermal zone when present,
 *    otherwise from /sys/class/power_supply/battery/temp (0.1 C units, with a
 *    millidegree fallback).
 *  - Explicit thermal hysteresis latches for the GPU/shell boost gates so the
 *    daemon cannot flap between BOOST_MED/BOOST_HIGH at a threshold crossing:
 *      * gpu-ss-max 72 C drop / 71 C resume, 76 C medium drop / 75 C resume
 *      * shell-thermal 45 C drop / 44 C resume, 47 C medium drop / 46 C resume
 *      * GPU hard cutoff 78 C with 68 C recovery
 *  - ST_BOOST_MED demotes when its thermal gate is exceeded instead of
 *    staying boosted until the hard cutoff.
 *  - `--root DIR` prefixes all sysfs/flag/container-mount paths so the exact
 *    production binary can be exercised against a fake sysfs tree on the PC.
 *  - Status file reports soc/batt temperatures, container_up, guard latch and
 *    thermal_guard_reason for live auditing.
 *
 * Retains v3.0/v2.1 behavior:
 *  - On-demand 1200 MHz GPU unlock in BOOST_HIGH (sustainable non-turbo ceiling
 *    from the XRING O1 OPP table, 208.9-1497 MHz, stock cap 960 MHz):
 *    temporarily lowers devfreq_gpu_limit (2 -> 0) and raises gpufreq max_freq
 *    to 1200 MHz only while in BOOST_HIGH and within strict thermal limits;
 *    restores stock limit/max_freq immediately on step-down, idle, screen-off,
 *    thermal guard, disable, or signal exit.
 *  - Coordinated DDR & L3 bus boost:
 *      ACTIVE_DVFS: GPU stock DVFS | DDR ~3200-4200 MHz | L3 768 MHz
 *      BOOST_MED:   GPU 806.4 MHz  | DDR min 6400 MHz    | L3 min 1132.8 MHz
 *      BOOST_HIGH:  GPU 1200 MHz   | DDR min 9600 MHz    | L3 min 1593.6 MHz
 *      IDLE / COOLDOWN / DISABLED / screen-off:
 *                  strictly restores captured stock DDR min & L3 min.
 *  - Frequency-weighted demand (zero idle ping-pong), wide hysteresis,
 *    screen-off awareness, container-stopped idle, optional .no-1200 cap flag.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "u2604_ft_proto.h"

#define PATH_UTIL         "/sys/class/devfreq/gpufreq/dynamic/util"
#define PATH_CUR_FREQ     "/sys/class/devfreq/gpufreq/cur_freq"
#define PATH_MAX_FREQ     "/sys/class/devfreq/gpufreq/max_freq"
#define PATH_USER_FREQ    "/sys/class/devfreq/gpufreq/dynamic/user_freq"
#define PATH_USER_VALID   "/sys/class/devfreq/gpufreq/dynamic/user_valid"
#define PATH_GPU_AVAIL    "/sys/class/devfreq/gpufreq/available_frequencies"
#define PATH_DVFS_PERIOD  "/sys/devices/platform/soc/e9f80000.gpu/dvfs_period"
#define PATH_GPU_LIMIT    "/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit"
#define PATH_DDR_MIN      "/sys/class/devfreq/ddr_devfreq/min_freq"
#define PATH_DDR_CUR      "/sys/class/devfreq/ddr_devfreq/cur_freq"
#define PATH_DDR_MAX      "/sys/class/devfreq/ddr_devfreq/max_freq"
#define PATH_DDR_AVAIL    "/sys/class/devfreq/ddr_devfreq/available_frequencies"
#define PATH_L3_MIN       "/sys/class/devfreq/l3_devfreq/min_freq"
#define PATH_L3_CUR       "/sys/class/devfreq/l3_devfreq/cur_freq"
#define PATH_L3_MAX       "/sys/class/devfreq/l3_devfreq/max_freq"
#define PATH_L3_AVAIL     "/sys/class/devfreq/l3_devfreq/available_frequencies"
#define PATH_BACKLIGHT    "/sys/class/backlight/panel0-backlight/brightness"
#define PATH_CONTAINER_PIDFILE "/data/local/Droidspaces/Pids/ubuntu2604.pid"
#define PATH_CONTAINER_MOUNT   "/mnt/Droidspaces/ubuntu2604/proc/1"
#define PATH_BATTERY_TEMP "/sys/class/power_supply/battery/temp"

#define DEFAULT_STATUS_PATH        "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.status"
#define DEFAULT_PIDFILE            "/data/adb/u2604-mali-host/gpufreq-boost.pid"
#define DEFAULT_DISABLE_FLAG1      "/data/adb/u2604-mali-host/gpufreq-boost.disabled"
#define DEFAULT_DISABLE_FLAG2      "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.disabled"
#define DEFAULT_NO1200_FLAG1       "/data/adb/u2604-mali-host/gpufreq-boost.no-1200"
#define DEFAULT_NO1200_FLAG2       "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.no-1200"

#define PATH_BUF          1024
#define ZONE_PATH_BUF     2048

#define FREQ_BOOST_MED        806400000LL
#define FREQ_BOOST_MID        960000000LL
#define FREQ_BOOST_HIGH_CAP   960000000LL
#define FREQ_BOOST_HIGH_1200  1200000000LL
#define FREQ_PULSE_LOWFREQ    441600000LL

#define DDR_BOOST_MED         6400000000LL
#define DDR_BOOST_MID         8533000000LL
#define DDR_BOOST_HIGH        9600000000LL
#define L3_BOOST_MED          1132800000LL
#define L3_BOOST_MID          1440000000LL
#define L3_BOOST_HIGH         1593600000LL
#define DDR_BOOST_ACTIVE_FLOOR    2750000000LL
#define DDR_BOOST_ACTIVE_FALLBACK 3200000000LL
#define DDR_BOOST_AWAKE_FLOOR_TARGET 4200000000LL
#define L3_BOOST_ACTIVE           768000000LL

#define UTIL_MID_ENTER        65
#define UTIL_MID_EXIT         60

#define LOWFREQ_UTIL_MIN      90
#define LOWFREQ_FREQ_MAX_MHZ  440
#define LOWFREQ_PULSE_MS      300ULL

#define IDLE_POLL_DEFAULT_MS  70
#define IDLE_POLL_MIN_MS      50
#define IDLE_POLL_MAX_MS      250
#define ACTIVE_POLL_MS        50

#define ACT_STREAK_ENTER      1
#define MED_STREAK_SEED       1
#define MED_STREAK_ENTER      2
#define HIGH_STREAK_ENTER     3

#define DVFS_STOCK            100
#define DVFS_FAST             20

/* Frequency-weighted demand thresholds (MHz-equivalent) */
#define DEMAND_ACTIVE_ENTER_MHZ  250
#define DEMAND_ACTIVE_EXIT_MHZ   170
#define DEMAND_MED_ENTER_MHZ     400
#define DEMAND_MED_EXIT_MHZ      315
#define DEMAND_HIGH_ENTER_MHZ    640
#define DEMAND_HIGH_DOWN_MED_MHZ 500
#define DEMAND_HIGH_DOWN_ACT_MHZ 300

/* Hysteresis / holdoff timings (ms) */
#define HOLD_ACTIVE_EXIT_MS       1800ULL
#define HOLD_MED_EXIT_MS          1200ULL
#define HOLD_HIGH_EXIT_MS         1000ULL
#define HOLD_FT_SMOOTH_DOWN_MS     400ULL
#define BOOST_REENTRY_COOLDOWN_MS 1000ULL

/* Conservative GPU/shell boost gates (millidegrees C) */
#define GPU_TEMP_HIGH_MAX_MC      72000
#define GPU_TEMP_HIGH_RESUME_MC   71000 /* 1 C hysteresis */
#define GPU_TEMP_MED_MAX_MC       76000
#define GPU_TEMP_MED_RESUME_MC    75000 /* 1 C hysteresis */
#define GPU_TEMP_CUTOFF_MC        78000
#define GPU_TEMP_RECOVER_MC       68000

#define SHELL_TEMP_HIGH_MAX_MC     45000
#define SHELL_TEMP_HIGH_RESUME_MC  44000 /* 1 C hysteresis */
#define SHELL_TEMP_MED_MAX_MC      47000
#define SHELL_TEMP_MED_RESUME_MC   46000 /* 1 C hysteresis */
#define SHELL_TEMP_CUTOFF_MC       49000
#define SHELL_TEMP_RECOVER_MC      44000
#define SHELL_TEMP_HARD_CEILING_MC 50000

/* XRING O1 hardware-contract fail-closed guards (millidegrees C):
 * XringThermalLevelCore / PlanCDvfsPolicyV95Core:
 *   SoC  >= 75 C fail-closed, resume <= 72 C
 *   batt >= 41 C fail-closed, resume <= 40 C
 * The upstream warning/critical trips (SoC 90/95/108, GPU 85/90/110,
 * batt 42/45/48 critical 52 C) are well above these user-space gates. */
#define SOC_TEMP_FAIL_MC          75000
#define SOC_TEMP_RESUME_MC        72000
#define BATT_TEMP_FAIL_MC         41000
#define BATT_TEMP_RESUME_MC       40000
#define SOC_TEMP_WARM_ENTER_MC    70000
#define SOC_TEMP_WARM_CLEAR_MC    67000
#define BATT_TEMP_WARM_ENTER_MC   40500
#define BATT_TEMP_WARM_CLEAR_MC   39500

enum boost_state {
    ST_IDLE = 0,
    ST_ACTIVE_DVFS,
    ST_BOOST_MED,
    ST_BOOST_MID,
    ST_BOOST_HIGH,
    ST_THERMAL_COOLDOWN,
    ST_DISABLED,
};

struct thermal_latches {
    bool high;
    bool med;
};

struct status_info {
    enum boost_state st;
    long long util_raw;
    long long util;
    long long demand_mhz;
    long long cur_freq;
    long long max_freq;
    long long gpu_limit;
    long long ddr_cur;
    long long l3_cur;
    long long gpu_temp;
    long long shell_temp;
    long long soc_temp;
    long long batt_temp;
    bool screen_off;
    bool cap_960;
    bool container_up;
    bool thermal_guard;
    bool warm_guard;
    bool shell_soft;
    bool pulse_active;
    bool high_latched;
    bool med_latched;
    long long idle_poll_ms;
    long long shell_high_max_mc;
    long long shell_med_max_mc;
    long long shell_cutoff_mc;
    const char *guard_reason;
    bool ft_active;
    uint32_t ft_p95_us;
    uint16_t ft_over;
    uint64_t ft_boosts;
    uint64_t boost_entries;
    uint64_t high_entries;
    uint64_t thermal_throttles;
};

static volatile sig_atomic_t g_stop = 0;
static char g_root[PATH_MAX];

/* Runtime shell thermal thresholds (millidegrees C, env-overridable) */
static long long g_shell_high_max_mc = SHELL_TEMP_HIGH_MAX_MC;
static long long g_shell_high_resume_mc = SHELL_TEMP_HIGH_RESUME_MC;
static long long g_shell_med_max_mc = SHELL_TEMP_MED_MAX_MC;
static long long g_shell_med_resume_mc = SHELL_TEMP_MED_RESUME_MC;
static long long g_shell_cutoff_mc = SHELL_TEMP_CUTOFF_MC;
static long long g_shell_recover_mc = SHELL_TEMP_RECOVER_MC;
static long long g_idle_poll_ms = IDLE_POLL_DEFAULT_MS;

/* OPP-derived intermediate DDR/L3 floors and GPU pulse eligibility */
static long long g_ddr_active_floor = DDR_BOOST_ACTIVE_FALLBACK;
static long long g_ddr_awake_floor = DDR_BOOST_AWAKE_FLOOR_TARGET;
static long long g_ddr_mid_floor = DDR_BOOST_MID;
static long long g_l3_active_floor = L3_BOOST_ACTIVE;
static long long g_l3_mid_floor = L3_BOOST_MID;
static bool g_gpu_has_pulse_opp = false;

static void handle_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

struct ft_state {
    bool has_pkt;
    uint64_t last_rx_ms;
    uint16_t flags;
    uint32_t target_period_us;
    uint32_t p50_us;
    uint32_t p95_us;
    uint32_t max_us;
    uint16_t window_frames;
    uint16_t over_budget_frames;
    uint16_t consecutive_over;
};

static int open_ft_sock(const char *path) {
    if (!path || !path[0] || strcmp(path, "none") == 0) return -1;
    struct sockaddr_un addr;
    if (strlen(path) >= sizeof(addr.sun_path)) return -1;

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    (void)unlink(path);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    (void)chmod(path, 0600);
    return fd;
}

static bool drain_ft_sock(int fd, uint64_t t_ms, struct ft_state *fs, bool discard) {
    if (fd < 0) return false;
    bool got_valid = false;
    for (;;) {
        unsigned char raw[128];
        ssize_t n = recv(fd, raw, sizeof(raw), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (discard) continue;
        if (n != (ssize_t)sizeof(struct u2604_ft_packet_v1)) continue;

        struct u2604_ft_packet_v1 pkt;
        memcpy(&pkt, raw, sizeof(pkt));
        if (pkt.magic != U2604_FT_MAGIC) continue;
        if (pkt.version != U2604_FT_VERSION) continue;
        if (pkt.reserved != 0) continue;
        if (pkt.target_period_us < U2604_FT_MIN_BUDGET_US ||
            pkt.target_period_us > U2604_FT_MAX_BUDGET_US) continue;
        if (pkt.window_frames == 0 && (pkt.flags & U2604_FT_FLAG_IDLE) == 0) continue;

        fs->has_pkt = true;
        fs->last_rx_ms = t_ms;
        fs->flags = pkt.flags;
        fs->target_period_us = pkt.target_period_us;
        fs->p50_us = pkt.p50_us;
        fs->p95_us = pkt.p95_us;
        fs->max_us = pkt.max_us;
        fs->window_frames = pkt.window_frames;
        fs->over_budget_frames = pkt.over_budget_frames;
        fs->consecutive_over = pkt.consecutive_over;
        got_valid = true;
    }
    return got_valid;
}

static void wait_ft_or_timeout_ms(int fd, int timeout_ms) {
    if (fd < 0) {
        sleep_ms(timeout_ms);
        return;
    }
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    (void)poll(&pfd, 1, timeout_ms);
}

static bool make_path(char *out, size_t out_sz, const char *suffix) {
    size_t rlen, slen;
    if (!out || out_sz == 0 || !suffix) return false;
    rlen = strlen(g_root);
    slen = strlen(suffix);
    if (rlen + slen + 1 > out_sz) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, g_root, rlen);
    memcpy(out + rlen, suffix, slen);
    out[rlen + slen] = '\0';
    return true;
}

static bool read_ll_raw(const char *path, long long *out) {
    if (!path || !path[0]) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (end == buf) return false;
    *out = v;
    return true;
}

static bool read_sysfs(const char *suffix, long long *out) {
    char path[PATH_BUF];
    if (!make_path(path, sizeof(path), suffix)) return false;
    return read_ll_raw(path, out);
}

static bool write_ll_raw(const char *path, long long val) {
    /* Real sysfs attributes replace their whole value on write. When running
     * against a fake regular-file tree (--root) truncate first so shorter
     * values do not leave stale digits behind. */
    int flags = O_WRONLY | O_CLOEXEC | (g_root[0] ? O_TRUNC : 0);
    int fd = open(path, flags);
    if (fd < 0) return false;
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%lld\n", val);
    size_t off = 0;
    bool ok = (len > 0 && (size_t)len < sizeof(buf));
    while (ok && off < (size_t)len) {
        ssize_t n = write(fd, buf + off, (size_t)len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) {
            ok = false;
            break;
        }
        off += (size_t)n;
    }
    close(fd);
    return ok && off == (size_t)len;
}

static bool write_sysfs(const char *suffix, long long val) {
    char path[PATH_BUF];
    if (!make_path(path, sizeof(path), suffix)) return false;
    return write_ll_raw(path, val);
}

static bool find_thermal_zone(const char *want_type, char *out_path, size_t out_sz) {
    if (out_sz > 0) out_path[0] = '\0';
    char dir[PATH_BUF];
    if (!make_path(dir, sizeof(dir), "/sys/class/thermal")) return false;
    DIR *d = opendir(dir);
    if (!d) return false;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
        char tpath[ZONE_PATH_BUF];
        int n = snprintf(tpath, sizeof(tpath), "%s/%.200s/type", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(tpath)) continue;
        int fd = open(tpath, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char tbuf[64];
        ssize_t rn = read(fd, tbuf, sizeof(tbuf) - 1);
        close(fd);
        if (rn <= 0) continue;
        tbuf[rn] = '\0';
        while (rn > 0 && (tbuf[rn - 1] == '\n' || tbuf[rn - 1] == '\r'))
            tbuf[--rn] = '\0';
        if (strcmp(tbuf, want_type) == 0) {
            n = snprintf(out_path, out_sz, "%s/%.200s/temp", dir, de->d_name);
            if (n > 0 && (size_t)n < out_sz) found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void find_first_thermal_zone(const char *const *types, char *out_path, size_t out_sz) {
    if (out_sz > 0) out_path[0] = '\0';
    for (size_t i = 0; types && types[i]; i++) {
        if (find_thermal_zone(types[i], out_path, out_sz)) return;
    }
}

static bool read_temp_mc(const char *path, long long *out_mc) {
    long long v = 0;
    if (!path || !path[0] || !read_ll_raw(path, &v)) return false;
    if (v < -50000 || v > 200000) return false;
    *out_mc = v;
    return true;
}

static bool normalize_battery_temp(long long raw, long long *out_mc) {
    long long mc;
    /* Linux power_supply battery temp is 0.1 C on Android kernels; accept a
     * millidegree reading too in case a bring-up kernel exposes that unit. */
    if (raw >= -500 && raw <= 1000) mc = raw * 100;
    else if (raw >= -50000 && raw <= 100000) mc = raw;
    else return false;
    if (mc < -40000 || mc > 90000) return false;
    *out_mc = mc;
    return true;
}

static bool read_battery_temp(const char *zone_path, long long *out_mc) {
    if (read_temp_mc(zone_path, out_mc)) return true;
    char ps_path[PATH_BUF];
    long long raw = 0;
    if (!make_path(ps_path, sizeof(ps_path), PATH_BATTERY_TEMP)) return false;
    if (!read_ll_raw(ps_path, &raw)) return false;
    return normalize_battery_temp(raw, out_mc);
}

/* Returns true when GPU/shell temperatures permit BOOST_HIGH. Once the gate
 * trips it stays latched until both sensors fall below the resume threshold,
 * preventing rapid BOOST_HIGH<->BOOST_MED flapping right at the trip point. */
static bool thermal_high_allowed(long long gpu_mc, long long shell_mc, bool *latched) {
    /* Sensor read failure is fail-closed: keep/enter the latch and never
     * allow a boost state that depends on a missing temperature. */
    if (gpu_mc < 0 || shell_mc < 0) {
        *latched = true;
        return false;
    }
    if (*latched) {
        if (gpu_mc < GPU_TEMP_HIGH_RESUME_MC &&
            shell_mc < g_shell_high_resume_mc) {
            *latched = false;
        } else {
            return false;
        }
    }
    if ((gpu_mc >= GPU_TEMP_HIGH_MAX_MC) || (shell_mc >= g_shell_high_max_mc)) {
        *latched = true;
        return false;
    }
    return true;
}

static bool thermal_med_allowed(long long gpu_mc, long long shell_mc, bool *latched) {
    if (gpu_mc < 0 || shell_mc < 0) {
        *latched = true;
        return false;
    }
    if (*latched) {
        if (gpu_mc < GPU_TEMP_MED_RESUME_MC &&
            shell_mc < g_shell_med_resume_mc) {
            *latched = false;
        } else {
            return false;
        }
    }
    if ((gpu_mc >= GPU_TEMP_MED_MAX_MC) || (shell_mc >= g_shell_med_max_mc)) {
        *latched = true;
        return false;
    }
    return true;
}

static const char *update_hard_guard(bool soc_valid, long long soc_mc,
                                     bool batt_valid, long long batt_mc,
                                     bool *latched) {
    bool trip = (soc_valid && soc_mc >= SOC_TEMP_FAIL_MC) ||
                (batt_valid && batt_mc >= BATT_TEMP_FAIL_MC);
    bool both_valid = soc_valid && batt_valid;
    bool safe = both_valid && soc_mc <= SOC_TEMP_RESUME_MC &&
                batt_mc <= BATT_TEMP_RESUME_MC;
    /* A failed sensor read must never clear a latched guard (fail-closed). */
    if (trip || !both_valid) *latched = true;
    else if (safe) *latched = false;
    if (*latched) {
        if (soc_valid && soc_mc > SOC_TEMP_RESUME_MC) return "soc";
        if (batt_valid && batt_mc > BATT_TEMP_RESUME_MC) return "batt";
        if (!both_valid) return "sensor";
        return "hard_guard";
    }
    return "none";
}

static const char *state_name(enum boost_state st) {
    switch (st) {
        case ST_IDLE:             return "IDLE";
        case ST_ACTIVE_DVFS:      return "ACTIVE_DVFS";
        case ST_BOOST_MED:        return "BOOST_MED";
        case ST_BOOST_MID:        return "BOOST_MID";
        case ST_BOOST_HIGH:       return "BOOST_HIGH";
        case ST_THERMAL_COOLDOWN: return "THERMAL_COOLDOWN";
        case ST_DISABLED:         return "DISABLED";
        default:                  return "UNKNOWN";
    }
}

/* Captured stock baselines */
static long long g_stock_gpu_limit = 2;
static long long g_stock_gpu_max   = FREQ_BOOST_HIGH_CAP;
static long long g_stock_ddr_min   = 836000000LL;
static long long g_ddr_max_avail   = DDR_BOOST_HIGH;
static long long g_stock_l3_min    = 238740000LL;
static long long g_l3_max_avail    = L3_BOOST_HIGH;
static bool g_has_gpu_limit        = false;
static bool g_has_ddr              = false;
static bool g_has_l3               = false;

/* Cached applied values */
static long long g_cur_dvfs     = -1;
static long long g_cur_uvalid   = -1;
static long long g_cur_ufreq    = -1;
static long long g_cur_glimit   = -1;
static long long g_cur_gmax     = -1;
static long long g_cur_ddr_min  = -1;
static long long g_cur_l3_min   = -1;

static long long clamp_ll(long long val, long long lo, long long hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

static bool parse_ll_env(const char *name, long long *out) {
    const char *s = getenv(name);
    if (!s || !s[0]) return false;
    char *end = NULL;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    if (errno != 0 || end == s) return false;
    while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')
        end++;
    if (*end != '\0') return false;
    *out = v;
    return true;
}

static void load_env_config(void) {
    long long v = 0;

    if (parse_ll_env("U2604_GPUFREQ_IDLE_POLL_MS", &v)) {
        if (v < IDLE_POLL_MIN_MS) v = IDLE_POLL_MIN_MS;
        if (v > IDLE_POLL_MAX_MS) v = IDLE_POLL_MAX_MS;
        g_idle_poll_ms = v;
    }

    long long high = g_shell_high_max_mc;
    long long med  = g_shell_med_max_mc;
    long long cut  = g_shell_cutoff_mc;
    if (parse_ll_env("U2604_GPUFREQ_SHELL_HIGH_MAX_MC", &v) && v > 0)
        high = v;
    if (parse_ll_env("U2604_GPUFREQ_SHELL_MED_MAX_MC", &v) && v > 0)
        med = v;
    if (parse_ll_env("U2604_GPUFREQ_SHELL_CUTOFF_MC", &v) && v > 0)
        cut = v;
    if (high > SHELL_TEMP_HARD_CEILING_MC) high = SHELL_TEMP_HARD_CEILING_MC;
    if (med > SHELL_TEMP_HARD_CEILING_MC) med = SHELL_TEMP_HARD_CEILING_MC;
    if (cut > SHELL_TEMP_HARD_CEILING_MC) cut = SHELL_TEMP_HARD_CEILING_MC;
    if (med < high) med = high;
    if (cut < med) cut = med;
    g_shell_high_max_mc = high;
    g_shell_med_max_mc = med;
    g_shell_cutoff_mc = cut;
    g_shell_high_resume_mc = high > 1000 ? high - 1000 : 0;
    g_shell_med_resume_mc = med > 1000 ? med - 1000 : 0;
    g_shell_recover_mc = cut > 5000 ? cut - 5000 : 0;
}

static long long pick_opp_ge(const char *suffix, long long target) {
    char path[PATH_BUF];
    if (!make_path(path, sizeof(path), suffix)) return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    long long best = 0;
    char *p = buf;
    while (*p) {
        while (*p && (*p < '0' || *p > '9')) p++;
        if (!*p) break;
        char *end = NULL;
        long long v = strtoll(p, &end, 10);
        if (end == p) break;
        if (v >= target && (best == 0 || v < best)) best = v;
        p = end;
    }
    return best;
}

static bool opp_list_has(const char *suffix, long long want) {
    char path[PATH_BUF];
    if (!make_path(path, sizeof(path), suffix)) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    char *p = buf;
    while (*p) {
        while (*p && (*p < '0' || *p > '9')) p++;
        if (!*p) break;
        char *end = NULL;
        long long v = strtoll(p, &end, 10);
        if (end == p) break;
        if (v == want) return true;
        p = end;
    }
    return false;
}

static void capture_stock_baselines(void) {
    long long v = 0;
    if (read_sysfs(PATH_GPU_LIMIT, &v)) {
        g_has_gpu_limit = true;
        if (v > 0) g_stock_gpu_limit = v;
    }
    if (read_sysfs(PATH_MAX_FREQ, &v) && v > 0 && v < FREQ_BOOST_HIGH_1200) {
        g_stock_gpu_max = v;
    }
    if (read_sysfs(PATH_DDR_MIN, &v) && v > 0) {
        g_has_ddr = true;
        if (v < DDR_BOOST_MED) g_stock_ddr_min = v;
    }
    if (read_sysfs(PATH_DDR_MAX, &v) && v > 0) {
        g_ddr_max_avail = v;
    }
    if (read_sysfs(PATH_L3_MIN, &v) && v > 0) {
        g_has_l3 = true;
        if (v < L3_BOOST_MED) g_stock_l3_min = v;
    }
    if (read_sysfs(PATH_L3_MAX, &v) && v > 0) {
        g_l3_max_avail = v;
    }
    long long ddr_opp = pick_opp_ge(PATH_DDR_AVAIL, DDR_BOOST_ACTIVE_FLOOR);
    g_ddr_active_floor = ddr_opp > 0 ? ddr_opp : DDR_BOOST_ACTIVE_FALLBACK;
    g_ddr_active_floor = clamp_ll(g_ddr_active_floor, g_stock_ddr_min, g_ddr_max_avail);
    long long awake_opp = pick_opp_ge(PATH_DDR_AVAIL, DDR_BOOST_AWAKE_FLOOR_TARGET);
    g_ddr_awake_floor = awake_opp > 0 ? awake_opp :
                        (g_ddr_active_floor > 0 ? g_ddr_active_floor
                                                : DDR_BOOST_AWAKE_FLOOR_TARGET);
    g_ddr_awake_floor = clamp_ll(g_ddr_awake_floor, g_stock_ddr_min, g_ddr_max_avail);
    long long ddr_mid_opp = pick_opp_ge(PATH_DDR_AVAIL, DDR_BOOST_MID);
    g_ddr_mid_floor = ddr_mid_opp > 0 ? ddr_mid_opp : DDR_BOOST_MID;
    g_ddr_mid_floor = clamp_ll(g_ddr_mid_floor, g_stock_ddr_min, g_ddr_max_avail);
    long long l3_opp = pick_opp_ge(PATH_L3_AVAIL, L3_BOOST_ACTIVE);
    g_l3_active_floor = l3_opp > 0 ? l3_opp : L3_BOOST_ACTIVE;
    g_l3_active_floor = clamp_ll(g_l3_active_floor, g_stock_l3_min, g_l3_max_avail);
    long long l3_mid_opp = pick_opp_ge(PATH_L3_AVAIL, L3_BOOST_MID);
    g_l3_mid_floor = l3_mid_opp > 0 ? l3_mid_opp : L3_BOOST_MID;
    g_l3_mid_floor = clamp_ll(g_l3_mid_floor, g_stock_l3_min, g_l3_max_avail);
    g_gpu_has_pulse_opp = opp_list_has(PATH_GPU_AVAIL, FREQ_PULSE_LOWFREQ);
}

static void apply_hw(long long dvfs_period, long long user_valid, long long user_freq,
                     bool unlock_1200, long long ddr_min, long long l3_min) {
    long long want_glimit = unlock_1200 ? 0 : g_stock_gpu_limit;
    long long want_gmax   = unlock_1200 ? FREQ_BOOST_HIGH_1200 : g_stock_gpu_max;

    /* When unlocking 1200 MHz, raise limit & max_freq BEFORE setting user_freq. */
    if (unlock_1200) {
        if (g_has_gpu_limit && g_cur_glimit != want_glimit) {
            if (write_sysfs(PATH_GPU_LIMIT, want_glimit))
                g_cur_glimit = want_glimit;
        }
        if (g_cur_gmax != want_gmax) {
            if (write_sysfs(PATH_MAX_FREQ, want_gmax))
                g_cur_gmax = want_gmax;
        }
    }

    if (user_valid == 0) {
        if (g_cur_uvalid != 0) {
            if (write_sysfs(PATH_USER_VALID, 0))
                g_cur_uvalid = 0;
        }
        if (g_cur_ufreq != 0) {
            if (write_sysfs(PATH_USER_FREQ, 0))
                g_cur_ufreq = 0;
        }
    } else {
        if (g_cur_ufreq != user_freq) {
            if (write_sysfs(PATH_USER_FREQ, user_freq))
                g_cur_ufreq = user_freq;
        }
        if (g_cur_uvalid != 1) {
            if (write_sysfs(PATH_USER_VALID, 1))
                g_cur_uvalid = 1;
        }
    }

    /* When locking back to stock 960 MHz ceiling, restore limit & max_freq AFTER lowering user_freq. */
    if (!unlock_1200) {
        if (g_has_gpu_limit && g_cur_glimit != want_glimit) {
            if (write_sysfs(PATH_GPU_LIMIT, want_glimit))
                g_cur_glimit = want_glimit;
        }
        if (g_cur_gmax != want_gmax) {
            if (write_sysfs(PATH_MAX_FREQ, want_gmax))
                g_cur_gmax = want_gmax;
        }
    }

    if (g_cur_dvfs != dvfs_period) {
        if (write_sysfs(PATH_DVFS_PERIOD, dvfs_period))
            g_cur_dvfs = dvfs_period;
    }

    if (g_has_ddr) {
        long long want_ddr = clamp_ll(ddr_min, g_stock_ddr_min, g_ddr_max_avail);
        if (g_cur_ddr_min != want_ddr) {
            if (write_sysfs(PATH_DDR_MIN, want_ddr))
                g_cur_ddr_min = want_ddr;
        }
    }

    if (g_has_l3) {
        long long want_l3 = clamp_ll(l3_min, g_stock_l3_min, g_l3_max_avail);
        if (g_cur_l3_min != want_l3) {
            if (write_sysfs(PATH_L3_MIN, want_l3))
                g_cur_l3_min = want_l3;
        }
    }
}

static void restore_stock(void) {
    g_cur_uvalid  = -1;
    g_cur_ufreq   = -1;
    g_cur_dvfs    = -1;
    g_cur_glimit  = -1;
    g_cur_gmax    = -1;
    g_cur_ddr_min = -1;
    g_cur_l3_min  = -1;
    apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
}

static void write_status(const char *status_path, const struct status_info *si) {
    if (!status_path || !status_path[0] || !si) return;
    char tmp[PATH_BUF];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.XXXXXX", status_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;
    /* mkstemp() creates an unpredictable O_EXCL file in the same directory:
     * a pre-planted symlink/name can never be followed, and the final rename()
     * atomically replaces the destination itself (never follows it). */
    int fd = mkstemp(tmp);
    if (fd < 0) return;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    (void)fchmod(fd, 0644);
    FILE *fp = fdopen(fd, "w");
    if (!fp) {
        close(fd);
        unlink(tmp);
        return;
    }
    fprintf(fp,
            "version=3.5\n"
            "state=%s\n"
            "screen_off=%d\n"
            "container_up=%d\n"
            "cap_960=%d\n"
            "util_raw=%lld\n"
            "util=%lld\n"
            "demand_mhz=%lld\n"
            "cur_freq=%lld\n"
            "max_freq=%lld\n"
            "gpu_limit=%lld\n"
            "user_valid=%lld\n"
            "user_freq=%lld\n"
            "dvfs_period=%lld\n"
            "ddr_cur_freq=%lld\n"
            "ddr_min_freq=%lld\n"
            "l3_cur_freq=%lld\n"
            "l3_min_freq=%lld\n"
            "gpu_temp_mc=%lld\n"
            "shell_temp_mc=%lld\n"
            "soc_temp_mc=%lld\n"
            "batt_temp_mc=%lld\n"
            "thermal_guard=%d\n"
            "warm_guard=%d\n"
            "shell_soft=%d\n"
            "pulse_active=%d\n"
            "thermal_guard_reason=%s\n"
            "thermal_high_latched=%d\n"
            "thermal_med_latched=%d\n"
            "idle_poll_ms=%lld\n"
            "shell_high_max_mc=%lld\n"
            "shell_med_max_mc=%lld\n"
            "shell_cutoff_mc=%lld\n"
            "ft_active=%d\n"
            "ft_p95_us=%u\n"
            "ft_over=%u\n"
            "ft_boosts=%llu\n"
            "boost_entries=%llu\n"
            "high_entries=%llu\n"
            "thermal_throttles=%llu\n"
            "pid=%d\n",
            state_name(si->st), si->screen_off ? 1 : 0,
            si->container_up ? 1 : 0, si->cap_960 ? 1 : 0,
            si->util_raw, si->util, si->demand_mhz,
            si->cur_freq, si->max_freq, si->gpu_limit,
            g_cur_uvalid < 0 ? 0 : g_cur_uvalid,
            g_cur_ufreq < 0 ? 0 : g_cur_ufreq,
            g_cur_dvfs < 0 ? DVFS_STOCK : g_cur_dvfs,
            si->ddr_cur, g_cur_ddr_min < 0 ? g_stock_ddr_min : g_cur_ddr_min,
            si->l3_cur, g_cur_l3_min < 0 ? g_stock_l3_min : g_cur_l3_min,
            si->gpu_temp, si->shell_temp, si->soc_temp, si->batt_temp,
            si->thermal_guard ? 1 : 0,
            si->warm_guard ? 1 : 0,
            si->shell_soft ? 1 : 0,
            si->pulse_active ? 1 : 0,
            si->guard_reason ? si->guard_reason : "none",
            si->high_latched ? 1 : 0, si->med_latched ? 1 : 0,
            si->idle_poll_ms,
            si->shell_high_max_mc, si->shell_med_max_mc, si->shell_cutoff_mc,
            si->ft_active ? 1 : 0,
            si->ft_p95_us,
            (unsigned)si->ft_over,
            (unsigned long long)si->ft_boosts,
            (unsigned long long)si->boost_entries,
            (unsigned long long)si->high_entries,
            (unsigned long long)si->thermal_throttles,
            (int)getpid());
    if (ferror(fp)) {
        fclose(fp);
        unlink(tmp);
        return;
    }
    if (fclose(fp) != 0) {
        unlink(tmp);
        return;
    }
    if (rename(tmp, status_path) != 0)
        unlink(tmp);
}

static bool flag_exists(const char *flag1, const char *flag2) {
    if (flag1 && access(flag1, F_OK) == 0) return true;
    if (flag2 && access(flag2, F_OK) == 0) return true;
    return false;
}

static bool pidfile_alive(const char *path) {
    int fd;
    char buf[32];
    ssize_t n;
    char *end = NULL;
    long pid;
    char procpath[64];
    struct stat st;

    if (!path || !path[0]) return false;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    pid = strtol(buf, &end, 10);
    if (end == buf || pid <= 0) return false;
    snprintf(procpath, sizeof(procpath), "/proc/%ld", pid);
    return stat(procpath, &st) == 0 && S_ISDIR(st.st_mode);
}

/*
 * The gate normally owns the daemon lifecycle, but this daemon can also be
 * started standalone. Keep it honest in both cases: when ubuntu2604 is not
 * running there is nothing to boost, so drop to stock and sleep 5 s instead
 * of hammering the GPU sysfs nodes.
 */
static bool container_running(const char *pidfile) {
    struct stat st;

    if (!pidfile || !pidfile[0] || strcmp(pidfile, "none") == 0)
        return true;
    if (pidfile_alive(pidfile)) return true;
    char mount_path[PATH_BUF];
    if (!make_path(mount_path, sizeof(mount_path), PATH_CONTAINER_MOUNT))
        return false;
    return stat(mount_path, &st) == 0 && S_ISDIR(st.st_mode);
}

int main(int argc, char **argv) {
    const char *status_path   = DEFAULT_STATUS_PATH;
    const char *pidfile       = DEFAULT_PIDFILE;
    const char *container_pidfile = PATH_CONTAINER_PIDFILE;
    const char *ft_sock_path  = U2604_FT_DEFAULT_SOCK;
    bool status_set = false;
    bool pidfile_set = false;
    bool container_set = false;
    bool ft_sock_set = false;

    const char *ft_env = getenv("U2604_FT_SOCK");
    if (ft_env) {
        ft_sock_path = ft_env;
        ft_sock_set = true;
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--status") == 0 && i + 1 < argc) {
            status_path = argv[++i];
            status_set = true;
        } else if (strcmp(argv[i], "--pidfile") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
            pidfile_set = true;
        } else if (strcmp(argv[i], "--container-pidfile") == 0 &&
                   i + 1 < argc) {
            container_pidfile = argv[++i];
            container_set = true;
        } else if (strcmp(argv[i], "--ft-sock") == 0 && i + 1 < argc) {
            ft_sock_path = argv[++i];
            ft_sock_set = true;
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            const char *r = argv[++i];
            size_t rl = strlen(r);
            if (rl >= sizeof(g_root)) {
                fprintf(stderr, "u2604-gpufreq-boostd: --root too long\n");
                return 2;
            }
            memcpy(g_root, r, rl + 1);
            while (rl > 1 && g_root[rl - 1] == '/') g_root[--rl] = '\0';
        }
    }

    char status_buf[PATH_BUF];
    char pidfile_buf[PATH_BUF];
    char container_buf[PATH_BUF];
    char ft_sock_buf[PATH_BUF];
    char disable_flag1_buf[PATH_BUF];
    char disable_flag2_buf[PATH_BUF];
    char no1200_flag1_buf[PATH_BUF];
    char no1200_flag2_buf[PATH_BUF];
    if (!status_set && make_path(status_buf, sizeof(status_buf), status_path))
        status_path = status_buf;
    if (!pidfile_set && make_path(pidfile_buf, sizeof(pidfile_buf), pidfile))
        pidfile = pidfile_buf;
    if (!container_set &&
        make_path(container_buf, sizeof(container_buf), container_pidfile))
        container_pidfile = container_buf;
    if (!ft_sock_set && make_path(ft_sock_buf, sizeof(ft_sock_buf), ft_sock_path))
        ft_sock_path = ft_sock_buf;
    make_path(disable_flag1_buf, sizeof(disable_flag1_buf), DEFAULT_DISABLE_FLAG1);
    make_path(disable_flag2_buf, sizeof(disable_flag2_buf), DEFAULT_DISABLE_FLAG2);
    make_path(no1200_flag1_buf, sizeof(no1200_flag1_buf), DEFAULT_NO1200_FLAG1);
    make_path(no1200_flag2_buf, sizeof(no1200_flag2_buf), DEFAULT_NO1200_FLAG2);
    const char *disable_flag1 = disable_flag1_buf;
    const char *disable_flag2 = disable_flag2_buf;
    const char *no1200_flag1  = no1200_flag1_buf;
    const char *no1200_flag2  = no1200_flag2_buf;

    signal(SIGTERM, handle_sig);
    signal(SIGINT, handle_sig);
    /* SIGHUP must NOT stop the daemon (see v3.0 supervisor notes). */
    signal(SIGHUP, SIG_IGN);

    if (pidfile && pidfile[0]) {
        FILE *pf = fopen(pidfile, "w");
        if (pf) {
            fprintf(pf, "%d\n", (int)getpid());
            fclose(pf);
        }
    }

    char gpu_temp_path[ZONE_PATH_BUF], shell_temp_path[ZONE_PATH_BUF];
    char soc_temp_path[ZONE_PATH_BUF], batt_zone_path[ZONE_PATH_BUF];
    static const char *const gpu_zone_types[] = {"gpu-ss-max", NULL};
    static const char *const shell_zone_types[] = {"shell-thermal", NULL};
    static const char *const soc_zone_types[] = {"soc-thermal", "soc_max", "soc-max", NULL};
    static const char *const batt_zone_types[] = {
        "battery", "battery-thermal", "batt-thermal", "batt", NULL
    };
    find_first_thermal_zone(gpu_zone_types, gpu_temp_path, sizeof(gpu_temp_path));
    find_first_thermal_zone(shell_zone_types, shell_temp_path, sizeof(shell_temp_path));
    find_first_thermal_zone(soc_zone_types, soc_temp_path, sizeof(soc_temp_path));
    find_first_thermal_zone(batt_zone_types, batt_zone_path, sizeof(batt_zone_path));

    load_env_config();
    capture_stock_baselines();
    restore_stock();

    int ft_fd = open_ft_sock(ft_sock_path);
    struct ft_state fs = {0};
    uint64_t ft_boosts = 0;

    enum boost_state st = ST_IDLE;
    struct thermal_latches tl = {false, false};
    bool hard_guard_latched = false;
    int act_streak = 0;
    int med_streak = 0;
    int high_streak = 0;
    uint64_t low_since_ms = 0;
    uint64_t last_boost_exit_ms = 0;
    uint64_t last_status_ms = 0;
    uint64_t boost_entries = 0;
    uint64_t high_entries = 0;
    uint64_t thermal_throttles = 0;
    bool prev_screen_off = false;
    bool prev_container_up = true;
    bool prev_ft_fresh = false;
    bool shell_soft = false;
    bool warm_latched = false;
    bool pulse_active = false;
    uint64_t pulse_until_ms = 0;

    while (!g_stop) {
        uint64_t t = now_ms();
        long long util_raw = 0, cur_freq = 0, max_freq = g_stock_gpu_max;
        long long gpu_limit = g_stock_gpu_limit;
        long long ddr_cur = 0, l3_cur = 0;
        long long gpu_temp = -1, shell_temp = -1, soc_temp = -1, batt_temp = -1;
        long long bl = 1;

        bool bl_ok = read_sysfs(PATH_BACKLIGHT, &bl);
        bool screen_off = bl_ok && (bl == 0);
        bool container_up = container_running(container_pidfile);
        bool cap_960 = flag_exists(no1200_flag1, no1200_flag2);
        bool disabled = flag_exists(disable_flag1, disable_flag2);

        bool gpu_temp_ok = read_temp_mc(gpu_temp_path, &gpu_temp);
        bool shell_temp_ok = read_temp_mc(shell_temp_path, &shell_temp);
        bool soc_temp_ok = read_temp_mc(soc_temp_path, &soc_temp);
        bool batt_temp_ok = read_battery_temp(batt_zone_path, &batt_temp);
        const char *hard_reason = update_hard_guard(
            soc_temp_ok, soc_temp, batt_temp_ok, batt_temp, &hard_guard_latched);
        bool warm_enter = (soc_temp_ok && soc_temp >= SOC_TEMP_WARM_ENTER_MC) ||
                          (batt_temp_ok && batt_temp >= BATT_TEMP_WARM_ENTER_MC);
        bool warm_clear = soc_temp_ok && batt_temp_ok &&
                          soc_temp <= SOC_TEMP_WARM_CLEAR_MC &&
                          batt_temp <= BATT_TEMP_WARM_CLEAR_MC;
        if (warm_enter) warm_latched = true;
        else if (warm_latched && warm_clear) warm_latched = false;

        /*
         * Screen off or container stopped: release every boost override and
         * sleep 5 s. No GPU/thermal sysfs sampling at 20-50 ms while there
         * is no consumer for the boost.
         */
        if (screen_off || !container_up) {
            enum boost_state prev = st;
            uint64_t status_interval = 5000ULL;

            drain_ft_sock(ft_fd, t, &fs, true);
            fs.has_pkt = false;
            st = disabled ? ST_DISABLED : ST_IDLE;
            apply_hw(DVFS_STOCK, 0, 0, false,
                     g_stock_ddr_min, g_stock_l3_min);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;
            shell_soft = false;
            pulse_active = false;
            pulse_until_ms = 0;

            read_sysfs(PATH_CUR_FREQ, &cur_freq);
            read_sysfs(PATH_MAX_FREQ, &max_freq);
            if (g_has_gpu_limit) read_sysfs(PATH_GPU_LIMIT, &gpu_limit);
            if (g_has_ddr) read_sysfs(PATH_DDR_CUR, &ddr_cur);
            if (g_has_l3) read_sysfs(PATH_L3_CUR, &l3_cur);

            if (st != prev || screen_off != prev_screen_off ||
                container_up != prev_container_up ||
                last_status_ms == 0 ||
                t - last_status_ms >= status_interval) {
                struct status_info si = {
                    .st = st,
                    .cur_freq = cur_freq,
                    .max_freq = max_freq,
                    .gpu_limit = gpu_limit,
                    .ddr_cur = ddr_cur,
                    .l3_cur = l3_cur,
                    .gpu_temp = gpu_temp_ok ? gpu_temp : -1,
                    .shell_temp = shell_temp_ok ? shell_temp : -1,
                    .soc_temp = soc_temp_ok ? soc_temp : -1,
                    .batt_temp = batt_temp_ok ? batt_temp : -1,
                    .screen_off = screen_off,
                    .cap_960 = cap_960,
                    .container_up = container_up,
                    .thermal_guard = hard_guard_latched,
                    .warm_guard = warm_latched,
                    .shell_soft = shell_soft,
                    .pulse_active = pulse_active,
                    .high_latched = tl.high,
                    .med_latched = tl.med,
                    .idle_poll_ms = g_idle_poll_ms,
                    .shell_high_max_mc = g_shell_high_max_mc,
                    .shell_med_max_mc = g_shell_med_max_mc,
                    .shell_cutoff_mc = g_shell_cutoff_mc,
                    .guard_reason = hard_reason,
                    .ft_active = false,
                    .ft_p95_us = 0,
                    .ft_over = 0,
                    .ft_boosts = ft_boosts,
                    .boost_entries = boost_entries,
                    .high_entries = high_entries,
                    .thermal_throttles = thermal_throttles,
                };
                write_status(status_path, &si);
                last_status_ms = t;
                prev_screen_off = screen_off;
                prev_container_up = container_up;
                prev_ft_fresh = false;
            }
            sleep_ms(5000);
            continue;
        }
        prev_container_up = container_up;

        bool ft_new = drain_ft_sock(ft_fd, t, &fs, false);
        bool ft_fresh = fs.has_pkt && (t >= fs.last_rx_ms) &&
                        (t - fs.last_rx_ms <= U2604_FT_STALE_MS);

        read_sysfs(PATH_UTIL, &util_raw);
        read_sysfs(PATH_CUR_FREQ, &cur_freq);
        bool max_freq_ok = read_sysfs(PATH_MAX_FREQ, &max_freq);
        bool gpu_limit_ok = false;
        if (g_has_gpu_limit)
            gpu_limit_ok = read_sysfs(PATH_GPU_LIMIT, &gpu_limit);
        if (st == ST_BOOST_HIGH) {
            if (gpu_limit_ok) g_cur_glimit = gpu_limit;
            if (max_freq_ok) g_cur_gmax = max_freq;
        }
        if (g_has_ddr) read_sysfs(PATH_DDR_CUR, &ddr_cur);
        if (g_has_l3) read_sysfs(PATH_L3_CUR, &l3_cur);

        long long util = util_raw;
        if (util < 0) util = 0;
        if (util > 100) util = 100;

        bool ft_idle = ft_fresh && ((fs.flags & U2604_FT_FLAG_IDLE) != 0);
        bool ft_stall_flag = ft_fresh && ((fs.flags & U2604_FT_FLAG_STALL) != 0);
        uint64_t ft_budget = ft_fresh ? (uint64_t)fs.target_period_us : 0ULL;
        bool ft_over = ft_fresh && !ft_idle &&
                       ((fs.consecutive_over >= 2) ||
                        ((uint64_t)fs.p95_us * 100ULL > ft_budget * 115ULL));
        bool ft_severe = ft_fresh && !ft_idle &&
                         (ft_stall_flag ||
                          ((uint64_t)fs.max_us * 10ULL > ft_budget * 18ULL) ||
                          (fs.over_budget_frames >= 3 && util >= 40));
        bool ft_calm = ft_fresh && !ft_idle && fs.window_frames > 0 &&
                       fs.over_budget_frames == 0 && fs.consecutive_over == 0 &&
                       ((uint64_t)fs.p95_us * 100ULL < ft_budget * 78ULL);

        long long freq_mhz = cur_freq / 1000000LL;
        long long demand_mhz = (freq_mhz * util) / 100LL;
        bool lowfreq_saturated = (util >= LOWFREQ_UTIL_MIN &&
                                  freq_mhz < LOWFREQ_FREQ_MAX_MHZ);

        enum boost_state prev = st;
        const char *guard_reason = hard_reason;

        bool thermal_sensor_invalid = !gpu_temp_ok || !shell_temp_ok;
        bool gpu_hard_cutoff = gpu_temp_ok && gpu_temp >= GPU_TEMP_CUTOFF_MC;
        bool shell_cutoff_hit = shell_temp_ok &&
                                shell_temp >= g_shell_cutoff_mc;
        bool thermal_recovered = gpu_temp_ok && shell_temp_ok &&
                                 gpu_temp < GPU_TEMP_RECOVER_MC &&
                                 shell_temp < g_shell_recover_mc;
        bool high_ok = thermal_high_allowed(gpu_temp, shell_temp, &tl.high);
        bool med_ok = thermal_med_allowed(gpu_temp, shell_temp, &tl.med);
        bool hard_guard_block = hard_guard_latched || gpu_hard_cutoff ||
                                thermal_sensor_invalid;

        if (!disabled) {
            if (hard_guard_block) {
                shell_soft = false;
            } else if (shell_cutoff_hit) {
                shell_soft = true;
            } else if (shell_soft && shell_temp_ok &&
                       shell_temp < g_shell_recover_mc) {
                shell_soft = false;
            }
        }

        if (disabled) {
            st = ST_DISABLED;
            apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;
            shell_soft = false;
            pulse_active = false;
            pulse_until_ms = 0;
        } else if (hard_guard_block) {
            if (st != ST_THERMAL_COOLDOWN) {
                st = ST_THERMAL_COOLDOWN;
                thermal_throttles++;
                last_boost_exit_ms = t;
            }
            apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;
            shell_soft = false;
            pulse_active = false;
            pulse_until_ms = 0;
            if (!hard_guard_latched) {
                if (thermal_sensor_invalid)
                    guard_reason = "sensor";
                else if (gpu_hard_cutoff)
                    guard_reason = "gpu";
            }
        } else {
            if (st == ST_DISABLED) st = ST_IDLE;

            if (st == ST_THERMAL_COOLDOWN) {
                apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                pulse_active = false;
                pulse_until_ms = 0;
                if (thermal_recovered) {
                    st = ST_IDLE;
                    tl.high = false;
                    tl.med = false;
                    shell_soft = false;
                } else {
                    if (thermal_sensor_invalid)
                        guard_reason = "sensor";
                    else if (gpu_hard_cutoff)
                        guard_reason = "gpu";
                    else
                        guard_reason = "recover";
                }
            } else if (warm_latched) {
                st = ST_ACTIVE_DVFS;
                pulse_active = false;
                pulse_until_ms = 0;
                apply_hw(DVFS_FAST, 0, 0, false,
                         g_ddr_awake_floor, g_l3_active_floor);
                act_streak = med_streak = high_streak = 0;
                low_since_ms = 0;
                guard_reason = "warm";
            } else if (shell_soft) {
                st = ST_ACTIVE_DVFS;
                pulse_active = false;
                pulse_until_ms = 0;
                apply_hw(DVFS_FAST, 0, 0, false,
                         g_ddr_awake_floor, g_l3_active_floor);
                act_streak = med_streak = high_streak = 0;
                low_since_ms = 0;
                guard_reason = "shell_soft";
            } else {
                long long freq_med  = FREQ_BOOST_MED <= g_stock_gpu_max ? FREQ_BOOST_MED : g_stock_gpu_max;
                long long freq_mid  = FREQ_BOOST_MID <= g_stock_gpu_max ? FREQ_BOOST_MID : g_stock_gpu_max;
                bool unlock_1200    = !cap_960 && g_has_gpu_limit;
                long long freq_high = unlock_1200 ? FREQ_BOOST_HIGH_1200 : g_stock_gpu_max;

                /* v3.5 Frame-Time Driven Fast-Up (respects all thermal caps above;
                 * acts strictly on newly arrived packets to prevent re-promotion
                 * bounce from an already-consumed packet inside the stale window). */
                bool ft_promoted = false;
                if (ft_new && ft_severe && med_ok) {
                    if (high_ok && (util >= 40 || demand_mhz >= DEMAND_MED_ENTER_MHZ || ft_stall_flag)) {
                        if (st < ST_BOOST_HIGH) {
                            if (st < ST_BOOST_MED) boost_entries++;
                            high_entries++;
                            ft_boosts++;
                            st = ST_BOOST_HIGH;
                            pulse_active = false;
                            low_since_ms = 0;
                            act_streak = med_streak = high_streak = 0;
                            apply_hw(DVFS_FAST, 1, freq_high, unlock_1200, DDR_BOOST_HIGH, L3_BOOST_HIGH);
                            ft_promoted = true;
                        }
                    } else if (util >= UTIL_MID_ENTER && st < ST_BOOST_MID) {
                        if (st < ST_BOOST_MED) boost_entries++;
                        ft_boosts++;
                        st = ST_BOOST_MID;
                        pulse_active = false;
                        low_since_ms = 0;
                        act_streak = med_streak = high_streak = 0;
                        apply_hw(DVFS_FAST, 1, freq_mid, false, g_ddr_mid_floor, g_l3_mid_floor);
                        ft_promoted = true;
                    } else if (st < ST_BOOST_MED) {
                        boost_entries++;
                        ft_boosts++;
                        st = ST_BOOST_MED;
                        pulse_active = false;
                        low_since_ms = 0;
                        act_streak = med_streak = high_streak = 0;
                        apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                        ft_promoted = true;
                    }
                } else if (ft_new && ft_over && med_ok && st < ST_BOOST_MED) {
                    boost_entries++;
                    ft_boosts++;
                    st = ST_BOOST_MED;
                    pulse_active = false;
                    low_since_ms = 0;
                    act_streak = med_streak = high_streak = 0;
                    apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                    ft_promoted = true;
                }

                if (!ft_promoted) switch (st) {
                case ST_IDLE:
                    apply_hw(DVFS_FAST, 0, 0, false,
                             g_ddr_awake_floor, g_stock_l3_min);
                    pulse_active = false;
                    if (demand_mhz >= DEMAND_ACTIVE_ENTER_MHZ ||
                        lowfreq_saturated) {
                        act_streak++;
                    } else {
                        act_streak = 0;
                    }
                    if (act_streak >= ACT_STREAK_ENTER) {
                        st = ST_ACTIVE_DVFS;
                        act_streak = 0;
                        low_since_ms = 0;
                        med_streak = (demand_mhz >= DEMAND_MED_ENTER_MHZ &&
                                      med_ok) ? MED_STREAK_SEED : 0;
                        high_streak = 0;
                        if (lowfreq_saturated && g_gpu_has_pulse_opp) {
                            pulse_active = true;
                            pulse_until_ms = t + LOWFREQ_PULSE_MS;
                            apply_hw(DVFS_FAST, 1, FREQ_PULSE_LOWFREQ,
                                     false, g_ddr_awake_floor,
                                     g_l3_active_floor);
                        } else {
                            pulse_active = false;
                            apply_hw(DVFS_FAST, 0, 0, false,
                                     g_ddr_awake_floor,
                                     g_l3_active_floor);
                        }
                    }
                    break;

                case ST_ACTIVE_DVFS: {
                    bool pulse_now = false;
                    if (g_gpu_has_pulse_opp && lowfreq_saturated) {
                        /* Keep pulsing 441.6 MHz while the GPU is still
                         * saturated at low frequency; refresh the grace
                         * window on every sample. */
                        pulse_active = true;
                        pulse_until_ms = t + LOWFREQ_PULSE_MS;
                        pulse_now = true;
                    } else if (pulse_active && t < pulse_until_ms &&
                               freq_mhz < LOWFREQ_FREQ_MAX_MHZ) {
                        pulse_now = true;
                    } else {
                        pulse_active = false;
                    }
                    if (pulse_now) {
                        apply_hw(DVFS_FAST, 1, FREQ_PULSE_LOWFREQ,
                                 false, g_ddr_awake_floor,
                                 g_l3_active_floor);
                    } else {
                        apply_hw(DVFS_FAST, 0, 0, false,
                                 g_ddr_awake_floor, g_l3_active_floor);
                    }
                    if (demand_mhz >= DEMAND_MED_ENTER_MHZ && med_ok &&
                        (last_boost_exit_ms == 0 ||
                         t - last_boost_exit_ms >= BOOST_REENTRY_COOLDOWN_MS)) {
                        med_streak++;
                        low_since_ms = 0;
                        if (med_streak >= MED_STREAK_ENTER) {
                            st = ST_BOOST_MED;
                            boost_entries++;
                            med_streak = 0;
                            pulse_active = false;
                            apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                            high_streak = (demand_mhz >= DEMAND_HIGH_ENTER_MHZ && high_ok) ? 1 : 0;
                        }
                    } else {
                        med_streak = 0;
                        if (demand_mhz < DEMAND_ACTIVE_EXIT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_ACTIVE_EXIT_MS) {
                                st = ST_IDLE;
                                apply_hw(DVFS_FAST, 0, 0, false,
                                         g_ddr_awake_floor, g_stock_l3_min);
                                act_streak = med_streak = high_streak = 0;
                                low_since_ms = 0;
                                pulse_active = false;
                            }
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;
                }

                case ST_BOOST_MED:
                    if (!med_ok) {
                        st = ST_ACTIVE_DVFS;
                        pulse_active = false;
                        apply_hw(DVFS_FAST, 0, 0, false,
                                 g_ddr_awake_floor, g_l3_active_floor);
                        med_streak = high_streak = 0;
                        low_since_ms = 0;
                        last_boost_exit_ms = t;
                        break;
                    }
                    apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                    if (demand_mhz >= DEMAND_HIGH_ENTER_MHZ && high_ok) {
                        high_streak++;
                        low_since_ms = 0;
                        if (high_streak >= HIGH_STREAK_ENTER) {
                            st = ST_BOOST_HIGH;
                            high_entries++;
                            apply_hw(DVFS_FAST, 1, freq_high, unlock_1200, DDR_BOOST_HIGH, L3_BOOST_HIGH);
                        }
                    } else {
                        high_streak = 0;
                        if (demand_mhz < DEMAND_MED_EXIT_MHZ) {
                            uint64_t hold_ms = ft_calm ? HOLD_FT_SMOOTH_DOWN_MS : HOLD_MED_EXIT_MS;
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= hold_ms) {
                                st = ST_ACTIVE_DVFS;
                                pulse_active = false;
                                apply_hw(DVFS_FAST, 0, 0, false,
                                         g_ddr_awake_floor,
                                         g_l3_active_floor);
                                med_streak = 0;
                                low_since_ms = 0;
                                last_boost_exit_ms = t;
                            }
                        } else if (util >= UTIL_MID_ENTER && !ft_calm) {
                            st = ST_BOOST_MID;
                            low_since_ms = 0;
                            apply_hw(DVFS_FAST, 1, freq_mid, false,
                                     g_ddr_mid_floor, g_l3_mid_floor);
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;

                case ST_BOOST_MID:
                    if (!med_ok) {
                        st = ST_ACTIVE_DVFS;
                        pulse_active = false;
                        apply_hw(DVFS_FAST, 0, 0, false,
                                 g_ddr_awake_floor, g_l3_active_floor);
                        med_streak = high_streak = 0;
                        low_since_ms = 0;
                        last_boost_exit_ms = t;
                        break;
                    }
                    apply_hw(DVFS_FAST, 1, freq_mid, false,
                             g_ddr_mid_floor, g_l3_mid_floor);
                    if (demand_mhz >= DEMAND_HIGH_ENTER_MHZ && high_ok) {
                        high_streak++;
                        low_since_ms = 0;
                        if (high_streak >= HIGH_STREAK_ENTER) {
                            st = ST_BOOST_HIGH;
                            high_entries++;
                            apply_hw(DVFS_FAST, 1, freq_high, unlock_1200,
                                     DDR_BOOST_HIGH, L3_BOOST_HIGH);
                        }
                    } else {
                        high_streak = 0;
                        if (demand_mhz < DEMAND_MED_EXIT_MHZ) {
                            uint64_t hold_ms = ft_calm ? HOLD_FT_SMOOTH_DOWN_MS : HOLD_MED_EXIT_MS;
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= hold_ms) {
                                st = ST_ACTIVE_DVFS;
                                pulse_active = false;
                                apply_hw(DVFS_FAST, 0, 0, false,
                                         g_ddr_awake_floor,
                                         g_l3_active_floor);
                                med_streak = 0;
                                low_since_ms = 0;
                                last_boost_exit_ms = t;
                            }
                        } else if (util < UTIL_MID_EXIT) {
                            st = ST_BOOST_MED;
                            low_since_ms = 0;
                            apply_hw(DVFS_FAST, 1, freq_med, false,
                                     DDR_BOOST_MED, L3_BOOST_MED);
                        } else if (ft_calm && util < UTIL_MID_ENTER) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_FT_SMOOTH_DOWN_MS) {
                                st = ST_BOOST_MED;
                                low_since_ms = 0;
                                apply_hw(DVFS_FAST, 1, freq_med, false,
                                         DDR_BOOST_MED, L3_BOOST_MED);
                            }
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;

                case ST_BOOST_HIGH:
                    if (!high_ok) {
                        if (med_ok) {
                            st = ST_BOOST_MED;
                            apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                        } else {
                            st = ST_ACTIVE_DVFS;
                            apply_hw(DVFS_FAST, 0, 0, false,
                                     g_ddr_awake_floor, g_l3_active_floor);
                            med_streak = high_streak = 0;
                            last_boost_exit_ms = t;
                        }
                        low_since_ms = 0;
                    } else {
                        apply_hw(DVFS_FAST, 1, freq_high, unlock_1200, DDR_BOOST_HIGH, L3_BOOST_HIGH);
                        if (demand_mhz < DEMAND_HIGH_DOWN_ACT_MHZ) {
                            uint64_t hold_ms = ft_calm ? HOLD_FT_SMOOTH_DOWN_MS : HOLD_HIGH_EXIT_MS;
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= hold_ms) {
                                st = ST_ACTIVE_DVFS;
                                apply_hw(DVFS_FAST, 0, 0, false,
                                         g_ddr_awake_floor,
                                         g_l3_active_floor);
                                med_streak = high_streak = 0;
                                low_since_ms = 0;
                                last_boost_exit_ms = t;
                            }
                        } else if (demand_mhz < DEMAND_HIGH_DOWN_MED_MHZ || (ft_calm && util < UTIL_MID_ENTER)) {
                            uint64_t hold_ms = ft_calm ? HOLD_FT_SMOOTH_DOWN_MS : HOLD_HIGH_EXIT_MS;
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= hold_ms) {
                                st = ST_BOOST_MED;
                                apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                                high_streak = 0;
                                low_since_ms = 0;
                            }
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;

                case ST_THERMAL_COOLDOWN:
                case ST_DISABLED:
                    break;
                }
            }
        }

        uint64_t status_interval = (st == ST_IDLE || st == ST_DISABLED ||
                                    st == ST_THERMAL_COOLDOWN)
                                 ? 5000ULL : 1000ULL;
        if (st != prev || screen_off != prev_screen_off ||
            ft_fresh != prev_ft_fresh ||
            last_status_ms == 0 || t - last_status_ms >= status_interval) {
            struct status_info si = {
                .st = st,
                .util_raw = util_raw,
                .util = util,
                .demand_mhz = demand_mhz,
                .cur_freq = cur_freq,
                .max_freq = max_freq,
                .gpu_limit = gpu_limit,
                .ddr_cur = ddr_cur,
                .l3_cur = l3_cur,
                .gpu_temp = gpu_temp_ok ? gpu_temp : -1,
                .shell_temp = shell_temp_ok ? shell_temp : -1,
                .soc_temp = soc_temp_ok ? soc_temp : -1,
                .batt_temp = batt_temp_ok ? batt_temp : -1,
                .screen_off = screen_off,
                .cap_960 = cap_960,
                .container_up = container_up,
                .thermal_guard = hard_guard_latched || st == ST_THERMAL_COOLDOWN,
                .warm_guard = warm_latched,
                .shell_soft = shell_soft,
                .pulse_active = pulse_active,
                .high_latched = tl.high,
                .med_latched = tl.med,
                .idle_poll_ms = g_idle_poll_ms,
                .shell_high_max_mc = g_shell_high_max_mc,
                .shell_med_max_mc = g_shell_med_max_mc,
                .shell_cutoff_mc = g_shell_cutoff_mc,
                .guard_reason = guard_reason,
                .ft_active = ft_fresh,
                .ft_p95_us = ft_fresh ? fs.p95_us : 0U,
                .ft_over = ft_fresh ? fs.over_budget_frames : 0U,
                .ft_boosts = ft_boosts,
                .boost_entries = boost_entries,
                .high_entries = high_entries,
                .thermal_throttles = thermal_throttles,
            };
            write_status(status_path, &si);
            last_status_ms = t;
            prev_screen_off = screen_off;
            prev_ft_fresh = ft_fresh;
        }

        int delay = (st == ST_DISABLED) ? 500
                  : (st == ST_THERMAL_COOLDOWN) ? 100
                  : (st == ST_IDLE) ? (int)g_idle_poll_ms
                  : ACTIVE_POLL_MS;
        wait_ft_or_timeout_ms(ft_fd, delay);
    }

    if (ft_fd >= 0) {
        close(ft_fd);
        (void)unlink(ft_sock_path);
    }
    restore_stock();
    struct status_info si = {
        .st = ST_IDLE,
        .max_freq = g_stock_gpu_max,
        .gpu_limit = g_stock_gpu_limit,
        .gpu_temp = -1,
        .shell_temp = -1,
        .soc_temp = -1,
        .batt_temp = -1,
        .idle_poll_ms = g_idle_poll_ms,
        .shell_high_max_mc = g_shell_high_max_mc,
        .shell_med_max_mc = g_shell_med_max_mc,
        .shell_cutoff_mc = g_shell_cutoff_mc,
        .guard_reason = "none",
        .ft_active = false,
        .ft_p95_us = 0,
        .ft_over = 0,
        .ft_boosts = ft_boosts,
        .boost_entries = boost_entries,
        .high_entries = high_entries,
        .thermal_throttles = thermal_throttles,
    };
    write_status(status_path, &si);
    return 0;
}
