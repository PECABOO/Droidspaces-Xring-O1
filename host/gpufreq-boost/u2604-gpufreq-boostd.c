/*
 * u2604-gpufreq-boostd.c (v2) — Frequency-weighted Lazy on-demand GPU DVFS
 * boost daemon for XRING O1 (Xiaomi Pad 7 Ultra / Mali-G925-Immortalis MC16).
 *
 * Key v2 fixes over v1:
 *  - Uses frequency-weighted demand:
 *      demand_mhz = (cur_freq / 1e6) * clamp(dynamic/util, 0, 100) / 100
 *    instead of raw dynamic/util. Eliminates the 208.9MHz <-> 806.4MHz
 *    ping-pong oscillation caused by light desktop loads hitting high % util
 *    at low clocks (and clamps occasional >100 kernel counter spikes).
 *  - Wide hysteresis bands + post-exit cooldown:
 *      IDLE -> ACTIVE_DVFS (dvfs_period=20, no freq lock): demand >= 250 MHz (2x)
 *      ACTIVE_DVFS -> IDLE (dvfs_period=100):              demand <  170 MHz (2.0s)
 *      ACTIVE_DVFS -> BOOST_MED (806.4 MHz):               demand >= 440 MHz (3x)
 *      BOOST_MED -> ACTIVE_DVFS:                           demand <  300 MHz (1.5s)
 *      BOOST_MED -> BOOST_HIGH (960 MHz, <= max_freq):     demand >= 650 MHz (3x)
 *      BOOST_HIGH -> BOOST_MED:                            demand <  500 MHz (1.2s)
 *      BOOST_HIGH -> ACTIVE_DVFS:                          demand <  280 MHz (1.2s)
 *  - Screen-off awareness via panel0-backlight/brightness: immediately drops to
 *    stock idle and sleeps 1000 ms when display is off.
 *  - Strict thermal guardrails (gpu-ss-max & shell-thermal) and clean restore
 *    on SIGTERM/SIGINT/SIGHUP or disable flag.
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
#define PATH_BACKLIGHT    "/sys/class/backlight/panel0-backlight/brightness"

#define FREQ_BOOST_MED    806400000LL
#define FREQ_BOOST_HIGH   960000000LL
#define DVFS_STOCK        100
#define DVFS_FAST         20

/* Frequency-weighted demand thresholds (MHz-equivalent) */
#define DEMAND_ACTIVE_ENTER_MHZ  250
#define DEMAND_ACTIVE_EXIT_MHZ   170
#define DEMAND_MED_ENTER_MHZ     400
#define DEMAND_MED_EXIT_MHZ      315
#define DEMAND_HIGH_ENTER_MHZ    640
#define DEMAND_HIGH_DOWN_MED_MHZ 500
#define DEMAND_HIGH_DOWN_ACT_MHZ 300

/* Hysteresis / holdoff timings (ms) */
#define HOLD_ACTIVE_EXIT_MS      1800ULL
#define HOLD_MED_EXIT_MS         1200ULL
#define HOLD_HIGH_EXIT_MS        1000ULL
#define BOOST_REENTRY_COOLDOWN_MS 1000ULL

/* Thermal thresholds (millidegrees C) */
#define GPU_TEMP_HIGH_MAX_MC     68000
#define GPU_TEMP_MED_MAX_MC      72000
#define GPU_TEMP_CUTOFF_MC       75000
#define GPU_TEMP_RECOVER_MC      64000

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

static long long g_cur_dvfs = -1;
static long long g_cur_uvalid = -1;
static long long g_cur_ufreq = -1;

static void apply_hw(long long dvfs_period, long long user_valid, long long user_freq) {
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
    if (g_cur_dvfs != dvfs_period) {
        write_ll(PATH_DVFS_PERIOD, dvfs_period);
        g_cur_dvfs = dvfs_period;
    }
}

static void restore_stock(void) {
    g_cur_uvalid = -1;
    g_cur_ufreq = -1;
    g_cur_dvfs = -1;
    apply_hw(DVFS_STOCK, 0, 0);
}

