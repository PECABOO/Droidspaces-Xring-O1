/*
 * u2604-brightnessd - minimal Android global-brightness bridge daemon
 *
 * Listens on a Unix stream socket (default /data/local/tmp/mb-sock-ubuntu2604/brightness.sock,
 * bind-mounted into the ubuntu2604 container at /opt/mb-sock/brightness.sock) and translates
 * one-line ASCII commands into privileged Android calls executed via fork()+execv() only.
 *
 * Protocol (single line, <= 63 bytes, one command per connection, reply then close):
 *   GET          -> "OK <0..100>\n"                       current brightness in percent
 *   GETMODE      -> "OK <0..100>\nMODE <0|1>\n"           percent + auto-brightness mode
 *   SET <pct>    -> "OK <pct>\n"                          set brightness, pct clamped to [1,100]
 *   DELTA <n>    -> "OK <pct>\n"                          relative change, result clamped to [1,100]
 *   AUTO <0|1>   -> "OK <0|1>\n"                          set auto-brightness mode
 *   PING         -> "OK PONG\n"                           liveness probe
 *
 * Android STREAM_MUSIC volume commands (added for the GNOME <-> HyperOS sync service):
 *   VOLGET       -> "OK vol=<pct> raw=<V> max=<MAX> muted=<0|1>\n"
 *   VOLSET <pct> -> "OK vol=<pct> raw=<raw> max=<MAX> muted=<0|1>\n"   (pct clamped [0,100])
 *   VOLDELTA <n> -> same reply shape as VOLSET, relative change in percent
 *
 * The volume path uses `cmd media_session volume --stream 3` (STREAM_MUSIC). VOLSET
 * deliberately omits `--show`, so Android never draws its volume HUD on top of the
 * Ubuntu desktop when GNOME changes the volume.
 *
 * Notes on this device (Android 17, XRING O1 tablet):
 *   `cmd display get-brightness --unit percentage`  works and returns a float percent.
 *   `cmd display set-brightness <v> --unit percentage` is BROKEN on this build: it always
 *   clamps to the panel minimum regardless of <v>. The working path is the raw [0,1] float
 *   form `cmd display set-brightness <v>`, where v maps to the Settings int screen_brightness
 *   as sb ~= v*255. We therefore convert the requested percentage into the exact
 *   screen_brightness integer with a measured calibration table, then verify and refine.
 *
 * No system()/popen() is used anywhere: every external call is fork()+execv() with a fixed
 * argv array, and all numeric input is validated with strtol()/strtod() before use.
 *
 * Build (host workstation):
 *   aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -o u2604-brightnessd u2604-brightnessd.c
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>

#define CMD_BIN      "/system/bin/cmd"
#define SETTINGS_BIN "/system/bin/settings"

#define DEFAULT_SOCKET "/data/local/tmp/mb-sock-ubuntu2604/brightness.sock"
#define CGROUP_PROCS   "/sys/fs/cgroup/cgroup.procs"

#define MAX_CMD        64      /* including NUL */
#define IO_TIMEOUT_SEC 1       /* socket read/write timeout */
#define EXEC_TIMEOUT_MS 1200   /* child process budget */

#define SB_MIN 1
#define SB_MAX 255
#define PCT_MIN 1
#define PCT_MAX 100

/*
 * Calibrated percentage -> Settings screen_brightness (0..255) table.
 * Derived from a 250-point sweep of `cmd display set-brightness <v>` on the live device,
 * inverting the measured (v -> percentage) curve. Monotonically non-decreasing.
 * Index 0 is a floor value: the panel cannot go darker than sb=1 (~2 nits), which the
 * framework reports as 0.0%.
 */
static const unsigned char PCT_TO_SB[PCT_MAX + 1] = {
      2,   2,   2,   2,   2,   2,   2,   2,   2,   2,
      2,   3,   3,   3,   3,   3,   4,   4,   4,   5,
      5,   5,   6,   6,   6,   7,   7,   8,   8,   9,
      9,  10,  10,  11,  11,  12,  12,  13,  14,  14,
     15,  16,  16,  17,  18,  19,  19,  20,  21,  22,
     23,  23,  24,  25,  26,  27,  29,  30,  31,  32,
     34,  35,  37,  39,  41,  42,  44,  47,  49,  51,
     54,  56,  59,  62,  65,  69,  72,  76,  80,  84,
     88,  93,  98, 103, 109, 114, 121, 127, 134, 141,
    149, 157, 166, 175, 184, 195, 205, 217, 229, 242,
    255,
};

