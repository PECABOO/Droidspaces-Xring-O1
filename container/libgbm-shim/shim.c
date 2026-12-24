/*
 * shim.c — libgbm.so.1 forwarding shim for the XRING O1 Mali stack.
 *
 * WHY THIS EXISTS
 * ---------------
 * The O3 Mali stack ships its own `lib/libgbm.so.1`. That build was produced on
 * Arch against a Mesa tree that lived at a fixed absolute path, and it dlopen()s
 * the *real* libgbm from that path at runtime:
 *
 *     /opt/mesa-kopper-retire-42194036783/candidate/usr/lib/libgbm.so.1.0.0
 *
 * On Ubuntu 26.04 that path does not exist, so the very first
 * gbm_create_device() returns NULL and every EGL/GLES client (zink, niri,
 * Xwayland) dies with "failed to create gbm device".
 *
 * Rather than patch a binary, we rebuild an equivalent shim in the container
 * whose real-library path is a compile-time constant pointing at the distro's
 * own libgbm. Every gbm entry point is a thin tail-call into the real library,
 * resolved once on first use.
 *
 * BUILD
 * -----
 *   gcc -shared -fPIC -O2 -Wl,-soname,libgbm.so.1 \
 *       -DGBM_REAL_LIB='"/usr/lib/aarch64-linux-gnu/libgbm.so.1"' \
 *       -o libgbm.so.1 shim.c -ldl -lpthread
 *
 * Override the path with -DGBM_REAL_LIB=... ; the default matches Ubuntu 26.04
 * arm64 (multiarch). `container/setup-mali-stack.sh` passes it explicitly.
 *
 * DESIGN NOTES
 * ------------
 *  - One-time dlopen guarded by pthread_once, so the shim is thread-safe even
 *    if two clients race on the very first gbm call.
 *  - If the real library cannot be loaded we abort loudly instead of returning
 *    NULL from every function: a silent NULL here surfaces much later as an
 *    inscrutable "no DRM device" error inside the compositor.
 *  - No gbm state is kept here. The shim is purely a path redirect; all structs
 *    are opaque pointers owned by the real library.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GBM_REAL_LIB
#define GBM_REAL_LIB "/usr/lib/aarch64-linux-gnu/libgbm.so.1"
#endif

/* ------------------------------------------------------------------------- */
/* one-time loader                                                            */
/* ------------------------------------------------------------------------- */

static void *g_real_handle;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void load_real(void)
{
    g_real_handle = dlopen(GBM_REAL_LIB, RTLD_NOW | RTLD_LOCAL);
    if (!g_real_handle) {
        fprintf(stderr,
                "libgbm-shim: FATAL: cannot dlopen real libgbm at \"%s\": %s\n"
                "libgbm-shim: rebuild with -DGBM_REAL_LIB='\"/path/to/libgbm.so.1\"'\n",
                GBM_REAL_LIB, dlerror());
        abort();
    }
}

/* Resolve a symbol from the real library, aborting with a clear message. */
static void *real_sym(const char *name)
{
    void *sym;

    pthread_once(&g_once, load_real);
    sym = dlsym(g_real_handle, name);
    if (!sym) {
        fprintf(stderr, "libgbm-shim: FATAL: real libgbm has no symbol \"%s\"\n", name);
        abort();
    }
    return sym;
}

/*
 * The forwarding macros take the signature and the call arguments separately,
 * because C parameter declarations cannot be reused as call arguments:
 *
 *   GBM_FWD(int, foo, (int a, char *b), (a, b))
 *
 * expands to a prototype, a definition, and a tail call into the real symbol.
 * The function pointer is cached per entry point after the first call.
 */

