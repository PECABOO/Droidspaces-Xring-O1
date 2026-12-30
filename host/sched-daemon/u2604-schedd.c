// SPDX-License-Identifier: LicenseRef-MITNC-1.0
/*
 * u2604-schedd.c -- Zero-fork C Host Scheduler Daemon for XRING O1 (10-core).
 *
 * Dynamically discovers the SoC's CPU cluster layout from sysfs cpu_capacity,
 * scopes container processes fail-closed via root/namespace matching, and
 * enforces 4-tier scheduling + cluster isolation while Anland is visible on
 * a lit screen:
 *
 *   Tier 0 (RT_DESKTOP)    : gnome-shell, Xwayland, input bridges, vdecd,
 *                            pipewire/wireplumber/pipewire-pulse,
 *                            com.anland.consumer
 *                            -> top-app cpuset/cpuctl, nice -5 (-10 input),
 *                               Mali CSF priority for gnome-shell, non-eff
 *                               affinity mask (e.g. 2-9 on XRING O1).
 *   Tier 1 (INTERACTIVE)   : browsers/electron/wine/box64/steam/media/editors
 *                            -> top-app (or foreground when a heavy build is
 *                               active), nice 0.
 *   Tier 2 (BUILD_ISOLATE) : compilers/linkers/build tools/compressors/indexers
 *                            -> explicitly kept OUT of top-app (foreground
 *                               cpuset + background cpuctl), nice +10,
 *                               non-prime CPU affinity mask (e.g. 0-7 on
 *                               XRING O1 so prime cores 8-9 stay free).
 *   Tier 3 (REVERT)        : screen off, Anland true background (oom_score_adj
 *                            > 200 after grace), opt-out sentinel, or
 *                            SIGTERM/SIGINT -> cleanly restore every modified
 *                            PID's original cgroup, nice, affinity, and drop
 *                            Mali CSF priority.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_CPUS        64
#define MAX_TRACKED     1024
#define MAX_PATH_LEN    512
#define MAX_NAME_LEN    128
#define MAX_BUF_LEN     4096
#define MAX_ANLAND_PIDS 32

#define DEFAULT_INTERVAL_MS    1000
#define DEFAULT_GRACE_MS       3000
#define DEFAULT_OOM_VISIBLE    200
#define DEFAULT_NICE_INPUT     (-10)
#define DEFAULT_NICE_RT        (-5)
#define DEFAULT_NICE_INTERACT  0
#define DEFAULT_NICE_BUILD     10

#define DEFAULT_PROC_ROOT      "/proc"
#define DEFAULT_SYS_ROOT       "/sys"
#define DEFAULT_CPUSET_ROOT    "/dev/cpuset"
#define DEFAULT_CPUCTL_ROOT    "/dev/cpuctl"
#define DEFAULT_MALI_DIR       "/sys/class/misc/mali0/device"
#define DEFAULT_CTR_PIDFILE    "/data/local/Droidspaces/Pids/ubuntu2604.pid"
#define DEFAULT_NO_SENTINEL    "/data/adb/u2604-mali-host/no-topapp-sched"
#define DEFAULT_BUILD_CPUSET   "foreground"
#define DEFAULT_BUILD_CPUCTL   "background"

typedef enum {
    TIER_NONE = 0,
    TIER_RT_DESKTOP = 1,   /* Tier 0 */
    TIER_INTERACTIVE = 2,  /* Tier 1 */
    TIER_BUILD_ISOLATE = 3 /* Tier 2 */
} proc_tier_t;

typedef struct {
    int ncpu;
    unsigned long capacity[MAX_CPUS];
    unsigned long max_freq[MAX_CPUS];
    uint64_t all_mask;
    uint64_t eff_mask;
    uint64_t prime_mask;
    uint64_t rt_mask;
    uint64_t build_mask;
    bool has_capacity;
    int num_tiers;
    int num_clusters;
} cpu_topo_t;

typedef struct {
    const char *proc_root;
    const char *sys_root;
    const char *cpuset_root;
    const char *cpuctl_root;
    const char *mali_dir;
    const char *backlight_path;
    const char *ctr_pidfile;
    const char *ctr_root_override;
    const char *no_sentinel;
    const char *status_file;
    const char *action_log;
    const char *build_cpuset;
    const char *build_cpuctl;
    const char *rt_cpus_override;
    const char *build_cpus_override;
    pid_t anland_pid_override;
    int interval_ms;
    int grace_ms;
    bool once;
    bool dry_run;
    bool no_kernel_sched;
    bool verbose;
} cfg_t;

typedef struct {
    bool active;
    pid_t pid;
    uint64_t starttime;
    char comm[64];
    proc_tier_t tier;
    bool is_gnome_shell;
    bool is_anland;
    int orig_nice;
    bool has_orig_nice;
    uint64_t orig_affinity;
    bool has_orig_affinity;
    char orig_cpuset[MAX_NAME_LEN];
    char orig_cpuctl[MAX_NAME_LEN];
    char cur_cpuset[MAX_NAME_LEN];
    char cur_cpuctl[MAX_NAME_LEN];
    int cur_nice;
    uint64_t cur_affinity;
    bool seen_this_tick;
} tracked_proc_t;

typedef struct {
    bool has_root;
    dev_t root_dev;
    ino_t root_ino;
    char pid_ns[128];
    char mnt_ns[128];
} ctr_scope_t;

typedef struct {
    int tier0_count;
    int tier1_count;
    int tier2_count;
    int tracked_count;
    bool build_active;
    pid_t mali_gs_pid;
} tick_stats_t;

static volatile sig_atomic_t g_stop = 0;
static tracked_proc_t g_tracked[MAX_TRACKED];
static pid_t g_mali_gs_pid = 0;
static FILE *g_action_fp = NULL;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void log_msg(const cfg_t *cfg, const char *fmt, ...)
{
    if (!cfg->verbose)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[u2604-schedd] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static void action_record(const cfg_t *cfg, const char *fmt, ...)
{
    va_list ap;
    if (g_action_fp) {
        va_start(ap, fmt);
        vfprintf(g_action_fp, fmt, ap);
        fprintf(g_action_fp, "\n");
        va_end(ap);
        fflush(g_action_fp);
    }
    if (cfg->verbose) {
        va_start(ap, fmt);
        fprintf(stderr, "[action] ");
        vfprintf(stderr, fmt, ap);
        fprintf(stderr, "\n");
        va_end(ap);
    }
}

/* Safe bounded read with O_NOFOLLOW | O_CLOEXEC. Returns bytes read or -1. */
static ssize_t read_file_bounded(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || cap == 0)
        return -1;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t total = 0;
    while (total < cap - 1) {
        ssize_t n = read(fd, buf + total, cap - 1 - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    return (ssize_t)total;
}

static void trim_trailing_ws(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

/* Write a string to a sysfs/cgroup control node with O_NOFOLLOW. */
static bool write_node_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t len = strlen(val);
    ssize_t off = 0;
    while ((size_t)off < len) {
        ssize_t n = write(fd, val + off, len - (size_t)off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return false;
        }
        off += n;
    }
    int rc = close(fd);
    return rc == 0;
}

static bool write_node_pid(const char *path, pid_t pid)
{
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%ld\n", (long)pid);
    if (n <= 0 || (size_t)n >= sizeof(buf))
        return false;
    return write_node_str(path, buf);
}

static bool parse_long_strict(const char *s, long *out)
{
    if (!s || !*s)
        return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s)
        return false;
    while (*end && isspace((unsigned char)*end))
        end++;
    if (*end != '\0')
        return false;
    *out = v;
    return true;
}

/* Format a 64-bit CPU mask as compact Linux range list, e.g. "0-7" or "2-9". */
static void format_cpumask(uint64_t mask, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = '\0';
    size_t pos = 0;
    int i = 0;
    bool first = true;
    while (i < MAX_CPUS) {
        if (!((mask >> i) & 1ULL)) {
            i++;
            continue;
        }
        int start = i;
        while (i + 1 < MAX_CPUS && ((mask >> (i + 1)) & 1ULL))
            i++;
        int end = i;
        int n;
        if (start == end)
            n = snprintf(out + pos, cap - pos, "%s%d", first ? "" : ",", start);
        else
            n = snprintf(out + pos, cap - pos, "%s%d-%d", first ? "" : ",", start, end);
        if (n < 0 || (size_t)n >= cap - pos)
            break;
        pos += (size_t)n;
        first = false;
        i++;
    }
    if (pos == 0 && cap > 4)
        snprintf(out, cap, "none");
}

/* Parse Linux CPU list like "0-7", "2-9", "0,2-4" into a 64-bit mask. */
static bool parse_cpulist(const char *s, uint64_t *out)
{
    if (!s || !*s || !out)
        return false;
    uint64_t mask = 0;
    const char *p = s;
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ','))
            p++;
        if (!*p)
            break;
        char *end = NULL;
        errno = 0;
        long a = strtol(p, &end, 10);
        if (errno != 0 || end == p || a < 0 || a >= MAX_CPUS)
            return false;
        p = end;
        long b = a;
        if (*p == '-') {
            p++;
            errno = 0;
            b = strtol(p, &end, 10);
            if (errno != 0 || end == p || b < a || b >= MAX_CPUS)
                return false;
            p = end;
        }
        for (long c = a; c <= b; c++)
            mask |= (1ULL << c);
    }
    if (mask == 0)
        return false;
    *out = mask;
    return true;
}