static int g_logfd = -1;
static volatile sig_atomic_t g_stop = 0;
static const char *g_sockpath = DEFAULT_SOCKET;

/* ----------------------------------------------------------- peer security */

/*
 * Container-side callers are uid 1000 (GNOME Shell / the brightness extension)
 * and root.  Android third-party apps run as uid >= 10000 and must never be
 * able to drive panel brightness or the Android volume behind our back.
 */
static int allow_nonroot_test(void)
{
    const char *e = getenv("U2604_ALLOW_NONROOT_TEST");

    return e && strcmp(e, "1") == 0;
}

/* Rejection log throttle + accept backoff (same policy as kbd-grabd). */
#define PEER_REJECT_LOG_INTERVAL_MS 5000
#define PEER_REJECT_BACKOFF_US      50000
static int64_t g_last_peer_reject_log_ms = -1;

static int64_t mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int peer_uid_allowed(int fd, uid_t *uid_out)
{
    struct ucred cred;
    socklen_t len = sizeof(cred);

    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
        return 0;
    if (uid_out)
        *uid_out = cred.uid;
    if (cred.pid <= 0)
        return 0;
    if (allow_nonroot_test())
        return 1;
    return cred.uid == 0 || cred.uid == 1000;
}

/* ------------------------------------------------------------------ logging */

static void logmsg(const char *fmt, ...)
{
    char buf[512];
    struct timespec ts;
    struct tm tm;
    int n;
    va_list ap;

    if (g_logfd < 0)
        return;

    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);

    n = snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d ",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (n < 0 || (size_t)n >= sizeof(buf))
        return;

    va_start(ap, fmt);
    vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
    va_end(ap);

    {
        size_t len = strlen(buf);
        if (len + 1 < sizeof(buf)) {
            buf[len] = '\n';
            buf[len + 1] = '\0';
        }
    }

    (void)!write(g_logfd, buf, strlen(buf));
}

/* -------------------------------------------------------------- child runner */

/*
 * Run argv[0] with argv, capturing combined stdout+stderr into out (NUL terminated).
 * Returns the child exit status (0..255) or -1 on internal failure.
 * Never uses a shell; argv must be a fixed, NUL-terminated array.
 */
static int run_capture(char *const argv[], char *out, size_t outsz)
{
    int pfd[2];
    pid_t pid;
    size_t used = 0;
    char sink[256];
    struct timespec start, now;
    int status = 0;

    if (out && outsz)
        out[0] = '\0';

    if (pipe(pfd) < 0) {
        logmsg("pipe failed: %s", strerror(errno));
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        logmsg("fork failed: %s", strerror(errno));
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }

    if (pid == 0) {
        int devnull;

        /* child: stdout+stderr -> pipe, stdin -> /dev/null */
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0)
            _exit(127);
        if (dup2(pfd[1], STDERR_FILENO) < 0)
            _exit(127);
        if (pfd[1] > STDERR_FILENO)
            close(pfd[1]);

        devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            if (dup2(devnull, STDIN_FILENO) < 0)
                _exit(127);
            close(devnull);
        }

        signal(SIGPIPE, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);

        execv(argv[0], argv);
        _exit(127);
    }

    /* parent */
    close(pfd[1]);
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (;;) {
        struct pollfd p = { .fd = pfd[0], .events = POLLIN, .revents = 0 };
        long elapsed;
        int pr;
        ssize_t r;

        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed = (now.tv_sec - start.tv_sec) * 1000L +
                  (now.tv_nsec - start.tv_nsec) / 1000000L;
        if (elapsed >= EXEC_TIMEOUT_MS)
            break;

        pr = poll(&p, 1, (int)(EXEC_TIMEOUT_MS - elapsed));
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            break;

        /*
         * When the caller does not want the output (or the buffer is full),
         * keep draining into a stack sink.  Passing a 0-length read used to
         * return 0 immediately and close the read end while the child still
         * wrote to stdout, killing it with SIGPIPE.
         */
        if (out && used + 1 < outsz) {
            r = read(pfd[0], out + used, outsz - used - 1);
        } else {
            r = read(pfd[0], sink, sizeof(sink));
        }
        if (r > 0) {
            if (out && used + 1 < outsz) {
                used += (size_t)r;
                if (used < outsz)
                    out[used] = '\0';
            }
            continue;
        }
        if (r == 0)
            break;
        if (errno == EINTR)
            continue;
        break;
    }

    close(pfd[0]);

    /* Reap the child; give it a short grace period before force-killing. */
    for (int i = 0; i < 20; i++) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid)
            goto reaped;
        if (w < 0 && errno != EINTR)
            goto reaped;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;