#define GBM_FWD(ret, name, params, args)                 \
    ret name params;                                     \
    ret name params                                     \
    {                                                    \
        typedef ret (*fn_t) params;                      \
        static fn_t real;                                \
        if (!real)                                       \
            real = (fn_t)real_sym(#name);                \
        return real args;                                \
    }

/* Same, for functions returning void (a `return f()` there is a constraint
 * violation in C99, so the call is a plain statement). */
#define GBM_FWD_VOID(name, params, args)                 \
    void name params;                                    \
    void name params                                     \
    {                                                    \
        typedef void (*fn_t) params;                     \
        static fn_t real;                                \
        if (!real)                                       \
            real = (fn_t)real_sym(#name);                \
        real args;                                       \
    }

/* ------------------------------------------------------------------------- */
/* opaque types (owned by the real library; never dereferenced here)          */
/* ------------------------------------------------------------------------- */

struct gbm_device;
struct gbm_bo;
struct gbm_surface;

/* Deprecated handle API. Returns a union by value, which the macros above can
 * express directly as long as we name the union type. 8 bytes on aarch64. */
union gbm_bo_handle {
    void *ptr;
    int32_t s32;
    uint32_t u32;
    int64_t s64;
    uint64_t u64;
};

/* ------------------------------------------------------------------------- */
/* device                                                                     */
/* ------------------------------------------------------------------------- */

GBM_FWD(struct gbm_device *, gbm_create_device,
        (int fd), (fd))
GBM_FWD_VOID(gbm_device_destroy,
        (struct gbm_device *gbm), (gbm))
GBM_FWD(int, gbm_device_get_fd,
        (struct gbm_device *gbm), (gbm))
GBM_FWD(const char *, gbm_device_get_backend_name,
        (struct gbm_device *gbm), (gbm))
GBM_FWD(int, gbm_device_is_format_supported,
        (struct gbm_device *gbm, uint32_t format, uint32_t usage),
        (gbm, format, usage))
GBM_FWD(int, gbm_device_get_format_modifier_plane_count,
        (struct gbm_device *gbm, uint32_t format, uint64_t modifier),
        (gbm, format, modifier))

/* ------------------------------------------------------------------------- */
/* buffers                                                                    */
/* ------------------------------------------------------------------------- */

GBM_FWD(struct gbm_bo *, gbm_bo_create,
        (struct gbm_device *gbm, uint32_t width, uint32_t height,
         uint32_t format, uint32_t flags),
        (gbm, width, height, format, flags))

GBM_FWD(struct gbm_bo *, gbm_bo_create_with_modifiers,
        (struct gbm_device *gbm, uint32_t width, uint32_t height,
         uint32_t format, const uint64_t *modifiers, const unsigned int count),
        (gbm, width, height, format, modifiers, count))

GBM_FWD(struct gbm_bo *, gbm_bo_create_with_modifiers2,
        (struct gbm_device *gbm, uint32_t width, uint32_t height,
         uint32_t format, const uint64_t *modifiers, const unsigned int count,
         uint32_t flags),
        (gbm, width, height, format, modifiers, count, flags))

GBM_FWD_VOID(gbm_bo_destroy,
        (struct gbm_bo *bo), (bo))

GBM_FWD(struct gbm_device *, gbm_bo_get_device,
        (struct gbm_bo *bo), (bo))
GBM_FWD(uint32_t, gbm_bo_get_width,
        (struct gbm_bo *bo), (bo))
GBM_FWD(uint32_t, gbm_bo_get_height,
        (struct gbm_bo *bo), (bo))
GBM_FWD(uint32_t, gbm_bo_get_stride,
        (struct gbm_bo *bo), (bo))
GBM_FWD(uint32_t, gbm_bo_get_format,
        (struct gbm_bo *bo), (bo))
GBM_FWD(uint64_t, gbm_bo_get_modifier,
        (struct gbm_bo *bo), (bo))
GBM_FWD(int, gbm_bo_get_plane_count,
        (struct gbm_bo *bo), (bo))
GBM_FWD(uint32_t, gbm_bo_get_offset,
        (struct gbm_bo *bo, int plane), (bo, plane))
GBM_FWD(uint32_t, gbm_bo_get_stride_for_plane,
        (struct gbm_bo *bo, int plane), (bo, plane))
GBM_FWD(uint32_t, gbm_bo_get_bpp,
        (struct gbm_bo *bo), (bo))
GBM_FWD(int, gbm_bo_get_fd,
        (struct gbm_bo *bo), (bo))
GBM_FWD(int, gbm_bo_get_fd_for_plane,
        (struct gbm_bo *bo, int plane), (bo, plane))

GBM_FWD(union gbm_bo_handle, gbm_bo_get_handle,
        (struct gbm_bo *bo), (bo))
GBM_FWD(union gbm_bo_handle, gbm_bo_get_handle_for_plane,
        (struct gbm_bo *bo, int plane), (bo, plane))

GBM_FWD(int, gbm_bo_write,
        (struct gbm_bo *bo, const void *buf, size_t count), (bo, buf, count))

GBM_FWD(void *, gbm_bo_map,
        (struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
         uint32_t flags, uint32_t *stride, void **map_data),
        (bo, x, y, width, height, flags, stride, map_data))

GBM_FWD_VOID(gbm_bo_unmap,
        (struct gbm_bo *bo, void *map_data), (bo, map_data))

GBM_FWD_VOID(gbm_bo_set_user_data,
        (struct gbm_bo *bo, void *data,
         void (*destroy_user_data)(struct gbm_bo *, void *)),
        (bo, data, destroy_user_data))

GBM_FWD(void *, gbm_bo_get_user_data,
        (struct gbm_bo *bo), (bo))

GBM_FWD(struct gbm_bo *, gbm_bo_import,
        (struct gbm_device *gbm, uint32_t type, void *buffer, uint32_t usage),
        (gbm, type, buffer, usage))

/* ------------------------------------------------------------------------- */
/* surfaces                                                                   */
/* ------------------------------------------------------------------------- */

GBM_FWD(struct gbm_surface *, gbm_surface_create,
        (struct gbm_device *gbm, uint32_t width, uint32_t height,
         uint32_t format, uint32_t flags),
        (gbm, width, height, format, flags))

GBM_FWD(struct gbm_surface *, gbm_surface_create_with_modifiers,
        (struct gbm_device *gbm, uint32_t width, uint32_t height,
         uint32_t format, const uint64_t *modifiers, const unsigned int count),
        (gbm, width, height, format, modifiers, count))

GBM_FWD(struct gbm_surface *, gbm_surface_create_with_modifiers2,
        (struct gbm_device *gbm, uint32_t width, uint32_t height,
         uint32_t format, const uint64_t *modifiers, const unsigned int count,
         uint32_t flags),
        (gbm, width, height, format, modifiers, count, flags))

GBM_FWD_VOID(gbm_surface_destroy,
        (struct gbm_surface *surf), (surf))
GBM_FWD(int, gbm_surface_has_free_buffers,
        (struct gbm_surface *surf), (surf))
GBM_FWD(struct gbm_bo *, gbm_surface_lock_front_buffer,
        (struct gbm_surface *surf), (surf))
GBM_FWD_VOID(gbm_surface_release_buffer,
        (struct gbm_surface *surf, struct gbm_bo *bo), (surf, bo))

/* ------------------------------------------------------------------------- */
/* misc                                                                       */
/* ------------------------------------------------------------------------- */

struct gbm_format_name_desc;
GBM_FWD(char *, gbm_format_get_name,
        (uint32_t gbm_format, struct gbm_format_name_desc *desc), (gbm_format, desc))

/*
 * Optional diagnostic: set GBM_SHIM_VERBOSE=1 to log the resolved real path on
 * first use. Off by default so it never pollutes compositor logs.
 */
__attribute__((constructor)) static void shim_ctor(void)
{
    const char *v = getenv("GBM_SHIM_VERBOSE");
    if (v && v[0] == '1') {
        fprintf(stderr, "libgbm-shim: real library = %s\n", GBM_REAL_LIB);
    }
}