/* Extract a comma-separated controller list match, e.g. "cpu" in "cpu,cpuacct". */
static bool ctrl_has_token(const char *ctrl_list, const char *tok)
{
    if (!ctrl_list || !tok || !*tok)
        return false;
    size_t tlen = strlen(tok);
    const char *p = ctrl_list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == tlen && strncmp(p, tok, tlen) == 0)
            return true;
        if (!comma)
            break;
        p = comma + 1;
    }
    return false;
}

/* Discover CPU topology dynamically from <sys_root>/devices/system/cpu. */
static void discover_topology(const cfg_t *cfg, cpu_topo_t *topo)
{
    memset(topo, 0, sizeof(*topo));
    char path[MAX_PATH_LEN];
    char buf[128];
    uint64_t seen_clusters[MAX_CPUS];
    int nclusters = 0;

    for (int c = 0; c < MAX_CPUS; c++) {
        snprintf(path, sizeof(path), "%s/devices/system/cpu/cpu%d", cfg->sys_root, c);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
        topo->all_mask |= (1ULL << c);
        if (c + 1 > topo->ncpu)
            topo->ncpu = c + 1;

        snprintf(path, sizeof(path), "%s/devices/system/cpu/cpu%d/cpu_capacity", cfg->sys_root, c);
        if (read_file_bounded(path, buf, sizeof(buf)) > 0) {
            trim_trailing_ws(buf);
            long v = 0;
            if (parse_long_strict(buf, &v) && v > 0) {
                topo->capacity[c] = (unsigned long)v;
                topo->has_capacity = true;
            }
        }

        snprintf(path, sizeof(path),
                 "%s/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",
                 cfg->sys_root, c);
        if (read_file_bounded(path, buf, sizeof(buf)) > 0) {
            trim_trailing_ws(buf);
            long v = 0;
            if (parse_long_strict(buf, &v) && v > 0)
                topo->max_freq[c] = (unsigned long)v;
        }

        snprintf(path, sizeof(path),
                 "%s/devices/system/cpu/cpu%d/cpufreq/related_cpus",
                 cfg->sys_root, c);
        if (read_file_bounded(path, buf, sizeof(buf)) > 0) {
            trim_trailing_ws(buf);
            uint64_t rel = 0;
            if (parse_cpulist(buf, &rel)) {
                bool found = false;
                for (int j = 0; j < nclusters; j++) {
                    if (seen_clusters[j] == rel) {
                        found = true;
                        break;
                    }
                }
                if (!found && nclusters < MAX_CPUS)
                    seen_clusters[nclusters++] = rel;
            }
        }
    }
    topo->num_clusters = nclusters;

    /* Propagate capacity/max_freq across cpufreq/related_cpus siblings if any
     * individual CPU sysfs node lacked its own capacity or max_freq file. */
    for (int j = 0; j < nclusters; j++) {
        uint64_t rel = seen_clusters[j];
        unsigned long best_cap = 0, best_freq = 0;
        for (int c = 0; c < MAX_CPUS; c++) {
            if (!((rel >> c) & 1ULL))
                continue;
            if (topo->capacity[c] > best_cap)
                best_cap = topo->capacity[c];
            if (topo->max_freq[c] > best_freq)
                best_freq = topo->max_freq[c];
        }
        for (int c = 0; c < MAX_CPUS; c++) {
            if (!((rel >> c) & 1ULL))
                continue;
            if (topo->capacity[c] == 0 && best_cap > 0)
                topo->capacity[c] = best_cap;
            if (topo->max_freq[c] == 0 && best_freq > 0)
                topo->max_freq[c] = best_freq;
        }
    }

    if (topo->all_mask == 0) {
        /* Safe fallback if sysfs is unavailable. */
        topo->ncpu = 1;
        topo->all_mask = 1ULL;
        topo->rt_mask = 1ULL;
        topo->build_mask = 1ULL;
        return;
    }

    /* Count distinct capacity levels and identify min (efficiency) & max (prime). */
    unsigned long min_cap = ULONG_MAX;
    unsigned long max_cap = 0;
    unsigned long levels[MAX_CPUS];
    int nlevels = 0;

    for (int c = 0; c < MAX_CPUS; c++) {
        if (!((topo->all_mask >> c) & 1ULL))
            continue;
        unsigned long cap = topo->has_capacity ? topo->capacity[c] : topo->max_freq[c];
        if (cap == 0)
            continue;
        if (cap < min_cap)
            min_cap = cap;
        if (cap > max_cap)
            max_cap = cap;
        bool seen = false;
        for (int j = 0; j < nlevels; j++) {
            if (levels[j] == cap) {
                seen = true;
                break;
            }
        }
        if (!seen && nlevels < MAX_CPUS)
            levels[nlevels++] = cap;
    }

    topo->num_tiers = nlevels;
    if (nlevels >= 2 && max_cap > min_cap) {
        for (int c = 0; c < MAX_CPUS; c++) {
            if (!((topo->all_mask >> c) & 1ULL))
                continue;
            unsigned long cap = topo->has_capacity ? topo->capacity[c] : topo->max_freq[c];
            if (cap == max_cap)
                topo->prime_mask |= (1ULL << c);
            if (nlevels >= 3 && cap == min_cap)
                topo->eff_mask |= (1ULL << c);
        }
    }

    /* Default XRING O1 masks:
     *   rt_mask    : exclude efficiency cores (e.g. 2-9, matching Android top-app)
     *   build_mask : exclude prime cores (e.g. 0-7, protecting prime 8-9)
     */
    topo->rt_mask = (topo->all_mask & ~topo->eff_mask);
    if (topo->rt_mask == 0)
        topo->rt_mask = topo->all_mask;

    topo->build_mask = (topo->all_mask & ~topo->prime_mask);
    if (topo->build_mask == 0)
        topo->build_mask = topo->all_mask;

    if (cfg->rt_cpus_override) {
        uint64_t m = 0;
        if (parse_cpulist(cfg->rt_cpus_override, &m))
            topo->rt_mask = m;
    }
    if (cfg->build_cpus_override) {
        uint64_t m = 0;
        if (parse_cpulist(cfg->build_cpus_override, &m))
            topo->build_mask = m;
    }
}

