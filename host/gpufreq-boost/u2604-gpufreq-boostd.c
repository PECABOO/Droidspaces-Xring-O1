/*
 * u2604-gpufreq-boostd.c (v3.0) — Frequency-weighted Lazy on-demand GPU + DDR + L3
 * boost daemon for XRING O1 (Xiaomi Pad 7 Ultra / Mali-G925-Immortalis MC16).
 *
 * Key v3.0 upgrades over v2.1:
 *  - On-demand 1200 MHz GPU unlock in BOOST_HIGH:
 *      Temporarily lowers /sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit
 *      from stock (2 -> 960 MHz cap) to 0 and raises gpufreq/max_freq to 1200 MHz
 *      ONLY while in BOOST_HIGH and within strict dual-sensor thermal limits.
 *      Immediately restores stock limit & max_freq on step-down, idle, screen-off,
 *      thermal throttle, disable, or signal exit.
 *  - Coordinated DDR & L3 bus boost:
 *      BOOST_MED:  GPU 806.4 MHz | DDR min 6400 MHz | L3 min 1132.8 MHz
 *      BOOST_HIGH: GPU 1200 MHz  | DDR min 9600 MHz | L3 min 1593.6 MHz
 *      IDLE / ACTIVE_DVFS / COOLDOWN / DISABLED / screen-off:
 *                  strictly restores captured stock DDR min & L3 min.
 *  - Retains v2.1 frequency-weighted demand (zero idle ping-pong), wide hysteresis,
 *    screen-off awareness, dual thermal guardrails (gpu-ss-max & shell-thermal),
 *    and optional .no-1200 cap flag for 960 MHz ceiling fallback.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PATH_UTIL         "/sys/class/devfreq/gpufreq/dynamic/util"
#define PATH_CUR_FREQ     "/sys/class/devfreq/gpufreq/cur_freq"
#define PATH_MAX_FREQ     "/sys/class/devfreq/gpufreq/max_freq"
#define PATH_USER_FREQ    "/sys/class/devfreq/gpufreq/dynamic/user_freq"
#define PATH_USER_VALID   "/sys/class/devfreq/gpufreq/dynamic/user_valid"
#define PATH_DVFS_PERIOD  "/sys/devices/platform/soc/e9f80000.gpu/dvfs_period"
#define PATH_GPU_LIMIT    "/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit"
#define PATH_DDR_MIN      "/sys/class/devfreq/ddr_devfreq/min_freq"
#define PATH_DDR_CUR      "/sys/class/devfreq/ddr_devfreq/cur_freq"
#define PATH_DDR_MAX      "/sys/class/devfreq/ddr_devfreq/max_freq"
#define PATH_L3_MIN       "/sys/class/devfreq/l3_devfreq/min_freq"
#define PATH_L3_CUR       "/sys/class/devfreq/l3_devfreq/cur_freq"
#define PATH_L3_MAX       "/sys/class/devfreq/l3_devfreq/max_freq"
#define PATH_BACKLIGHT    "/sys/class/backlight/panel0-backlight/brightness"
#define PATH_CONTAINER_PIDFILE "/data/local/Droidspaces/Pids/ubuntu2604.pid"
#define PATH_CONTAINER_MOUNT   "/mnt/Droidspaces/ubuntu2604/proc/1"

#define FREQ_BOOST_MED        806400000LL
#define FREQ_BOOST_HIGH_CAP   960000000LL
#define FREQ_BOOST_HIGH_1200  1200000000LL

#define DDR_BOOST_MED         6400000000LL
#define DDR_BOOST_HIGH        9600000000LL
#define L3_BOOST_MED          1132800000LL
#define L3_BOOST_HIGH         1593600000LL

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
#define BOOST_REENTRY_COOLDOWN_MS 1000ULL

/* Thermal thresholds (millidegrees C) */
#define GPU_TEMP_HIGH_MAX_MC     72000
#define GPU_TEMP_MED_MAX_MC      76000
#define GPU_TEMP_CUTOFF_MC       78000
#define GPU_TEMP_RECOVER_MC      68000