static void write_status(const char *status_path, enum boost_state st,
                         long long util_raw, long long util_clamped,
                         long long demand_mhz, long long cur_freq,
                         long long max_freq, long long gpu_temp,
                         long long shell_temp, bool screen_off,
                         uint64_t boost_entries, uint64_t thermal_throttles) {
    if (!status_path || !status_path[0]) return;
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp", status_path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp,
            "version=2.1\n"
            "state=%s\n"
            "screen_off=%d\n"
            "util_raw=%lld\n"
            "util=%lld\n"
            "demand_mhz=%lld\n"
            "cur_freq=%lld\n"
            "max_freq=%lld\n"
            "user_valid=%lld\n"
            "user_freq=%lld\n"
            "dvfs_period=%lld\n"
            "gpu_temp_mc=%lld\n"
            "shell_temp_mc=%lld\n"
            "boost_entries=%llu\n"
            "thermal_throttles=%llu\n"
            "pid=%d\n",
            state_name(st), screen_off ? 1 : 0,
            util_raw, util_clamped, demand_mhz,
            cur_freq, max_freq,
            g_cur_uvalid < 0 ? 0 : g_cur_uvalid,
            g_cur_ufreq < 0 ? 0 : g_cur_ufreq,
            g_cur_dvfs < 0 ? DVFS_STOCK : g_cur_dvfs,
            gpu_temp, shell_temp,
            (unsigned long long)boost_entries,
            (unsigned long long)thermal_throttles,
            (int)getpid());
    fclose(fp);
    chmod(tmp, 0644);
    rename(tmp, status_path);
}

static bool is_disabled(const char *flag1, const char *flag2) {
    if (flag1 && access(flag1, F_OK) == 0) return true;
    if (flag2 && access(flag2, F_OK) == 0) return true;
    return false;
}