/* Read panel brightness: 0 => screen off, >0 or unreadable => screen on. */
static bool read_screen_on(const cfg_t *cfg)
{
    char path[MAX_PATH_LEN];
    if (cfg->backlight_path)
        snprintf(path, sizeof(path), "%s", cfg->backlight_path);
    else
        snprintf(path, sizeof(path), "%s/class/backlight/panel0-backlight/brightness", cfg->sys_root);

    char buf[64];
    if (read_file_bounded(path, buf, sizeof(buf)) <= 0)
        return true; /* fail-safe: assume screen on */
    trim_trailing_ws(buf);
    long v = 0;
    if (!parse_long_strict(buf, &v))
        return true;
    return v > 0;
}

static bool read_oom_score_adj(const cfg_t *cfg, pid_t pid, long *out)
{
    char path[MAX_PATH_LEN];
    char buf[64];
    snprintf(path, sizeof(path), "%s/%ld/oom_score_adj", cfg->proc_root, (long)pid);
    if (read_file_bounded(path, buf, sizeof(buf)) <= 0)
        return false;
    trim_trailing_ws(buf);
    return parse_long_strict(buf, out);
}

static bool read_comm(const cfg_t *cfg, pid_t pid, char *out, size_t cap)
{
    char path[MAX_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%ld/comm", cfg->proc_root, (long)pid);
    if (read_file_bounded(path, out, cap) <= 0)
        return false;
    trim_trailing_ws(out);
    return out[0] != '\0';
}

/* Read cmdline, converting NUL separators to spaces for matching. */
static bool read_cmdline(const cfg_t *cfg, pid_t pid, char *out, size_t cap)
{
    char path[MAX_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%ld/cmdline", cfg->proc_root, (long)pid);
    ssize_t n = read_file_bounded(path, out, cap);
    if (n <= 0)
        return false;
    for (ssize_t i = 0; i < n; i++) {
        if (out[i] == '\0')
            out[i] = ' ';
    }
    trim_trailing_ws(out);
    return out[0] != '\0';
}

/* Parse nice (field 19) and starttime (field 22) from /proc/<pid>/stat. */
static bool read_stat_fields(const cfg_t *cfg, pid_t pid, int *nice_out, uint64_t *start_out)
{
    char path[MAX_PATH_LEN];
    char buf[1024];
    snprintf(path, sizeof(path), "%s/%ld/stat", cfg->proc_root, (long)pid);
    if (read_file_bounded(path, buf, sizeof(buf)) <= 0)
        return false;

    /* comm is inside the last ')' so spaces in comm cannot break parsing. */
    char *rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ')
        return false;
    char *p = rp + 2;
    /* field 3 is state; we want field 19 (nice) and field 22 (starttime). */
    int field = 3;
    bool got_nice = false, got_start = false;
    while (*p && field <= 22) {
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        char *tok = p;
        while (*p && *p != ' ' && *p != '\n')
            p++;
        if (*p)
            *p++ = '\0';
        if (field == 19 && nice_out) {
            long v = 0;
            if (parse_long_strict(tok, &v)) {
                *nice_out = (int)v;
                got_nice = true;
            }
        } else if (field == 22 && start_out) {
            char *end = NULL;
            errno = 0;
            unsigned long long st = strtoull(tok, &end, 10);
            if (errno == 0 && end != tok) {
                *start_out = (uint64_t)st;
                got_start = true;
            }
        }
        field++;
    }
    if (nice_out && !got_nice)
        return false;
    if (start_out && !got_start)
        return false;
    return true;
}

/* Extract original cgroup relative paths (empty string => root cgroup). */
static void read_cgroup_paths(const cfg_t *cfg, pid_t pid,
                              char *cpuset_out, size_t cpuset_cap,
                              char *cpuctl_out, size_t cpuctl_cap)
{
    if (cpuset_cap > 0)
        cpuset_out[0] = '\0';
    if (cpuctl_cap > 0)
        cpuctl_out[0] = '\0';

    char path[MAX_PATH_LEN];
    char buf[MAX_BUF_LEN];
    snprintf(path, sizeof(path), "%s/%ld/cgroup", cfg->proc_root, (long)pid);
    if (read_file_bounded(path, buf, sizeof(buf)) <= 0)
        return;

    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl++ = '\0';
        char *c1 = strchr(line, ':');
        if (c1) {
            char *c2 = strchr(c1 + 1, ':');
            if (c2) {
                *c2 = '\0';
                const char *ctrl = c1 + 1;
                const char *cg = c2 + 1;
                /* Strip leading slash(es). */
                while (*cg == '/')
                    cg++;
                if (ctrl_has_token(ctrl, "cpuset") && cpuset_cap > 0)
                    snprintf(cpuset_out, cpuset_cap, "%s", cg);
                else if ((ctrl_has_token(ctrl, "cpu") || ctrl_has_token(ctrl, "cpuctl")) && cpuctl_cap > 0)
                    snprintf(cpuctl_out, cpuctl_cap, "%s", cg);
            }
        }
        line = nl;
    }
}

static bool has_prefix(const char *s, const char *pfx)
{
    return strncmp(s, pfx, strlen(pfx)) == 0;
}

static const char *cmd_basename(const char *cmdline, char *buf, size_t cap)
{
    if (!cmdline || !*cmdline)
        return "";
    size_t i = 0;
    while (cmdline[i] && cmdline[i] != ' ' && i < cap - 1) {
        buf[i] = cmdline[i];
        i++;
    }
    buf[i] = '\0';
    char *slash = strrchr(buf, '/');
    return slash ? slash + 1 : buf;
}

static bool is_anland_cmdline(const char *cmdline)
{
    if (!cmdline || !*cmdline)
        return false;
    char base[MAX_NAME_LEN];
    const char *b = cmd_basename(cmdline, base, sizeof(base));
    return strcmp(b, "com.anland.consumer") == 0 ||
           has_prefix(b, "com.anland.consumer:");
}

static void resolve_ctr_scope(const cfg_t *cfg, ctr_scope_t *scope)
{
    memset(scope, 0, sizeof(*scope));
    struct stat host_root_st;
    bool have_host_root = (stat("/", &host_root_st) == 0);

    if (cfg->ctr_root_override && cfg->ctr_root_override[0]) {
        struct stat st;
        if (stat(cfg->ctr_root_override, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (!have_host_root || st.st_dev != host_root_st.st_dev ||
                st.st_ino != host_root_st.st_ino) {
                scope->has_root = true;
                scope->root_dev = st.st_dev;
                scope->root_ino = st.st_ino;
            }
        }
        return;
    }

    char buf[64];
    if (read_file_bounded(cfg->ctr_pidfile, buf, sizeof(buf)) <= 0)
        return;
    trim_trailing_ws(buf);
    long ctr_pid = 0;
    if (!parse_long_strict(buf, &ctr_pid) || ctr_pid <= 0)
        return;

    char path[MAX_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%ld/root", cfg->proc_root, ctr_pid);
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (!have_host_root || st.st_dev != host_root_st.st_dev ||
            st.st_ino != host_root_st.st_ino) {
            scope->has_root = true;
            scope->root_dev = st.st_dev;
            scope->root_ino = st.st_ino;
        }
    }

    char self_ns[128];
    snprintf(path, sizeof(path), "%s/%ld/ns/pid", cfg->proc_root, ctr_pid);
    ssize_t n = readlink(path, scope->pid_ns, sizeof(scope->pid_ns) - 1);
    if (n > 0) {
        scope->pid_ns[n] = '\0';
        char self_path[MAX_PATH_LEN];
        snprintf(self_path, sizeof(self_path), "%s/self/ns/pid", cfg->proc_root);
        ssize_t sn = readlink(self_path, self_ns, sizeof(self_ns) - 1);
        if (sn > 0) {
            self_ns[sn] = '\0';
            if (strcmp(scope->pid_ns, self_ns) == 0)
                scope->pid_ns[0] = '\0';
        }
    }

    snprintf(path, sizeof(path), "%s/%ld/ns/mnt", cfg->proc_root, ctr_pid);
    n = readlink(path, scope->mnt_ns, sizeof(scope->mnt_ns) - 1);
    if (n > 0) {
        scope->mnt_ns[n] = '\0';
        char self_path[MAX_PATH_LEN];
        snprintf(self_path, sizeof(self_path), "%s/self/ns/mnt", cfg->proc_root);
        ssize_t sn = readlink(self_path, self_ns, sizeof(self_ns) - 1);
        if (sn > 0) {
            self_ns[sn] = '\0';
            if (strcmp(scope->mnt_ns, self_ns) == 0)
                scope->mnt_ns[0] = '\0';
        }
    }
}

static bool pid_in_ctr_scope(const cfg_t *cfg, const ctr_scope_t *scope, pid_t pid)
{
    char path[MAX_PATH_LEN];
    if (scope->has_root) {
        snprintf(path, sizeof(path), "%s/%ld/root", cfg->proc_root, (long)pid);
        struct stat st;
        if (stat(path, &st) == 0 && st.st_dev == scope->root_dev &&
            st.st_ino == scope->root_ino)
            return true;
        return false;
    }
    if (scope->pid_ns[0]) {
        char ns[128];
        snprintf(path, sizeof(path), "%s/%ld/ns/pid", cfg->proc_root, (long)pid);
        ssize_t n = readlink(path, ns, sizeof(ns) - 1);
        if (n > 0) {
            ns[n] = '\0';
            if (strcmp(ns, scope->pid_ns) == 0)
                return true;
        }
    }
    if (scope->mnt_ns[0]) {
        char ns[128];
        snprintf(path, sizeof(path), "%s/%ld/ns/mnt", cfg->proc_root, (long)pid);
        ssize_t n = readlink(path, ns, sizeof(ns) - 1);
        if (n > 0) {
            ns[n] = '\0';
            if (strcmp(ns, scope->mnt_ns) == 0)
                return true;
        }
    }
    return false;
}

/* Classify a process name (comm or cmdline basename) into our 4 tiers. */
static proc_tier_t classify_name(const char *name, const char *cmdline,
                                 bool *is_input, bool *is_gs)
{
    if (is_input)
        *is_input = false;
    if (is_gs)
        *is_gs = false;

    const char *n = name ? name : "";

    /* Tier 0: Real-Time Display / Input / Audio / Video */
    if (strcmp(n, "u2604-kbd-bridg") == 0 || has_prefix(n, "u2604-kbd-bridge") ||
        has_prefix(n, "u2604-touchpad-")) {
        if (is_input)
            *is_input = true;
        return TIER_RT_DESKTOP;
    }
    if (strcmp(n, "gnome-shell") == 0) {
        if (is_gs)
            *is_gs = true;
        return TIER_RT_DESKTOP;
    }
    if (strcmp(n, "Xwayland") == 0 ||
        strcmp(n, "u2604-vdecd") == 0 ||
        strcmp(n, "pipewire") == 0 ||
        strcmp(n, "wireplumber") == 0 ||
        strcmp(n, "pipewire-pulse") == 0) {
        return TIER_RT_DESKTOP;
    }

    /* Tier 2: Heavy Background Builds / Compilers / Compressors / Indexers */
    if (strcmp(n, "ninja") == 0 ||
        strcmp(n, "make") == 0 ||
        strcmp(n, "cc1") == 0 ||
        strcmp(n, "cc1plus") == 0 ||
        strcmp(n, "clang") == 0 ||
        strcmp(n, "clang++") == 0 ||
        strcmp(n, "rustc") == 0 ||
        strcmp(n, "ld") == 0 ||
        strcmp(n, "lld") == 0 ||
        strcmp(n, "mold") == 0 ||
        strcmp(n, "cargo") == 0 ||
        strcmp(n, "gcc") == 0 ||
        strcmp(n, "g++") == 0 ||
        strcmp(n, "xz") == 0 ||
        strcmp(n, "zstd") == 0 ||
        strcmp(n, "tar") == 0 ||
        strcmp(n, "dpkg") == 0 ||
        strcmp(n, "apt-get") == 0 ||
        strcmp(n, "localsearch-3") == 0 ||
        has_prefix(n, "tracker-miner")) {
        return TIER_BUILD_ISOLATE;
    }

    /* Tier 1: Interactive Foreground Apps */
    if (has_prefix(n, "chromium") ||
        has_prefix(n, "chrome") ||
        has_prefix(n, "electron") ||
        has_prefix(n, "bilibili") ||
        strcmp(n, "code") == 0 ||
        has_prefix(n, "wine") ||
        has_prefix(n, "box64") ||
        has_prefix(n, "steam") ||
        strcmp(n, "mpv") == 0 ||
        has_prefix(n, "obs") ||
        strcmp(n, "niri") == 0 ||
        has_prefix(n, "firefox") ||
        strcmp(n, "vlc") == 0 ||
        strcmp(n, "obsidian") == 0 ||
        strcmp(n, "blender") == 0 ||
        strcmp(n, "gimp") == 0 ||
        strcmp(n, "kdenlive") == 0 ||
        strcmp(n, "qq") == 0 ||
        strcmp(n, "wechat") == 0 ||
        strcmp(n, "antigravity") == 0 ||
        strcmp(n, "codex") == 0) {
        return TIER_INTERACTIVE;
    }

    /* Fallback on full cmdline for truncated comm strings. */
    if (cmdline && cmdline[0]) {
        if (strstr(cmdline, "u2604-kbd-bridge") || strstr(cmdline, "u2604-touchpad-bridge")) {
            if (is_input)
                *is_input = true;
            return TIER_RT_DESKTOP;
        }
        if (strstr(cmdline, "gnome-shell")) {
            if (is_gs)
                *is_gs = true;
            return TIER_RT_DESKTOP;
        }
        if (strstr(cmdline, "u2604-vdecd"))
            return TIER_RT_DESKTOP;
    }

    return TIER_NONE;
}

static tracked_proc_t *find_tracked(pid_t pid)
{
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (g_tracked[i].active && g_tracked[i].pid == pid)
            return &g_tracked[i];
    }
    return NULL;
}

static tracked_proc_t *alloc_tracked(pid_t pid)
{
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (!g_tracked[i].active) {
            memset(&g_tracked[i], 0, sizeof(g_tracked[i]));
            g_tracked[i].active = true;
            g_tracked[i].pid = pid;
            return &g_tracked[i];
        }
    }
    return NULL;
}

