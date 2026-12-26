// SPDX-License-Identifier: LicenseRef-MITNC-1.0
//
// libu2604_dri_render.c - Optional LD_PRELOAD shim that redirects DRM
// render-node accesses of /dev/dri/renderD128 to /dev/dri/card0 (or
// U2604_DRI_RENDER_TARGET) when U2604_DRI_RENDER_SHIM=1 is set.
//
// Wrapped functions: open, open64, openat, openat64, access, stat, lstat.
// Every other path is passed through unmodified.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define U2604_EXPORT __attribute__((visibility("default")))
#define U2604_RENDER_NODE "/dev/dri/renderD128"
#define U2604_DEFAULT_TARGET "/dev/dri/card0"

typedef int (*u2604_open_fn)(const char* path, int flags, ...);
typedef int (*u2604_openat_fn)(int dirfd, const char* path, int flags, ...);
typedef int (*u2604_access_fn)(const char* path, int mode);
typedef int (*u2604_stat_fn)(const char* path, struct stat* st);

static void* g_real_open = NULL;
static void* g_real_open64 = NULL;
static void* g_real_openat = NULL;
static void* g_real_openat64 = NULL;
static void* g_real_access = NULL;
static void* g_real_stat = NULL;
static void* g_real_lstat = NULL;

static void* u2604_resolve(void** slot, const char* name) {
    void* p = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (p == NULL) {
        p = dlsym(RTLD_NEXT, name);
        if (p != NULL) {
            __atomic_store_n(slot, p, __ATOMIC_RELEASE);
        }
    }
    return p;
}

// Returns the replacement path for the DRM render node, or NULL when the
// path must not be redirected.
static const char* u2604_redirect_target(const char* path) {
    if (path == NULL || strcmp(path, U2604_RENDER_NODE) != 0) {
        return NULL;
    }
    const char* shim = getenv("U2604_DRI_RENDER_SHIM");
    if (shim == NULL || strcmp(shim, "1") != 0) {
        return NULL;
    }
    const char* target = getenv("U2604_DRI_RENDER_TARGET");
    if (target != NULL && target[0] != '\0') {
        // An explicit target always overrides renderD128.
        return target;
    }
    // Default policy: only redirect when the render node does not exist.
    u2604_access_fn real_access =
        (u2604_access_fn)u2604_resolve(&g_real_access, "access");
    if (real_access != NULL && real_access(path, F_OK) == 0) {
        return NULL;
    }
    return U2604_DEFAULT_TARGET;
}

static int u2604_has_mode_arg(int flags) {
    if ((flags & O_CREAT) != 0) {
        return 1;
    }
#ifdef O_TMPFILE
    if ((flags & O_TMPFILE) == O_TMPFILE) {
        return 1;
    }
#endif
    return 0;
}

U2604_EXPORT int open(const char* path, int flags, ...) {
    unsigned int mode = 0;
    const int need_mode = u2604_has_mode_arg(flags);
    if (need_mode) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, unsigned int);
        va_end(ap);
    }
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_open_fn real_open =
        (u2604_open_fn)u2604_resolve(&g_real_open, "open");
    if (real_open == NULL) {
        errno = ENOSYS;
        return -1;
    }
    if (need_mode) {
        return real_open(use_path, flags, mode);
    }
    return real_open(use_path, flags);
}

U2604_EXPORT int open64(const char* path, int flags, ...) {
    unsigned int mode = 0;
    const int need_mode = u2604_has_mode_arg(flags);
    if (need_mode) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, unsigned int);
        va_end(ap);
    }
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_open_fn real_open64 =
        (u2604_open_fn)u2604_resolve(&g_real_open64, "open64");
    if (real_open64 == NULL) {
        errno = ENOSYS;
        return -1;
    }
    if (need_mode) {
        return real_open64(use_path, flags, mode);
    }
    return real_open64(use_path, flags);
}

U2604_EXPORT int openat(int dirfd, const char* path, int flags, ...) {
    unsigned int mode = 0;
    const int need_mode = u2604_has_mode_arg(flags);
    if (need_mode) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, unsigned int);
        va_end(ap);
    }
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_openat_fn real_openat =
        (u2604_openat_fn)u2604_resolve(&g_real_openat, "openat");
    if (real_openat == NULL) {
        errno = ENOSYS;
        return -1;
    }
    if (need_mode) {
        return real_openat(dirfd, use_path, flags, mode);
    }
    return real_openat(dirfd, use_path, flags);
}

U2604_EXPORT int openat64(int dirfd, const char* path, int flags, ...) {
    unsigned int mode = 0;
    const int need_mode = u2604_has_mode_arg(flags);
    if (need_mode) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, unsigned int);
        va_end(ap);
    }
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_openat_fn real_openat64 =
        (u2604_openat_fn)u2604_resolve(&g_real_openat64, "openat64");
    if (real_openat64 == NULL) {
        errno = ENOSYS;
        return -1;
    }
    if (need_mode) {
        return real_openat64(dirfd, use_path, flags, mode);
    }
    return real_openat64(dirfd, use_path, flags);
}

U2604_EXPORT int access(const char* path, int mode) {
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_access_fn real_access =
        (u2604_access_fn)u2604_resolve(&g_real_access, "access");
    if (real_access == NULL) {
        errno = ENOSYS;
        return -1;
    }
    return real_access(use_path, mode);
}

U2604_EXPORT int stat(const char* path, struct stat* st) {
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_stat_fn real_stat = (u2604_stat_fn)u2604_resolve(&g_real_stat, "stat");
    if (real_stat == NULL) {
        errno = ENOSYS;
        return -1;
    }
    return real_stat(use_path, st);
}

U2604_EXPORT int lstat(const char* path, struct stat* st) {
    const char* target = u2604_redirect_target(path);
    const char* use_path = target != NULL ? target : path;
    u2604_stat_fn real_lstat =
        (u2604_stat_fn)u2604_resolve(&g_real_lstat, "lstat");
    if (real_lstat == NULL) {
        errno = ENOSYS;
        return -1;
    }
    return real_lstat(use_path, st);
}