int main(int argc, char **argv) {
    const char *status_path = "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.status";
    const char *pidfile = "/data/adb/u2604-mali-host/gpufreq-boost.pid";
    const char *disable_flag1 = "/data/adb/u2604-mali-host/gpufreq-boost.disabled";
    const char *disable_flag2 = "/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.disabled";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--status") == 0 && i + 1 < argc)
            status_path = argv[++i];
        else if (strcmp(argv[i], "--pidfile") == 0 && i + 1 < argc)
            pidfile = argv[++i];
    }

    signal(SIGTERM, handle_sig);
    signal(SIGINT, handle_sig);
    signal(SIGHUP, handle_sig);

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

    restore_stock();

    enum boost_state st = ST_IDLE;
    int act_streak = 0;
    int med_streak = 0;
    int high_streak = 0;
    uint64_t low_since_ms = 0;
    uint64_t last_boost_exit_ms = 0;
    uint64_t last_status_ms = 0;
    uint64_t boost_entries = 0;
    uint64_t thermal_throttles = 0;
    bool prev_screen_off = false;

    while (!g_stop) {
        uint64_t t = now_ms();
        long long util_raw = 0, cur_freq = 0, max_freq = FREQ_BOOST_HIGH;
        long long gpu_temp = 0, shell_temp = 0, bl = 1;

        bool bl_ok = read_ll(PATH_BACKLIGHT, &bl);
        bool screen_off = bl_ok && (bl == 0);

        read_ll(PATH_UTIL, &util_raw);
        read_ll(PATH_CUR_FREQ, &cur_freq);
        read_ll(PATH_MAX_FREQ, &max_freq);
        read_ll(gpu_temp_path, &gpu_temp);
        read_ll(shell_temp_path, &shell_temp);

        long long util = util_raw;
        if (util < 0) util = 0;
        if (util > 100) util = 100;

        long long freq_mhz = cur_freq / 1000000LL;
        long long demand_mhz = (freq_mhz * util) / 100LL;

        enum boost_state prev = st;

        if (is_disabled(disable_flag1, disable_flag2)) {
            st = ST_DISABLED;
            apply_hw(DVFS_STOCK, 0, 0);
            act_streak = med_streak = high_streak = 0;
            low_since_ms = 0;
        } else if (screen_off) {
            if (st != ST_THERMAL_COOLDOWN)
                st = ST_IDLE;
            apply_hw(DVFS_STOCK, 0, 0);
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
                apply_hw(DVFS_STOCK, 0, 0);
                act_streak = med_streak = high_streak = 0;
                low_since_ms = 0;
                last_boost_exit_ms = t;
            } else {
                long long freq_med = FREQ_BOOST_MED <= max_freq ? FREQ_BOOST_MED : max_freq;
                long long freq_high = FREQ_BOOST_HIGH <= max_freq ? FREQ_BOOST_HIGH : max_freq;

                switch (st) {
                case ST_THERMAL_COOLDOWN:
                    apply_hw(DVFS_STOCK, 0, 0);
                    if (thermal_recovered) st = ST_IDLE;
                    break;

                case ST_IDLE:
                    apply_hw(DVFS_STOCK, 0, 0);
                    if (demand_mhz >= DEMAND_ACTIVE_ENTER_MHZ) {
                        act_streak++;
                    } else {
                        act_streak = 0;
                    }
                    if (act_streak >= 2) {
                        st = ST_ACTIVE_DVFS;
                        apply_hw(DVFS_FAST, 0, 0);
                        low_since_ms = 0;
                        med_streak = (demand_mhz >= DEMAND_MED_ENTER_MHZ) ? 1 : 0;
                    }
                    break;

                case ST_ACTIVE_DVFS:
                    apply_hw(DVFS_FAST, 0, 0);
                    if (demand_mhz >= DEMAND_MED_ENTER_MHZ && thermal_ok_med &&
                        (last_boost_exit_ms == 0 ||
                         t - last_boost_exit_ms >= BOOST_REENTRY_COOLDOWN_MS)) {
                        med_streak++;
                        low_since_ms = 0;
                        if (med_streak >= 3) {
                            st = ST_BOOST_MED;
                            boost_entries++;
                            apply_hw(DVFS_FAST, 1, freq_med);
                            high_streak = (demand_mhz >= DEMAND_HIGH_ENTER_MHZ) ? 1 : 0;
                        }
                    } else {
                        med_streak = 0;
                        if (demand_mhz < DEMAND_ACTIVE_EXIT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_ACTIVE_EXIT_MS) {
                                st = ST_IDLE;
                                apply_hw(DVFS_STOCK, 0, 0);
                                act_streak = 0;
                                low_since_ms = 0;
                            }
                        } else {
                            low_since_ms = 0;
                        }
                    }
                    break;

                case ST_BOOST_MED:
                    apply_hw(DVFS_FAST, 1, freq_med);
                    if (demand_mhz >= DEMAND_HIGH_ENTER_MHZ && thermal_ok_high) {
                        high_streak++;
                        low_since_ms = 0;
                        if (high_streak >= 3) {
                            st = ST_BOOST_HIGH;
                            apply_hw(DVFS_FAST, 1, freq_high);
                        }
                    } else {
                        high_streak = 0;
                        if (demand_mhz < DEMAND_MED_EXIT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_MED_EXIT_MS) {
                                st = ST_ACTIVE_DVFS;
                                apply_hw(DVFS_FAST, 0, 0);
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
                        apply_hw(DVFS_FAST, 1, freq_med);
                        low_since_ms = 0;
                    } else {
                        apply_hw(DVFS_FAST, 1, freq_high);
                        if (demand_mhz < DEMAND_HIGH_DOWN_ACT_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_HIGH_EXIT_MS) {
                                st = ST_ACTIVE_DVFS;
                                apply_hw(DVFS_FAST, 0, 0);
                                med_streak = high_streak = 0;
                                low_since_ms = 0;
                                last_boost_exit_ms = t;
                            }
                        } else if (demand_mhz < DEMAND_HIGH_DOWN_MED_MHZ) {
                            if (low_since_ms == 0) low_since_ms = t;
                            else if (t - low_since_ms >= HOLD_HIGH_EXIT_MS) {
                                st = ST_BOOST_MED;
                                apply_hw(DVFS_FAST, 1, freq_med);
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
                         cur_freq, max_freq, gpu_temp, shell_temp, screen_off,
                         boost_entries, thermal_throttles);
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
    write_status(status_path, ST_IDLE, 0, 0, 0, 0, 0, 0, 0, false,
                 boost_entries, thermal_throttles);
    return 0;
}