reaped:
    if (out && outsz)
        out[outsz - 1] = '\0';

    if (!WIFEXITED(status)) {
        logmsg("child %s did not exit normally", argv[0]);
        return -1;
    }
    return WEXITSTATUS(status);
}

/* ------------------------------------------------------------- android calls */

static int get_pct(double *pct)
{
    char out[128];
    char *argv[] = { (char *)CMD_BIN, "display", "get-brightness",
                     "--unit", "percentage", NULL };
    char *end = NULL;
    double v;

    if (run_capture(argv, out, sizeof(out)) != 0)
        return -1;

    errno = 0;
    v = strtod(out, &end);
    if (end == out || errno == ERANGE)
        return -1;
    if (v != v)             /* NaN */
        return -1;
    if (v < 0.0)
        v = 0.0;
    if (v > 100.0)
        v = 100.0;

    *pct = v;
    return 0;
}

static int get_mode(int *mode)
{
    char out[64];
    char *argv[] = { (char *)SETTINGS_BIN, "get", "system",
                     "screen_brightness_mode", NULL };
    char *end = NULL;
    long v;

    if (run_capture(argv, out, sizeof(out)) != 0)
        return -1;

    errno = 0;
    v = strtol(out, &end, 10);
    if (end == out || errno == ERANGE)
        return -1;
    if (v != 0 && v != 1)
        return -1;

    *mode = (int)v;
    return 0;
}

static int put_mode(int mode)
{
    char val[4];
    char *argv[] = { (char *)SETTINGS_BIN, "put", "system",
                     "screen_brightness_mode", val, NULL };

    snprintf(val, sizeof(val), "%d", mode ? 1 : 0);
    return run_capture(argv, NULL, 0) == 0 ? 0 : -1;
}

static int get_sb(int *sb)
{
    char out[64];
    char *argv[] = { (char *)SETTINGS_BIN, "get", "system",
                     "screen_brightness", NULL };
    char *end = NULL;
    long v;

    if (run_capture(argv, out, sizeof(out)) != 0)
        return -1;

    errno = 0;
    v = strtol(out, &end, 10);
    if (end == out || errno == ERANGE)
        return -1;
    if (v < 0 || v > 65535)
        return -1;

    *sb = (int)v;
    return 0;
}

/*
 * Drive screen_brightness to exactly `sb` using the raw-float form of
 * `cmd display set-brightness` (the documented percentage form is broken here).
 * The framework rounds to an integer, so we verify and refine at most twice.
 */
static int apply_sb(int sb)
{
    double v;

    if (sb < SB_MIN)
        sb = SB_MIN;
    if (sb > SB_MAX)
        sb = SB_MAX;

    v = (double)sb / 255.0;

    for (int attempt = 0; attempt < 3; attempt++) {
        char vs[32];
        char *argv[] = { (char *)CMD_BIN, "display", "set-brightness", vs, NULL };
        int cur = -1;

        snprintf(vs, sizeof(vs), "%.6f", v);
        if (run_capture(argv, NULL, 0) != 0)
            return -1;

        usleep(30000);

        if (get_sb(&cur) != 0)
            return -1;
        if (cur == sb)
            return 0;

        v += (double)(sb - cur) / 255.0;
        if (v < 0.0)
            v = 0.0;
        if (v > 1.0)
            v = 1.0;
    }

    /* Best effort: the panel granularity may not allow an exact landing. */
    return 0;
}