#define SHELL_TEMP_HIGH_MAX_MC   42000
#define SHELL_TEMP_MED_MAX_MC    44000
#define SHELL_TEMP_CUTOFF_MC     45000
#define SHELL_TEMP_RECOVER_MC    40000

enum boost_state {
    ST_IDLE = 0,
    ST_ACTIVE_DVFS,
    ST_BOOST_MED,
    ST_BOOST_HIGH,
    ST_THERMAL_COOLDOWN,
    ST_DISABLED,
};

static volatile sig_atomic_t g_stop = 0;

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

static bool read_ll(const char *path, long long *out) {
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

static bool write_ll(const char *path, long long val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%lld\n", val);
    ssize_t n = write(fd, buf, (size_t)len);
    close(fd);
    return n > 0;
}

static void find_thermal_zone(const char *want_type, char *out_path, size_t out_sz) {
    out_path[0] = '\0';
    DIR *d = opendir("/sys/class/thermal");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
        char tpath[320];
        snprintf(tpath, sizeof(tpath), "/sys/class/thermal/%s/type", de->d_name);
        int fd = open(tpath, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char tbuf[64];
        ssize_t n = read(fd, tbuf, sizeof(tbuf) - 1);
        close(fd);
        if (n <= 0) continue;
        tbuf[n] = '\0';
        while (n > 0 && (tbuf[n - 1] == '\n' || tbuf[n - 1] == '\r'))
            tbuf[--n] = '\0';
        if (strcmp(tbuf, want_type) == 0) {
            snprintf(out_path, out_sz, "/sys/class/thermal/%s/temp", de->d_name);
            break;
        }
    }
    closedir(d);
}

static const char *state_name(enum boost_state st) {
    switch (st) {
        case ST_IDLE:             return "IDLE";
        case ST_ACTIVE_DVFS:      return "ACTIVE_DVFS";
        case ST_BOOST_MED:        return "BOOST_MED";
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

static void capture_stock_baselines(void) {
    long long v = 0;
    if (read_ll(PATH_GPU_LIMIT, &v)) {
        g_has_gpu_limit = true;
        if (v > 0) g_stock_gpu_limit = v;
    }
    if (read_ll(PATH_MAX_FREQ, &v) && v > 0 && v < FREQ_BOOST_HIGH_1200) {
        g_stock_gpu_max = v;
    }
    if (read_ll(PATH_DDR_MIN, &v) && v > 0) {
        g_has_ddr = true;
        if (v < DDR_BOOST_MED) g_stock_ddr_min = v;
    }
    if (read_ll(PATH_DDR_MAX, &v) && v > 0) {
        g_ddr_max_avail = v;
    }
    if (read_ll(PATH_L3_MIN, &v) && v > 0) {
        g_has_l3 = true;
        if (v < L3_BOOST_MED) g_stock_l3_min = v;
    }
    if (read_ll(PATH_L3_MAX, &v) && v > 0) {
        g_l3_max_avail = v;
    }
}

static long long clamp_ll(long long val, long long lo, long long hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

static void apply_hw(long long dvfs_period, long long user_valid, long long user_freq,
                     bool unlock_1200, long long ddr_min, long long l3_min) {
    long long want_glimit = unlock_1200 ? 0 : g_stock_gpu_limit;
    long long want_gmax   = unlock_1200 ? FREQ_BOOST_HIGH_1200 : g_stock_gpu_max;

    /* When unlocking 1200 MHz, raise limit & max_freq BEFORE setting user_freq. */
    if (unlock_1200) {
        if (g_has_gpu_limit && g_cur_glimit != want_glimit) {
            write_ll(PATH_GPU_LIMIT, want_glimit);
            g_cur_glimit = want_glimit;
        }
        if (g_cur_gmax != want_gmax) {
            write_ll(PATH_MAX_FREQ, want_gmax);
            g_cur_gmax = want_gmax;
        }
    }

    if (user_valid == 0) {
        if (g_cur_uvalid != 0) {
            write_ll(PATH_USER_VALID, 0);
            g_cur_uvalid = 0;
        }
        if (g_cur_ufreq != 0) {
            write_ll(PATH_USER_FREQ, 0);
            g_cur_ufreq = 0;
        }
    } else {
        if (g_cur_ufreq != user_freq) {
            write_ll(PATH_USER_FREQ, user_freq);
            g_cur_ufreq = user_freq;
        }
        if (g_cur_uvalid != 1) {
            write_ll(PATH_USER_VALID, 1);
            g_cur_uvalid = 1;
        }
    }

    /* When locking back to stock 960 MHz ceiling, restore limit & max_freq AFTER lowering user_freq. */
    if (!unlock_1200) {
        if (g_has_gpu_limit && g_cur_glimit != want_glimit) {
            write_ll(PATH_GPU_LIMIT, want_glimit);
            g_cur_glimit = want_glimit;
        }
        if (g_cur_gmax != want_gmax) {
            write_ll(PATH_MAX_FREQ, want_gmax);
            g_cur_gmax = want_gmax;
        }
    }

    if (g_cur_dvfs != dvfs_period) {
        write_ll(PATH_DVFS_PERIOD, dvfs_period);
        g_cur_dvfs = dvfs_period;
    }

    if (g_has_ddr) {
        long long want_ddr = clamp_ll(ddr_min, g_stock_ddr_min, g_ddr_max_avail);
        if (g_cur_ddr_min != want_ddr) {
            write_ll(PATH_DDR_MIN, want_ddr);
            g_cur_ddr_min = want_ddr;
        }
    }

    if (g_has_l3) {
        long long want_l3 = clamp_ll(l3_min, g_stock_l3_min, g_l3_max_avail);
        if (g_cur_l3_min != want_l3) {
            write_ll(PATH_L3_MIN, want_l3);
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

static void write_status(const char *status_path, enum boost_state st,
                         long long util_raw, long long util_clamped,
                         long long demand_mhz, long long cur_freq,
                         long long max_freq, long long gpu_limit,
                         long long ddr_cur, long long l3_cur,
                         long long gpu_temp, long long shell_temp,
                         bool screen_off, bool cap_960,
                         uint64_t boost_entries, uint64_t high_entries,
                         uint64_t thermal_throttles) {
    if (!status_path || !status_path[0]) return;
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp", status_path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp,
            "version=3.1\n"
            "state=%s\n"
            "screen_off=%d\n"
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
            "boost_entries=%llu\n"
            "high_entries=%llu\n"
            "thermal_throttles=%llu\n"
            "pid=%d\n",
            state_name(st), screen_off ? 1 : 0, cap_960 ? 1 : 0,
            util_raw, util_clamped, demand_mhz,
            cur_freq, max_freq, gpu_limit,
            g_cur_uvalid < 0 ? 0 : g_cur_uvalid,
            g_cur_ufreq < 0 ? 0 : g_cur_ufreq,
            g_cur_dvfs < 0 ? DVFS_STOCK : g_cur_dvfs,
            ddr_cur, g_cur_ddr_min < 0 ? g_stock_ddr_min : g_cur_ddr_min,
            l3_cur, g_cur_l3_min < 0 ? g_stock_l3_min : g_cur_l3_min,
            gpu_temp, shell_temp,
            (unsigned long long)boost_entries,
            (unsigned long long)high_entries,
            (unsigned long long)thermal_throttles,
            (int)getpid());
    fclose(fp);
    chmod(tmp, 0644);
    rename(tmp, status_path);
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
 * started standalone.  Keep it honest in both cases: when ubuntu2604 is not
 * running there is nothing to boost, so drop to stock and sleep 5 s instead
 * of hammering the GPU sysfs nodes.
 */
static bool container_running(const char *pidfile) {
    struct stat st;

    if (!pidfile || !pidfile[0] || strcmp(pidfile, "none") == 0)
        return true;
    if (pidfile_alive(pidfile)) return true;
    return stat(PATH_CONTAINER_MOUNT, &st) == 0 && S_ISDIR(st.st_mode);
}

int main(int argc, char **argv) {
    const char *status_path   = "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.status";
    const char *pidfile       = "/data/adb/u2604-mali-host/gpufreq-boost.pid";
    const char *container_pidfile = PATH_CONTAINER_PIDFILE;
    const char *disable_flag1 = "/data/adb/u2604-mali-host/gpufreq-boost.disabled";
    const char *disable_flag2 = "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.disabled";
    const char *no1200_flag1  = "/data/adb/u2604-mali-host/gpufreq-boost.no-1200";
    const char *no1200_flag2  = "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.no-1200";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--status") == 0 && i + 1 < argc)
            status_path = argv[++i];
        else if (strcmp(argv[i], "--pidfile") == 0 && i + 1 < argc)
            pidfile = argv[++i];
        else if (strcmp(argv[i], "--container-pidfile") == 0 &&
                 i + 1 < argc)
            container_pidfile = argv[++i];
    }

    signal(SIGTERM, handle_sig);
    signal(SIGINT, handle_sig);
    /* SIGHUP must NOT stop the daemon. This process is launched detached by the
     * supervisor, but a session/cgroup hangup still delivers HUP to the whole
     * foreground process group; treating it as a stop signal is what made the
     * daemon disappear whenever its launching shell went away, leaving the
     * status file frozen at its last write. Only TERM/INT mean "stop". */
    signal(SIGHUP, SIG_IGN);

    if (pidfile && pidfile[0]) {
        FILE *pf = fopen(pidfile, "w");
        if (pf) {
            fprintf(pf, "%d\n", (int)getpid());
            fclose(pf);
        }
    }

    char gpu_temp_path[320], shell_temp_path[320];
    find_thermal_zone("gpu-ss-max", gpu_temp_path, sizeof(gpu_temp_path));
    find_thermal_zone("shell-thermal", shell_temp_path, sizeof(shell_temp_path));

    capture_stock_baselines();
    restore_stock();

    enum boost_state st = ST_IDLE;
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

    while (!g_stop) {
        uint64_t t = now_ms();
        long long util_raw = 0, cur_freq = 0, max_freq = g_stock_gpu_max;
        long long gpu_limit = g_stock_gpu_limit;
        long long ddr_cur = 0, l3_cur = 0;
        long long gpu_temp = 0, shell_temp = 0, bl = 1;

        bool bl_ok = read_ll(PATH_BACKLIGHT, &bl);
        bool screen_off = bl_ok && (bl == 0);
        bool container_up = container_running(container_pidfile);
        bool cap_960 = flag_exists(no1200_flag1, no1200_flag2);
        bool disabled = flag_exists(disable_flag1, disable_flag2);

        /*
         * Screen off or container stopped: release every boost override and
         * sleep 5 s.  No GPU/thermal sysfs sampling at 20-50 ms while there
         * is no consumer for the boost.
         */
        if (screen_off || !container_up) {
            enum boost_state prev = st;
            uint64_t status_interval = 5000ULL;

            st = disabled ? ST_DISABLED : ST_IDLE;
            apply_hw(DVFS_STOCK, 0, 0, false,
                     g_stock_ddr_min, g_stock_l3_min);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;

            read_ll(PATH_CUR_FREQ, &cur_freq);
            read_ll(PATH_MAX_FREQ, &max_freq);
            if (g_has_gpu_limit) read_ll(PATH_GPU_LIMIT, &gpu_limit);
            if (g_has_ddr) read_ll(PATH_DDR_CUR, &ddr_cur);
            if (g_has_l3) read_ll(PATH_L3_CUR, &l3_cur);
            read_ll(gpu_temp_path, &gpu_temp);
            read_ll(shell_temp_path, &shell_temp);

            if (st != prev || screen_off != prev_screen_off ||
                container_up != prev_container_up ||
                last_status_ms == 0 ||
                t - last_status_ms >= status_interval) {
                write_status(status_path, st, 0, 0, 0,
                             cur_freq, max_freq, gpu_limit,
                             ddr_cur, l3_cur, gpu_temp, shell_temp,
                             screen_off, cap_960,
                             boost_entries, high_entries,
                             thermal_throttles);
                last_status_ms = t;
                prev_screen_off = screen_off;
                prev_container_up = container_up;
            }
            sleep_ms(5000);
            continue;
        }
        prev_container_up = container_up;

        read_ll(PATH_UTIL, &util_raw);
        read_ll(PATH_CUR_FREQ, &cur_freq);
        read_ll(PATH_MAX_FREQ, &max_freq);
        if (g_has_gpu_limit) read_ll(PATH_GPU_LIMIT, &gpu_limit);
        if (st == ST_BOOST_HIGH) {
            if (g_has_gpu_limit) g_cur_glimit = gpu_limit;
            g_cur_gmax = max_freq;
        }
        if (g_has_ddr) read_ll(PATH_DDR_CUR, &ddr_cur);
        if (g_has_l3) read_ll(PATH_L3_CUR, &l3_cur);
        read_ll(gpu_temp_path, &gpu_temp);
        read_ll(shell_temp_path, &shell_temp);

        long long util = util_raw;
        if (util < 0) util = 0;
        if (util > 100) util = 100;

        long long freq_mhz = cur_freq / 1000000LL;
        long long demand_mhz = (freq_mhz * util) / 100LL;

        enum boost_state prev = st;

        if (disabled) {
            st = ST_DISABLED;
            apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;
        } else if (screen_off) {
            if (st != ST_THERMAL_COOLDOWN)
                st = ST_IDLE;
            apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;
        } else {
            if (st == ST_DISABLED) st = ST_IDLE;

            bool thermal_cutoff = (gpu_temp >= GPU_TEMP_CUTOFF_MC) ||
                                  (shell_temp >= SHELL_TEMP_CUTOFF_MC);
            bool thermal_ok_med = (gpu_temp < GPU_TEMP_MED_MAX_MC) &&
                                  (shell_temp < SHELL_TEMP_MED_MAX_MC);
            bool thermal_ok_high = (gpu_temp < GPU_TEMP_HIGH_MAX_MC) &&
                                   (shell_temp < SHELL_TEMP_HIGH_MAX_MC);
            bool thermal_recovered = (gpu_temp < GPU_TEMP_RECOVER_MC) &&
                                     (shell_temp < SHELL_TEMP_RECOVER_MC);

            if (thermal_cutoff && (st == ST_BOOST_MED || st == ST_BOOST_HIGH)) {
                st = ST_THERMAL_COOLDOWN;
                thermal_throttles++;
                apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                act_streak = med_streak = high_streak = 0;
                low_since_ms = 0;
                last_boost_exit_ms = t;
            } else {
                long long freq_med  = FREQ_BOOST_MED <= g_stock_gpu_max ? FREQ_BOOST_MED : g_stock_gpu_max;
                bool unlock_1200    = !cap_960 && g_has_gpu_limit;
                long long freq_high = unlock_1200 ? FREQ_BOOST_HIGH_1200 : g_stock_gpu_max;

                switch (st) {
                case ST_THERMAL_COOLDOWN:
                    apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                    if (thermal_recovered) st = ST_IDLE;
                    break;

                case ST_IDLE:
                    apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                    if (demand_mhz >= DEMAND_ACTIVE_ENTER_MHZ) {
                        act_streak++;
                    } else {
                        act_streak = 0;
                    }
                    if (act_streak >= 2) {
                        st = ST_ACTIVE_DVFS;
                        apply_hw(DVFS_FAST, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                        low_since_ms = 0;
                        med_streak = (demand_mhz >= DEMAND_MED_ENTER_MHZ) ? 1 : 0;
                    }
                    break;

                case ST_ACTIVE_DVFS:
                    apply_hw(DVFS_FAST, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                    if (demand_mhz >= DEMAND_MED_ENTER_MHZ && thermal_ok_med &&
                        (last_boost_exit_ms == 0 ||
                         t - last_boost_exit_ms >= BOOST_REENTRY_COOLDOWN_MS)) {
                        med_streak++;
                        low_since_ms = 0;
                        if (med_streak >= 3) {
                            st = ST_BOOST_MED;
                            boost_entries++;
                            apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                            high_streak = (demand_mhz >= DEMAND_HIGH_ENTER_MHZ) ? 1 : 0;
                        }
                    } else {
                        med_streak = 0;
                        if (demand_mhz < DEMAND_ACTIVE_EXIT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_ACTIVE_EXIT_MS) {
                                st = ST_IDLE;
                                apply_hw(DVFS_STOCK, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                                act_streak = 0;
                                low_since_ms = 0;
                            }
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;

                case ST_BOOST_MED:
                    apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                    if (demand_mhz >= DEMAND_HIGH_ENTER_MHZ && thermal_ok_high) {
                        high_streak++;
                        low_since_ms = 0;
                        if (high_streak >= 3) {
                            st = ST_BOOST_HIGH;
                            high_entries++;
                            apply_hw(DVFS_FAST, 1, freq_high, unlock_1200, DDR_BOOST_HIGH, L3_BOOST_HIGH);
                        }
                    } else {
                        high_streak = 0;
                        if (demand_mhz < DEMAND_MED_EXIT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_MED_EXIT_MS) {
                                st = ST_ACTIVE_DVFS;
                                apply_hw(DVFS_FAST, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                                med_streak = 0;
                                low_since_ms = 0;
                                last_boost_exit_ms = t;
                            }
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;

                case ST_BOOST_HIGH:
                    if (!thermal_ok_high) {
                        st = ST_BOOST_MED;
                        apply_hw(DVFS_FAST, 1, freq_med, false, DDR_BOOST_MED, L3_BOOST_MED);
                        low_since_ms = 0;
                    } else {
                        apply_hw(DVFS_FAST, 1, freq_high, unlock_1200, DDR_BOOST_HIGH, L3_BOOST_HIGH);
                        if (demand_mhz < DEMAND_HIGH_DOWN_ACT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_HIGH_EXIT_MS) {
                                st = ST_ACTIVE_DVFS;
                                apply_hw(DVFS_FAST, 0, 0, false, g_stock_ddr_min, g_stock_l3_min);
                                med_streak = high_streak = 0;
                                low_since_ms = 0;
                                last_boost_exit_ms = t;
                            }
                        } else if (demand_mhz < DEMAND_HIGH_DOWN_MED_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_HIGH_EXIT_MS) {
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

                case ST_DISABLED:
                    break;
                }
            }
        }

        uint64_t status_interval = (st == ST_IDLE || st == ST_DISABLED || screen_off)
                                 ? 5000ULL : 1000ULL;
        if (st != prev || screen_off != prev_screen_off ||
            last_status_ms == 0 || t - last_status_ms >= status_interval) {
            write_status(status_path, st, util_raw, util, demand_mhz,
                         cur_freq, max_freq, gpu_limit, ddr_cur, l3_cur,
                         gpu_temp, shell_temp, screen_off, cap_960,
                         boost_entries, high_entries, thermal_throttles);
            last_status_ms = t;
            prev_screen_off = screen_off;
        }

        int delay = screen_off ? 1000
                  : (st == ST_DISABLED) ? 500
                  : (st == ST_IDLE || st == ST_THERMAL_COOLDOWN) ? 250
                  : 120;
        sleep_ms(delay);
    }

    restore_stock();
    write_status(status_path, ST_IDLE, 0, 0, 0, 0, 0, g_stock_gpu_limit,
                 0, 0, 0, 0, false, false,
                 boost_entries, high_entries, thermal_throttles);
    return 0;
}