static void build_cgroup_file(const char *root, const char *sub, char *out, size_t cap)
{
    if (sub && sub[0])
        snprintf(out, cap, "%s/%s/cgroup.procs", root, sub);
    else
        snprintf(out, cap, "%s/cgroup.procs", root);
}

static void apply_nice(const cfg_t *cfg, pid_t pid, int target_nice, const char *reason)
{
    if (cfg->dry_run || cfg->no_kernel_sched) {
        action_record(cfg, "nice pid=%ld target=%d (%s%s)", (long)pid, target_nice,
                      cfg->dry_run ? "dry-run," : "no-kernel,", reason);
        return;
    }
    if (setpriority(PRIO_PROCESS, (id_t)pid, target_nice) != 0) {
        log_msg(cfg, "setpriority(pid=%ld, %d) failed: %s", (long)pid, target_nice, strerror(errno));
    } else {
        action_record(cfg, "nice pid=%ld target=%d (%s)", (long)pid, target_nice, reason);
    }
}

static bool is_host_tier0_daemon(const char *comm, const char *cmdline)
{
    if (comm && strcmp(comm, "u2604-vdecd") == 0)
        return true;
    if (cmdline && cmdline[0]) {
        char base[MAX_NAME_LEN];
        const char *b = cmd_basename(cmdline, base, sizeof(base));
        if (strcmp(b, "u2604-vdecd") == 0)
            return true;
    }
    return false;
}