static int pct_to_sb(int pct)
{
    if (pct < 0)
        pct = 0;
    if (pct > PCT_MAX)
        pct = PCT_MAX;
    return (int)PCT_TO_SB[pct];
}

static int clamp_pct(long pct)
{
    if (pct < PCT_MIN)
        return PCT_MIN;
    if (pct > PCT_MAX)
        return PCT_MAX;
    return (int)pct;
}

/* ------------------------------------------------------- android volume calls */

/*
 * STREAM_MUSIC (AudioManager.STREAM_MUSIC == 3) on this device has 151 steps
 * (0..150). The max is read back from the device on the first successful query
 * and then cached for the lifetime of the daemon.
 */
#define MUSIC_STREAM      "3"
#define VOL_DEFAULT_MAX   150
#define VOL_MAX_MAX       1000   /* sanity cap for a parsed device max */

static int g_vol_max = 0;        /* 0 == not yet known */

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

/*
 * Run `cmd media_session volume --stream 3 --get` and parse
 *   "[V] volume is <V> in range [0..<MAX>]"
 * The tool prints verbose "[V] ..." chatter on stderr/stdout, so scan every line.
 */
static int vol_query(int *raw, int *maxout)
{
    char out[512];
    char *argv[] = { (char *)CMD_BIN, "media_session", "volume",
                     "--stream", (char *)MUSIC_STREAM, "--get", NULL };
    const char *needle = "volume is ";
    char *p;
    int v = -1, mx = -1;

    if (run_capture(argv, out, sizeof(out)) != 0)
        return -1;

    for (p = out; p && *p; ) {
        char *hit = strstr(p, needle);
        char *nl;

        if (!hit)
            break;
        hit += strlen(needle);

        errno = 0;
        {
            char *end = NULL;
            long parsed = strtol(hit, &end, 10);

            if (end != hit && errno != ERANGE && parsed >= 0 && parsed <= VOL_MAX_MAX) {
                char *r = strstr(end, "range [");
                v = (int)parsed;
                if (r) {
                    r += strlen("range [");
                    {
                        char *comma = strchr(r, '.');
                        /* The expected form is "[0..<MAX>]".  A truncated
                         * "...[0." must not make comma + 2 read past NUL. */
                        if (comma && comma[1] == '.') {
                            long pmax = strtol(comma + 2, &end, 10);
                            if (end != comma + 2 && errno != ERANGE &&
                                pmax >= 0 && pmax <= VOL_MAX_MAX)
                                mx = (int)pmax;
                        }
                    }
                }
            }
        }

        nl = strchr(hit, '\n');
        p = nl ? nl + 1 : NULL;
    }

    if (v < 0)
        return -1;

    if (mx <= 0)
        mx = g_vol_max > 0 ? g_vol_max : VOL_DEFAULT_MAX;

    g_vol_max = mx;
    *raw = v;
    *maxout = mx;
    return 0;
}

/* Percentage (0..100) of a raw step value, rounded half away from zero. */
static int vol_raw_to_pct(int raw, int max)
{
    double pct;

    if (max <= 0)
        max = VOL_DEFAULT_MAX;
    if (raw < 0)
        raw = 0;
    if (raw > max)
        raw = max;

    pct = lround((double)raw * 100.0 / (double)max);
    return clamp_int((int)pct, 0, 100);
}

/* Raw step value for a percentage (0..100), rounded half away from zero. */
static int vol_pct_to_raw(int pct, int max)
{
    double raw;

    if (max <= 0)
        max = VOL_DEFAULT_MAX;
    pct = clamp_int(pct, 0, 100);

    raw = lround((double)pct * (double)max / 100.0);
    return clamp_int((int)raw, 0, max);
}

/*
 * Apply a raw step value. `--show` is intentionally NOT passed: Android must not
 * draw its volume HUD over the Ubuntu desktop.
 */
static int vol_apply_raw(int raw)
{
    char val[16];
    char *argv[] = { (char *)CMD_BIN, "media_session", "volume",
                     "--stream", (char *)MUSIC_STREAM, "--set", val, NULL };

    snprintf(val, sizeof(val), "%d", raw);
    return run_capture(argv, NULL, 0) == 0 ? 0 : -1;
}

/* Reply helper shared by VOLGET / VOLSET / VOLDELTA. */
static void vol_reply(char *reply, size_t replysz, int raw, int max, int ok)
{
    int pct = vol_raw_to_pct(raw, max);
    int muted = (raw == 0) ? 1 : 0;

    if (ok)
        snprintf(reply, replysz, "OK vol=%d raw=%d max=%d muted=%d\n",
                 pct, raw, max, muted);
    else
        snprintf(reply, replysz, "ERR volume query failed\n");
}

/* ------------------------------------------------------------ command handling */

static int parse_long_strict(const char *s, long *out)
{
    char *end = NULL;
    long v;

    if (!s || !*s)
        return -1;

    errno = 0;
    v = strtol(s, &end, 10);
    if (end == s || errno == ERANGE)
        return -1;

    /* reject trailing garbage and stray whitespace inside the token */
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
        end++;
    if (*end != '\0')
        return -1;

    *out = v;
    return 0;
}