static void apply_affinity(const cfg_t *cfg, pid_t pid, uint64_t mask, const char *reason)
{
    char mask_str[64];
    format_cpumask(mask, mask_str, sizeof(mask_str));

    if (cfg->dry_run || cfg->no_kernel_sched) {
        action_record(cfg, "affinity pid=%ld cpus=%s (%s%s)", (long)pid, mask_str,
                      cfg->dry_run ? "dry-run," : "no-kernel,", reason);
        return;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < MAX_CPUS; c++) {
        if ((mask >> c) & 1ULL)
            CPU_SET(c, &set);
    }

    /* Apply to every thread in /proc/<pid>/task so multi-threaded Tier 2
     * builders and Tier 0 renderers move all workers, not just TGID. */
    char task_dir[MAX_PATH_LEN];
    snprintf(task_dir, sizeof(task_dir), "%s/%ld/task", cfg->proc_root, (long)pid);
    DIR *td = opendir(task_dir);
    int ok_count = 0;
    int fail_count = 0;
    if (td) {
        struct dirent *tde;
        while ((tde = readdir(td)) != NULL) {
            if (!isdigit((unsigned char)tde->d_name[0]))
                continue;
            long ltid = 0;
            if (!parse_long_strict(tde->d_name, &ltid) || ltid <= 0)
                continue;
            if (sched_setaffinity((pid_t)ltid, sizeof(set), &set) == 0)
                ok_count++;
            else
                fail_count++;
        }
        closedir(td);
    }
    if (ok_count == 0 && fail_count == 0) {
        if (sched_setaffinity(pid, sizeof(set), &set) == 0)
            ok_count = 1;
        else
            fail_count = 1;
    }
    if (ok_count > 0) {
        action_record(cfg, "affinity pid=%ld cpus=%s threads=%d (%s)",
                      (long)pid, mask_str, ok_count, reason);
    } else {
        log_msg(cfg, "sched_setaffinity(pid=%ld, %s) failed on %d thread(s): %s",
                (long)pid, mask_str, fail_count, strerror(errno));
    }
}

static void apply_cgroup(const cfg_t *cfg, const char *root, const char *sub,
                         const char *kind, pid_t pid, const char *reason)
{
    char path[MAX_PATH_LEN];
    build_cgroup_file(root, sub, path, sizeof(path));
    if (cfg->dry_run) {
        action_record(cfg, "%s pid=%ld -> %s (dry-run,%s)",
                      kind, (long)pid, sub[0] ? sub : "/", reason);
        return;
    }
    if (write_node_pid(path, pid)) {
        action_record(cfg, "%s pid=%ld -> %s (%s)",
                      kind, (long)pid, sub[0] ? sub : "/", reason);
    } else {
        log_msg(cfg, "write %s pid=%ld failed: %s", path, (long)pid, strerror(errno));
    }
}

static void mali_set_prio(const cfg_t *cfg, pid_t pid, bool add, const char *reason)
{
    char path[MAX_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%s", cfg->mali_dir,
             add ? "add_prioritized_process" : "remove_prioritized_process");
    if (cfg->dry_run) {
        action_record(cfg, "mali_%s pid=%ld (dry-run,%s)", add ? "add" : "remove", (long)pid, reason);
        return;
    }
    if (write_node_pid(path, pid)) {
        action_record(cfg, "mali_%s pid=%ld (%s)", add ? "add" : "remove", (long)pid, reason);
    } else {
        log_msg(cfg, "mali write %s pid=%ld failed: %s", path, (long)pid, strerror(errno));
    }
}

static uint64_t get_pid_affinity_mask(pid_t pid, bool *ok)
{
    *ok = false;
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(pid, sizeof(set), &set) != 0)
        return 0;
    uint64_t mask = 0;
    for (int c = 0; c < MAX_CPUS; c++) {
        if (CPU_ISSET(c, &set))
            mask |= (1ULL << c);
    }
    *ok = (mask != 0);
    return mask;
}

static bool pid_still_same(const cfg_t *cfg, const tracked_proc_t *tp)
{
    char path[MAX_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%ld", cfg->proc_root, (long)tp->pid);
    struct stat st;
    if (stat(path, &st) != 0)
        return false;
    if (tp->starttime > 0) {
        uint64_t cur_start = 0;
        if (read_stat_fields(cfg, tp->pid, NULL, &cur_start) && cur_start != tp->starttime)
            return false;
    }
    if (tp->comm[0]) {
        char cur_comm[64];
        if (read_comm(cfg, tp->pid, cur_comm, sizeof(cur_comm)) &&
            strcmp(cur_comm, tp->comm) != 0)
            return false;
    }
    return true;
}

static void revert_entry(const cfg_t *cfg, tracked_proc_t *tp, const char *reason)
{
    if (!tp->active)
        return;

    bool alive = pid_still_same(cfg, tp);
    if (alive) {
        apply_cgroup(cfg, cfg->cpuset_root, tp->orig_cpuset, "cpuset", tp->pid, reason);
        apply_cgroup(cfg, cfg->cpuctl_root, tp->orig_cpuctl, "cpuctl", tp->pid, reason);
        if (tp->has_orig_nice)
            apply_nice(cfg, tp->pid, tp->orig_nice, reason);
        if (tp->has_orig_affinity)
            apply_affinity(cfg, tp->pid, tp->orig_affinity, reason);
    }
    if (tp->is_gnome_shell && g_mali_gs_pid == tp->pid) {
        mali_set_prio(cfg, tp->pid, false, reason);
        g_mali_gs_pid = 0;
    }
    tp->active = false;
}

static void revert_all(const cfg_t *cfg, const char *reason)
{
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (g_tracked[i].active)
            revert_entry(cfg, &g_tracked[i], reason);
    }
    if (g_mali_gs_pid > 0) {
        mali_set_prio(cfg, g_mali_gs_pid, false, reason);
        g_mali_gs_pid = 0;
    }
}

static void apply_entry(const cfg_t *cfg, const cpu_topo_t *topo,
                        pid_t pid, const char *comm, proc_tier_t tier,
                        bool is_input, bool is_gs, bool is_anland,
                        bool build_active, const char *reason)
{
    tracked_proc_t *tp = find_tracked(pid);
    if (tp && !pid_still_same(cfg, tp)) {
        if (tp->is_gnome_shell && g_mali_gs_pid == tp->pid) {
            mali_set_prio(cfg, tp->pid, false, "pid_reused");
            g_mali_gs_pid = 0;
        }
        tp->active = false;
        tp = NULL;
    }
    bool is_new = (tp == NULL);
    if (is_new) {
        tp = alloc_tracked(pid);
        if (!tp) {
            log_msg(cfg, "tracking table full; skipping pid %ld", (long)pid);
            return;
        }
        snprintf(tp->comm, sizeof(tp->comm), "%s", comm ? comm : "");
        read_cgroup_paths(cfg, pid,
                          tp->orig_cpuset, sizeof(tp->orig_cpuset),
                          tp->orig_cpuctl, sizeof(tp->orig_cpuctl));
        int stat_nice = 0;
        uint64_t stat_start = 0;
        if (read_stat_fields(cfg, pid, &stat_nice, &stat_start)) {
            tp->orig_nice = stat_nice;
            tp->has_orig_nice = true;
            tp->starttime = stat_start;
        } else if (!cfg->no_kernel_sched && !cfg->dry_run) {
            errno = 0;
            int pr = getpriority(PRIO_PROCESS, (id_t)pid);
            if (errno == 0) {
                tp->orig_nice = pr;
                tp->has_orig_nice = true;
            }
        }
        if (!cfg->no_kernel_sched && !cfg->dry_run) {
            tp->orig_affinity = get_pid_affinity_mask(pid, &tp->has_orig_affinity);
        } else {
            tp->orig_affinity = topo->all_mask;
            tp->has_orig_affinity = true;
        }
        tp->cur_cpuset[0] = '\0';
        tp->cur_cpuctl[0] = '\0';
        tp->cur_nice = INT_MIN;
        tp->cur_affinity = 0;
    }

    tp->seen_this_tick = true;
    tp->tier = tier;
    tp->is_gnome_shell = is_gs;
    tp->is_anland = is_anland;

    const char *want_cpuset = "";
    const char *want_cpuctl = "";
    int want_nice = DEFAULT_NICE_INTERACT;
    uint64_t want_aff = topo->all_mask;

    switch (tier) {
    case TIER_RT_DESKTOP:
        want_cpuset = "top-app";
        want_cpuctl = "top-app";
        want_nice = is_input ? DEFAULT_NICE_INPUT : DEFAULT_NICE_RT;
        want_aff = topo->rt_mask;
        break;
    case TIER_INTERACTIVE:
        want_cpuset = build_active ? "foreground" : "top-app";
        want_cpuctl = build_active ? "foreground" : "top-app";
        want_nice = DEFAULT_NICE_INTERACT;
        want_aff = topo->all_mask;
        break;
    case TIER_BUILD_ISOLATE:
        want_cpuset = cfg->build_cpuset;
        want_cpuctl = cfg->build_cpuctl;
        want_nice = DEFAULT_NICE_BUILD;
        want_aff = topo->build_mask;
        break;
    default:
        return;
    }

    if (is_new || strcmp(tp->cur_cpuset, want_cpuset) != 0) {
        apply_cgroup(cfg, cfg->cpuset_root, want_cpuset, "cpuset", pid, reason);
        snprintf(tp->cur_cpuset, sizeof(tp->cur_cpuset), "%s", want_cpuset);
    }
    if (is_new || strcmp(tp->cur_cpuctl, want_cpuctl) != 0) {
        apply_cgroup(cfg, cfg->cpuctl_root, want_cpuctl, "cpuctl", pid, reason);
        snprintf(tp->cur_cpuctl, sizeof(tp->cur_cpuctl), "%s", want_cpuctl);
    }
    if (is_new || tp->cur_nice != want_nice) {
        apply_nice(cfg, pid, want_nice, reason);
        tp->cur_nice = want_nice;
    }
    if (is_new || tp->cur_affinity != want_aff) {
        apply_affinity(cfg, pid, want_aff, reason);
        tp->cur_affinity = want_aff;
    }
    if (is_gs && g_mali_gs_pid != pid) {
        if (g_mali_gs_pid > 0)
            mali_set_prio(cfg, g_mali_gs_pid, false, "gs_replaced");
        mali_set_prio(cfg, pid, true, reason);
        g_mali_gs_pid = pid;
    }
}

typedef struct {
    pid_t pid;
    char comm[64];
    proc_tier_t tier;
    bool is_input;
    bool is_gs;
    bool is_anland;
} candidate_t;

static void write_status_file(const cfg_t *cfg, const cpu_topo_t *topo,
                              bool active, const char *reason,
                              bool screen_on, bool anland_fg, bool anland_vis,
                              const tick_stats_t *st, uint64_t now_ms)
{
    if (!cfg->status_file || !cfg->status_file[0])
        return;

    char tmp[MAX_PATH_LEN];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", cfg->status_file, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return;

    char prime_s[64], eff_s[64], rt_s[64], build_s[64];
    format_cpumask(topo->prime_mask, prime_s, sizeof(prime_s));
    format_cpumask(topo->eff_mask, eff_s, sizeof(eff_s));
    format_cpumask(topo->rt_mask, rt_s, sizeof(rt_s));
    format_cpumask(topo->build_mask, build_s, sizeof(build_s));

    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
                     "version=1\n"
                     "state=%s\n"
                     "reason=%s\n"
                     "screen=%s\n"
                     "anland_fg=%d\n"
                     "anland_visible=%d\n"
                     "build_active=%d\n"
                     "ncpu=%d\n"
                     "num_clusters=%d\n"
                     "prime_cpus=%s\n"
                     "eff_cpus=%s\n"
                     "rt_cpus=%s\n"
                     "build_cpus=%s\n"
                     "tier0_count=%d\n"
                     "tier1_count=%d\n"
                     "tier2_count=%d\n"
                     "tracked_count=%d\n"
                     "mali_gs_pid=%ld\n"
                     "pid=%ld\n"
                     "ts_ms=%llu\n",
                     active ? "active" : "inactive",
                     reason ? reason : "unknown",
                     screen_on ? "on" : "off",
                     anland_fg ? 1 : 0,
                     anland_vis ? 1 : 0,
                     st->build_active ? 1 : 0,
                     topo->ncpu,
                     topo->num_clusters,
                     prime_s, eff_s, rt_s, build_s,
                     st->tier0_count,
                     st->tier1_count,
                     st->tier2_count,
                     st->tracked_count,
                     (long)st->mali_gs_pid,
                     (long)getpid(),
                     (unsigned long long)now_ms);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        ssize_t w = write(fd, buf, (size_t)n);
        (void)w;
    }
    (void)fchmod(fd, 0644);
    close(fd);
    if (rename(tmp, cfg->status_file) != 0)
        unlink(tmp);
}

static bool scan_anland_state(const cfg_t *cfg, pid_t *out_pids, int *out_count,
                              bool *fg_out, bool *vis_out)
{
    *fg_out = false;
    *vis_out = false;
    *out_count = 0;

    if (cfg->anland_pid_override > 0) {
        pid_t p = cfg->anland_pid_override;
        out_pids[(*out_count)++] = p;
        long oom = 999;
        if (read_oom_score_adj(cfg, p, &oom)) {
            if (oom == 0)
                *fg_out = true;
            if (oom >= 0 && oom <= DEFAULT_OOM_VISIBLE)
                *vis_out = true;
        }
        return true;
    }

    DIR *d = opendir(cfg->proc_root);
    if (!d)
        return false;

    struct dirent *de;
    char cmdline[512];
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0]))
            continue;
        long lp = 0;
        if (!parse_long_strict(de->d_name, &lp) || lp <= 0)
            continue;
        pid_t p = (pid_t)lp;
        if (!read_cmdline(cfg, p, cmdline, sizeof(cmdline)))
            continue;
        if (!is_anland_cmdline(cmdline))
            continue;
        if (*out_count < MAX_ANLAND_PIDS)
            out_pids[(*out_count)++] = p;
        long oom = 999;
        if (read_oom_score_adj(cfg, p, &oom)) {
            if (oom == 0)
                *fg_out = true;
            if (oom >= 0 && oom <= DEFAULT_OOM_VISIBLE)
                *vis_out = true;
        }
    }
    closedir(d);
    return *out_count > 0;
}