static void handle_client(int fd)
{
    char cmd[MAX_CMD];
    size_t used = 0;
    char reply[MAX_CMD];
    struct timeval tv = { .tv_sec = IO_TIMEOUT_SEC, .tv_usec = 0 };
    struct timespec t_start, t_now;
    ssize_t n;

    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    /*
     * Read one line (or up to MAX_CMD-1 bytes) with a single overall
     * deadline.  A stalled peer that sends one byte every second must not pin
     * the single-threaded daemon indefinitely.
     */
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    while (used < sizeof(cmd) - 1) {
        struct pollfd p = { .fd = fd, .events = POLLIN, .revents = 0 };
        long elapsed_ms;
        int remain_ms, pr;

        clock_gettime(CLOCK_MONOTONIC, &t_now);
        elapsed_ms = (t_now.tv_sec - t_start.tv_sec) * 1000L +
                     (t_now.tv_nsec - t_start.tv_nsec) / 1000000L;
        remain_ms = IO_TIMEOUT_SEC * 1000 - (int)elapsed_ms;
        if (remain_ms <= 0)
            break;
        pr = poll(&p, 1, remain_ms);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            break;
        n = recv(fd, cmd + used, sizeof(cmd) - 1 - used, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        used += (size_t)n;
        if (memchr(cmd, '\n', used))
            break;
    }
    cmd[used] = '\0';

    /* strip trailing CR/LF and surrounding spaces */
    while (used > 0 && (cmd[used - 1] == '\n' || cmd[used - 1] == '\r' ||
                        cmd[used - 1] == ' ' || cmd[used - 1] == '\t'))
        cmd[--used] = '\0';

    {
        char *p = cmd;
        while (*p == ' ' || *p == '\t')
            p++;
        if (p != cmd)
            memmove(cmd, p, strlen(p) + 1);
    }

    if (used == 0) {
        snprintf(reply, sizeof(reply), "ERR empty\n");
        goto send;
    }

    if (strcmp(cmd, "PING") == 0) {
        snprintf(reply, sizeof(reply), "OK PONG\n");
        goto send;
    }

    if (strcmp(cmd, "GET") == 0) {
        double pct;

        if (get_pct(&pct) != 0) {
            logmsg("GET failed");
            snprintf(reply, sizeof(reply), "ERR get-brightness failed\n");
            goto send;
        }
        logmsg("GET -> %d", (int)(pct + 0.5));
        snprintf(reply, sizeof(reply), "OK %d\n", (int)(pct + 0.5));
        goto send;
    }

    if (strcmp(cmd, "GETMODE") == 0) {
        double pct;
        int mode;

        if (get_pct(&pct) != 0 || get_mode(&mode) != 0) {
            logmsg("GETMODE failed");
            snprintf(reply, sizeof(reply), "ERR get failed\n");
            goto send;
        }
        logmsg("GETMODE -> %d mode %d", (int)(pct + 0.5), mode);
        snprintf(reply, sizeof(reply), "OK %d\nMODE %d\n", (int)(pct + 0.5), mode);
        goto send;
    }

    if (strncmp(cmd, "SET ", 4) == 0) {
        long v;
        int pct, mode;

        if (parse_long_strict(cmd + 4, &v) != 0) {
            snprintf(reply, sizeof(reply), "ERR bad number\n");
            goto send;
        }
        pct = clamp_pct(v);

        /* A manual set should stick: leave auto-brightness if it is on. */
        if (get_mode(&mode) == 0 && mode != 0) {
            if (put_mode(0) != 0)
                logmsg("SET: could not disable auto-brightness");
            else
                logmsg("SET: auto-brightness disabled");
        }

        if (apply_sb(pct_to_sb(pct)) != 0) {
            logmsg("SET %d failed", pct);
            snprintf(reply, sizeof(reply), "ERR set-brightness failed\n");
            goto send;
        }
        logmsg("SET %d -> sb %d", pct, pct_to_sb(pct));
        snprintf(reply, sizeof(reply), "OK %d\n", pct);
        goto send;
    }

    if (strncmp(cmd, "DELTA ", 6) == 0) {
        long d;
        double cur;
        int pct, mode;

        if (parse_long_strict(cmd + 6, &d) != 0) {
            snprintf(reply, sizeof(reply), "ERR bad number\n");
            goto send;
        }
        if (d > 1000)
            d = 1000;
        if (d < -1000)
            d = -1000;
        if (get_pct(&cur) != 0) {
            snprintf(reply, sizeof(reply), "ERR get-brightness failed\n");
            goto send;
        }
        pct = clamp_pct((long)(cur + 0.5) + d);

        if (get_mode(&mode) == 0 && mode != 0) {
            if (put_mode(0) != 0)
                logmsg("DELTA: could not disable auto-brightness");
        }

        if (apply_sb(pct_to_sb(pct)) != 0) {
            logmsg("DELTA %ld failed", d);
            snprintf(reply, sizeof(reply), "ERR set-brightness failed\n");
            goto send;
        }
        logmsg("DELTA %ld -> %d (sb %d)", d, pct, pct_to_sb(pct));
        snprintf(reply, sizeof(reply), "OK %d\n", pct);
        goto send;
    }

    if (strncmp(cmd, "AUTO ", 5) == 0) {
        long v;

        if (parse_long_strict(cmd + 5, &v) != 0 || (v != 0 && v != 1)) {
            snprintf(reply, sizeof(reply), "ERR bad mode\n");
            goto send;
        }
        if (put_mode((int)v) != 0) {
            logmsg("AUTO %ld failed", v);
            snprintf(reply, sizeof(reply), "ERR settings failed\n");
            goto send;
        }
        logmsg("AUTO %ld", v);
        snprintf(reply, sizeof(reply), "OK %ld\n", v);
        goto send;
    }

    /* ---- Android STREAM_MUSIC volume ---- */

    if (strcmp(cmd, "VOLGET") == 0) {
        int raw = 0, max = 0;

        if (vol_query(&raw, &max) != 0) {
            logmsg("VOLGET failed");
            vol_reply(reply, sizeof(reply), 0, VOL_DEFAULT_MAX, 0);
            goto send;
        }
        vol_reply(reply, sizeof(reply), raw, max, 1);
        logmsg("VOLGET -> vol %d raw %d max %d", vol_raw_to_pct(raw, max), raw, max);
        goto send;
    }

    if (strncmp(cmd, "VOLSET ", 7) == 0) {
        long v;
        int max, raw, cur = 0, curmax = 0;

        if (parse_long_strict(cmd + 7, &v) != 0) {
            snprintf(reply, sizeof(reply), "ERR bad number\n");
            goto send;
        }

        /* Reuse the cached max; query it once if this is the first volume call. */
        if (g_vol_max > 0) {
            max = g_vol_max;
        } else if (vol_query(&cur, &curmax) == 0) {
            max = curmax;
        } else {
            max = VOL_DEFAULT_MAX;
        }

        raw = vol_pct_to_raw(clamp_int((int)(v < 0 ? 0 : (v > 100 ? 100 : v)), 0, 100), max);

        if (vol_apply_raw(raw) != 0) {
            logmsg("VOLSET %ld failed", v);
            snprintf(reply, sizeof(reply), "ERR media_session volume failed\n");
            goto send;
        }

        /* Confirm what the framework actually applied (it may round). */
        if (vol_query(&cur, &curmax) == 0) {
            raw = cur;
            max = curmax;
        }

        vol_reply(reply, sizeof(reply), raw, max, 1);
        logmsg("VOLSET %ld -> raw %d max %d", v, raw, max);
        goto send;
    }

    if (strncmp(cmd, "VOLDELTA ", 9) == 0) {
        long d;
        int max, raw, cur = 0, curmax = 0, target;

        if (parse_long_strict(cmd + 9, &d) != 0) {
            snprintf(reply, sizeof(reply), "ERR bad number\n");
            goto send;
        }
        if (d > 1000)
            d = 1000;
        if (d < -1000)
            d = -1000;

        if (vol_query(&cur, &curmax) != 0) {
            logmsg("VOLDELTA: query failed");
            snprintf(reply, sizeof(reply), "ERR volume query failed\n");
            goto send;
        }
        max = curmax;

        target = clamp_int(vol_raw_to_pct(cur, max) + (int)d, 0, 100);
        raw = vol_pct_to_raw(target, max);

        if (vol_apply_raw(raw) != 0) {
            logmsg("VOLDELTA %ld failed", d);
            snprintf(reply, sizeof(reply), "ERR media_session volume failed\n");
            goto send;
        }

        if (vol_query(&cur, &curmax) == 0) {
            raw = cur;
            max = curmax;
        }

        vol_reply(reply, sizeof(reply), raw, max, 1);
        logmsg("VOLDELTA %ld -> raw %d max %d", d, raw, max);
        goto send;
    }

    snprintf(reply, sizeof(reply), "ERR unknown command\n");

send:
    {
        size_t len = strlen(reply);
        size_t off = 0;

        while (off < len) {
            ssize_t w = send(fd, reply + off, len - off, MSG_NOSIGNAL);
            if (w <= 0) {
                if (w < 0 && errno == EINTR)
                    continue;
                break;
            }
            off += (size_t)w;
        }
    }
}

/* -------------------------------------------------------------------- runtime */

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void move_to_root_cgroup(void)
{
    char pid[32];
    int fd;
    size_t len;

    fd = open(CGROUP_PROCS, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        logmsg("cgroup: open %s failed: %s", CGROUP_PROCS, strerror(errno));
        return;
    }
    len = (size_t)snprintf(pid, sizeof(pid), "%d", (int)getpid());
    if (write(fd, pid, len) != (ssize_t)len)
        logmsg("cgroup: write failed: %s", strerror(errno));
    else
        logmsg("cgroup: moved to %s", CGROUP_PROCS);
    close(fd);
}

static void set_oom_score_adj(int value)
{
    char path[64];
    char val[16];
    int fd;
    size_t len;

    snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", (int)getpid());
    snprintf(val, sizeof(val), "%d", value);

    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        logmsg("oom_score_adj: open failed: %s", strerror(errno));
        return;
    }
    len = strlen(val);
    if (write(fd, val, len) != (ssize_t)len)
        logmsg("oom_score_adj: write failed: %s", strerror(errno));
    else
        logmsg("oom_score_adj set to %d", value);
    close(fd);
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--socket PATH] [--log PATH] [--pidfile PATH]\n"
            "       %s --selftest\n", argv0, argv0);
}

static int selftest(void)
{
    double pct = -1.0;
    int mode = -1, sb = -1;

    if (get_pct(&pct) == 0)
        printf("get-brightness percentage: %.6f\n", pct);
    else
        printf("get-brightness percentage: FAILED\n");

    if (get_mode(&mode) == 0)
        printf("screen_brightness_mode: %d\n", mode);
    else
        printf("screen_brightness_mode: FAILED\n");

    if (get_sb(&sb) == 0)
        printf("screen_brightness: %d\n", sb);
    else
        printf("screen_brightness: FAILED\n");

    for (int p = 0; p <= PCT_MAX; p += 10)
        printf("pct %3d -> sb %3d\n", p, pct_to_sb(p));

    return (pct >= 0.0 && mode >= 0 && sb >= 0) ? 0 : 1;
}

int main(int argc, char **argv)
{
    struct sockaddr_un addr;
    struct sigaction sa;
    const char *logpath = NULL;
    const char *pidfile = NULL;
    int lfd;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc)
            g_sockpath = argv[++i];
        else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc)
            logpath = argv[++i];
        else if (strcmp(argv[i], "--pidfile") == 0 && i + 1 < argc)
            pidfile = argv[++i];
        else if (strcmp(argv[i], "--selftest") == 0)
            return selftest();
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (logpath) {
        g_logfd = open(logpath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (g_logfd < 0)
            fprintf(stderr, "warning: cannot open log %s: %s\n",
                    logpath, strerror(errno));
    }

    signal(SIGPIPE, SIG_IGN);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    move_to_root_cgroup();
    set_oom_score_adj(0);

    lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
        logmsg("socket() failed: %s", strerror(errno));
        fprintf(stderr, "socket() failed: %s\n", strerror(errno));
        return 1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(g_sockpath) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "socket path too long\n");
        return 1;
    }
    strncpy(addr.sun_path, g_sockpath, sizeof(addr.sun_path) - 1);

    unlink(g_sockpath);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        logmsg("bind(%s) failed: %s", g_sockpath, strerror(errno));
        fprintf(stderr, "bind(%s) failed: %s\n", g_sockpath, strerror(errno));
        close(lfd);
        return 1;
    }

    /* world-writable so the unprivileged container user can connect */
    if (chmod(g_sockpath, 0666) < 0)
        logmsg("chmod 0666 failed: %s", strerror(errno));

    if (listen(lfd, 16) < 0) {
        logmsg("listen() failed: %s", strerror(errno));
        close(lfd);
        unlink(g_sockpath);
        return 1;
    }

    if (pidfile) {
        FILE *f = fopen(pidfile, "w");
        if (f) {
            fprintf(f, "%d\n", (int)getpid());
            fclose(f);
        } else {
            logmsg("cannot write pidfile %s: %s", pidfile, strerror(errno));
        }
    }

    logmsg("listening on %s (pid %d)", g_sockpath, (int)getpid());
    fprintf(stderr, "u2604-brightnessd listening on %s (pid %d)\n",
            g_sockpath, (int)getpid());

    while (!g_stop) {
        struct pollfd p = { .fd = lfd, .events = POLLIN, .revents = 0 };
        /* Block until a real connection or a signal (EINTR). A timeout here
         * only woke the daemon twice a second for the whole life of the
         * tablet; there is no periodic work to do. */
        int pr = poll(&p, 1, -1);

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            logmsg("poll() failed: %s", strerror(errno));
            break;
        }
        if (pr == 0)
            continue;

        for (;;) {
            int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
            if (cfd < 0) {
                if (errno == EINTR)
                    continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    break;
                logmsg("accept() failed: %s", strerror(errno));
                break;
            }
            {
                uid_t peer_uid = (uid_t)-1;

                if (!peer_uid_allowed(cfd, &peer_uid)) {
                    int64_t now = mono_ms();

                    if (g_last_peer_reject_log_ms < 0 ||
                        now - g_last_peer_reject_log_ms >=
                            PEER_REJECT_LOG_INTERVAL_MS) {
                        g_last_peer_reject_log_ms = now;
                        logmsg("rejected connection from uid %u",
                               (unsigned)peer_uid);
                    }
                    usleep(PEER_REJECT_BACKOFF_US);
                    close(cfd);
                    continue;
                }
            }
            handle_client(cfd);
            close(cfd);
            if (g_stop)
                break;
        }
    }

    logmsg("shutting down");
    close(lfd);
    unlink(g_sockpath);
    if (g_logfd >= 0)
        close(g_logfd);
    return 0;
}