static void run_active_scan(const cfg_t *cfg, const cpu_topo_t *topo,
                            const pid_t *anland_pids, int anland_count,
                            const char *reason, tick_stats_t *st)
{
    memset(st, 0, sizeof(*st));

    for (int i = 0; i < MAX_TRACKED; i++)
        g_tracked[i].seen_this_tick = false;

    ctr_scope_t scope;
    resolve_ctr_scope(cfg, &scope);

    candidate_t cands[MAX_TRACKED];
    int ncands = 0;

    /* Always include visible Anland consumer processes as Tier 0.
     * Read actual /proc/<pid>/comm (Android truncates TASK_COMM_LEN to 15 chars,
     * e.g. "anland.consumer") so pid_still_same() matches on revert. */
    for (int i = 0; i < anland_count && ncands < MAX_TRACKED; i++) {
        cands[ncands].pid = anland_pids[i];
        cands[ncands].comm[0] = '\0';
        if (!read_comm(cfg, anland_pids[i], cands[ncands].comm, sizeof(cands[ncands].comm)))
            snprintf(cands[ncands].comm, sizeof(cands[ncands].comm), "com.anland.consumer");
        cands[ncands].tier = TIER_RT_DESKTOP;
        cands[ncands].is_input = false;
        cands[ncands].is_gs = false;
        cands[ncands].is_anland = true;
        ncands++;
    }

    DIR *d = opendir(cfg->proc_root);
    if (d) {
        struct dirent *de;
        char comm[64];
        char cmdline[512];
        while ((de = readdir(d)) != NULL && ncands < MAX_TRACKED) {
            if (!isdigit((unsigned char)de->d_name[0]))
                continue;
            long lp = 0;
            if (!parse_long_strict(de->d_name, &lp) || lp <= 0)
                continue;
            pid_t pid = (pid_t)lp;
            if (pid == getpid())
                continue;
            bool dup = false;
            for (int j = 0; j < ncands; j++) {
                if (cands[j].pid == pid) {
                    dup = true;
                    break;
                }
            }
            if (dup)
                continue;
            bool in_ctr = pid_in_ctr_scope(cfg, &scope, pid);
            comm[0] = '\0';
            cmdline[0] = '\0';
            read_comm(cfg, pid, comm, sizeof(comm));
            if (!in_ctr) {
                /* Host-side Tier 0 daemons (e.g. u2604-vdecd launched by
                 * u2604-host-gate.sh) run outside the container namespaces. */
                if (!is_host_tier0_daemon(comm, NULL)) {
                    read_cmdline(cfg, pid, cmdline, sizeof(cmdline));
                    if (!is_host_tier0_daemon(comm, cmdline))
                        continue;
                }
            }
            bool is_input = false, is_gs = false;
            proc_tier_t tier = classify_name(comm, NULL, &is_input, &is_gs);
            if (tier == TIER_NONE) {
                if (read_cmdline(cfg, pid, cmdline, sizeof(cmdline))) {
                    char base[MAX_NAME_LEN];
                    const char *b = cmd_basename(cmdline, base, sizeof(base));
                    tier = classify_name(b, cmdline, &is_input, &is_gs);
                }
            }
            if (tier == TIER_NONE)
                continue;

            cands[ncands].pid = pid;
            snprintf(cands[ncands].comm, sizeof(cands[ncands].comm), "%s", comm);
            cands[ncands].tier = tier;
            cands[ncands].is_input = is_input;
            cands[ncands].is_gs = is_gs;
            cands[ncands].is_anland = false;
            if (tier == TIER_BUILD_ISOLATE)
                st->build_active = true;
            ncands++;
        }
        closedir(d);
    }

    for (int i = 0; i < ncands; i++) {
        apply_entry(cfg, topo,
                    cands[i].pid, cands[i].comm, cands[i].tier,
                    cands[i].is_input, cands[i].is_gs, cands[i].is_anland,
                    st->build_active, reason);
        if (cands[i].tier == TIER_RT_DESKTOP)
            st->tier0_count++;
        else if (cands[i].tier == TIER_INTERACTIVE)
            st->tier1_count++;
        else if (cands[i].tier == TIER_BUILD_ISOLATE)
            st->tier2_count++;
    }

    /* Revert any previously tracked PID that disappeared from this tick. */
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (g_tracked[i].active && !g_tracked[i].seen_this_tick) {
            revert_entry(cfg, &g_tracked[i], "exited");
        }
        if (g_tracked[i].active)
            st->tracked_count++;
    }
    st->mali_gs_pid = g_mali_gs_pid;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --once                    Run a single scan tick and exit\n"
            "  --interval-ms <ms>        Loop interval (default: %d)\n"
            "  --grace-ms <ms>           Grace period after losing visibility (default: %d)\n"
            "  --status-file <path>      Atomic status snapshot output\n"
            "  --action-log <path>       Record every cgroup/nice/affinity/mali action\n"
            "  --proc-root <path>        Override /proc root\n"
            "  --sys-root <path>         Override /sys root\n"
            "  --cpuset-root <path>      Override /dev/cpuset root\n"
            "  --cpuctl-root <path>      Override /dev/cpuctl root\n"
            "  --mali-dir <path>         Override Mali priority sysfs dir\n"
            "  --mali-prio-path <path>   Alias for --mali-dir\n"
            "  --backlight <path>        Override backlight brightness node\n"
            "  --container-pidfile <p>   Container init PID file\n"
            "  --container-root <path>   Override container root dir\n"
            "  --anland-pid <pid>        Override com.anland.consumer PID\n"
            "  --no-sentinel <path>      Opt-out sentinel path\n"
            "  --build-cpuset <name>     Cpuset for Tier 2 builds (default: %s)\n"
            "  --build-cpuctl <name>     Cpuctl for Tier 2 builds (default: %s)\n"
            "  --rt-cpus <list>          Override Tier 0 affinity CPU list\n"
            "  --build-cpus <list>       Override Tier 2 affinity CPU list\n"
            "  --no-kernel-sched         Skip setpriority/sched_setaffinity syscalls\n"
            "  --dry-run                 Do not mutate cgroup/sysfs/kernel state\n"
            "  --verbose                 Verbose logging to stderr\n"
            "  --help                    Show this help\n",
            prog, DEFAULT_INTERVAL_MS, DEFAULT_GRACE_MS,
            DEFAULT_BUILD_CPUSET, DEFAULT_BUILD_CPUCTL);
}

int main(int argc, char **argv)
{
    cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.proc_root = DEFAULT_PROC_ROOT;
    cfg.sys_root = DEFAULT_SYS_ROOT;
    cfg.cpuset_root = DEFAULT_CPUSET_ROOT;
    cfg.cpuctl_root = DEFAULT_CPUCTL_ROOT;
    cfg.mali_dir = DEFAULT_MALI_DIR;
    cfg.ctr_pidfile = DEFAULT_CTR_PIDFILE;
    cfg.no_sentinel = DEFAULT_NO_SENTINEL;
    cfg.build_cpuset = DEFAULT_BUILD_CPUSET;
    cfg.build_cpuctl = DEFAULT_BUILD_CPUCTL;
    cfg.interval_ms = DEFAULT_INTERVAL_MS;
    cfg.grace_ms = DEFAULT_GRACE_MS;

    enum {
        OPT_ONCE = 1000,
        OPT_INTERVAL_MS,
        OPT_GRACE_MS,
        OPT_STATUS_FILE,
        OPT_ACTION_LOG,
        OPT_PROC_ROOT,
        OPT_SYS_ROOT,
        OPT_CPUSET_ROOT,
        OPT_CPUCTL_ROOT,
        OPT_MALI_DIR,
        OPT_BACKLIGHT,
        OPT_CTR_PIDFILE,
        OPT_CTR_ROOT,
        OPT_ANLAND_PID,
        OPT_NO_SENTINEL,
        OPT_BUILD_CPUSET,
        OPT_BUILD_CPUCTL,
        OPT_RT_CPUS,
        OPT_BUILD_CPUS,
        OPT_NO_KERNEL_SCHED,
        OPT_DRY_RUN,
        OPT_VERBOSE,
        OPT_HELP
    };

    static const struct option opts[] = {
        { "once",              no_argument,       NULL, OPT_ONCE },
        { "interval-ms",       required_argument, NULL, OPT_INTERVAL_MS },
        { "grace-ms",          required_argument, NULL, OPT_GRACE_MS },
        { "status-file",       required_argument, NULL, OPT_STATUS_FILE },
        { "action-log",        required_argument, NULL, OPT_ACTION_LOG },
        { "proc-root",         required_argument, NULL, OPT_PROC_ROOT },
        { "sys-root",          required_argument, NULL, OPT_SYS_ROOT },
        { "cpuset-root",       required_argument, NULL, OPT_CPUSET_ROOT },
        { "cpuctl-root",       required_argument, NULL, OPT_CPUCTL_ROOT },
        { "mali-dir",          required_argument, NULL, OPT_MALI_DIR },
        { "mali-prio-path",    required_argument, NULL, OPT_MALI_DIR },
        { "backlight",         required_argument, NULL, OPT_BACKLIGHT },
        { "container-pidfile", required_argument, NULL, OPT_CTR_PIDFILE },
        { "container-root",    required_argument, NULL, OPT_CTR_ROOT },
        { "anland-pid",        required_argument, NULL, OPT_ANLAND_PID },
        { "no-sentinel",       required_argument, NULL, OPT_NO_SENTINEL },
        { "build-cpuset",      required_argument, NULL, OPT_BUILD_CPUSET },
        { "build-cpuctl",      required_argument, NULL, OPT_BUILD_CPUCTL },
        { "rt-cpus",           required_argument, NULL, OPT_RT_CPUS },
        { "build-cpus",        required_argument, NULL, OPT_BUILD_CPUS },
        { "no-kernel-sched",   no_argument,       NULL, OPT_NO_KERNEL_SCHED },
        { "dry-run",           no_argument,       NULL, OPT_DRY_RUN },
        { "verbose",           no_argument,       NULL, OPT_VERBOSE },
        { "help",              no_argument,       NULL, OPT_HELP },
        { NULL, 0, NULL, 0 }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        long v = 0;
        switch (opt) {
        case OPT_ONCE:
            cfg.once = true;
            break;
        case OPT_INTERVAL_MS:
            if (!parse_long_strict(optarg, &v) || v < 50 || v > 60000) {
                fprintf(stderr, "invalid --interval-ms: %s\n", optarg);
                return 2;
            }
            cfg.interval_ms = (int)v;
            break;
        case OPT_GRACE_MS:
            if (!parse_long_strict(optarg, &v) || v < 0 || v > 60000) {
                fprintf(stderr, "invalid --grace-ms: %s\n", optarg);
                return 2;
            }
            cfg.grace_ms = (int)v;
            break;
        case OPT_STATUS_FILE:
            cfg.status_file = optarg;
            break;
        case OPT_ACTION_LOG:
            cfg.action_log = optarg;
            break;
        case OPT_PROC_ROOT:
            cfg.proc_root = optarg;
            break;
        case OPT_SYS_ROOT:
            cfg.sys_root = optarg;
            break;
        case OPT_CPUSET_ROOT:
            cfg.cpuset_root = optarg;
            break;
        case OPT_CPUCTL_ROOT:
            cfg.cpuctl_root = optarg;
            break;
        case OPT_MALI_DIR:
            cfg.mali_dir = optarg;
            break;
        case OPT_BACKLIGHT:
            cfg.backlight_path = optarg;
            break;
        case OPT_CTR_PIDFILE:
            cfg.ctr_pidfile = optarg;
            break;
        case OPT_CTR_ROOT:
            cfg.ctr_root_override = optarg;
            break;
        case OPT_ANLAND_PID:
            if (!parse_long_strict(optarg, &v) || v <= 0) {
                fprintf(stderr, "invalid --anland-pid: %s\n", optarg);
                return 2;
            }
            cfg.anland_pid_override = (pid_t)v;
            break;
        case OPT_NO_SENTINEL:
            cfg.no_sentinel = optarg;
            break;
        case OPT_BUILD_CPUSET:
            cfg.build_cpuset = optarg;
            break;
        case OPT_BUILD_CPUCTL:
            cfg.build_cpuctl = optarg;
            break;
        case OPT_RT_CPUS:
            cfg.rt_cpus_override = optarg;
            break;
        case OPT_BUILD_CPUS:
            cfg.build_cpus_override = optarg;
            break;
        case OPT_NO_KERNEL_SCHED:
            cfg.no_kernel_sched = true;
            break;
        case OPT_DRY_RUN:
            cfg.dry_run = true;
            break;
        case OPT_VERBOSE:
            cfg.verbose = true;
            break;
        case OPT_HELP:
            usage(argv[0]);
            return 0;
        default:
            usage(argv[0]);
            return 2;
        }
    }

    if (cfg.action_log && cfg.action_log[0]) {
        int afd = open(cfg.action_log, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (afd < 0) {
            fprintf(stderr, "cannot open --action-log %s: %s\n",
                    cfg.action_log, strerror(errno));
            return 1;
        }
        g_action_fp = fdopen(afd, "a");
        if (!g_action_fp) {
            close(afd);
            fprintf(stderr, "cannot fdopen --action-log %s: %s\n",
                    cfg.action_log, strerror(errno));
            return 1;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    cpu_topo_t topo;
    discover_topology(&cfg, &topo);

    char rt_s[64], build_s[64], prime_s[64], eff_s[64];
    format_cpumask(topo.rt_mask, rt_s, sizeof(rt_s));
    format_cpumask(topo.build_mask, build_s, sizeof(build_s));
    format_cpumask(topo.prime_mask, prime_s, sizeof(prime_s));
    format_cpumask(topo.eff_mask, eff_s, sizeof(eff_s));
    log_msg(&cfg, "topology ncpu=%d tiers=%d clusters=%d eff=%s prime=%s rt=%s build=%s",
            topo.ncpu, topo.num_tiers, topo.num_clusters, eff_s, prime_s, rt_s, build_s);

    bool active = false;
    uint64_t lost_since_ms = 0;

    while (!g_stop) {
        uint64_t now = mono_ms();
        bool sentinel = (cfg.no_sentinel && access(cfg.no_sentinel, F_OK) == 0);
        bool screen_on = read_screen_on(&cfg);

        pid_t anland_pids[MAX_ANLAND_PIDS];
        int anland_count = 0;
        bool anland_fg = false;
        bool anland_vis = false;
        if (screen_on && !sentinel) {
            scan_anland_state(&cfg, anland_pids, &anland_count, &anland_fg, &anland_vis);
        }

        bool want_active = false;
        const char *reason = "background";

        if (sentinel) {
            want_active = false;
            reason = "sentinel_disabled";
            lost_since_ms = 0;
        } else if (!screen_on) {
            want_active = false;
            reason = "screen_off";
            lost_since_ms = 0;
        } else if (anland_fg) {
            want_active = true;
            reason = "foreground";
            lost_since_ms = 0;
        } else if (anland_vis) {
            want_active = true;
            reason = "visible_overlay";
            lost_since_ms = 0;
        } else if (active && cfg.grace_ms > 0) {
            if (lost_since_ms == 0)
                lost_since_ms = now;
            if (now >= lost_since_ms && (now - lost_since_ms) < (uint64_t)cfg.grace_ms) {
                want_active = true;
                reason = "grace";
            } else {
                want_active = false;
                reason = "background";
                lost_since_ms = 0;
            }
        } else {
            want_active = false;
            reason = "background";
            lost_since_ms = 0;
        }

        tick_stats_t st;
        memset(&st, 0, sizeof(st));

        if (want_active) {
            run_active_scan(&cfg, &topo, anland_pids, anland_count, reason, &st);
            active = true;
        } else {
            if (active)
                revert_all(&cfg, reason);
            active = false;
        }

        write_status_file(&cfg, &topo, active, reason, screen_on,
                          anland_fg, anland_vis, &st, now);

        if (cfg.once)
            break;

        struct timespec req;
        req.tv_sec = cfg.interval_ms / 1000;
        req.tv_nsec = (long)(cfg.interval_ms % 1000) * 1000000L;
        while (nanosleep(&req, &req) == -1 && errno == EINTR && !g_stop)
            ;
    }

    if (!cfg.once && (active || g_mali_gs_pid > 0))
        revert_all(&cfg, g_stop ? "signal" : "exit");
    else if (g_stop && (active || g_mali_gs_pid > 0))
        revert_all(&cfg, "signal");

    if (g_action_fp)
        fclose(g_action_fp);
    return 0;
}
