/*
 * Added for AEmulator Plus, 2026-11-12.
 *
 * hwcomposer.default.so for 32-bit Jelly Bean / KitKat firmware (4.2 - 4.4) that runs on the framebuffer HAL alone.
 *
 * Why it exists. With no hwcomposer module SurfaceFlinger's HWComposer has only the fb HAL, and it starts a software
 * VSyncThread for it. But HWComposer::eventControl() - the one call that switches that thread on - begins with
 * "is this display in mAllocatedDisplayIDs?", and the constructor puts the built-in displays in that set only on its
 * hwc path. With the fb HAL alone the set stays empty, eventControl() answers BAD_INDEX, the fake vsync never runs, the
 * EventThread waits out its whole second and SurfaceFlinger logs "Timed out waiting for hw vsync; faking it" for every
 * frame: a slideshow. Nothing on a real device ever ran this way, so nothing in that code was ever meant to work.
 *
 * What it does. It is the smallest composer a real board would have: HWC 1.1, one built-in display, every layer left
 * to SurfaceFlinger's GLES (prepare() changes nothing), and a vsync thread that ticks at the refresh rate fb0 reports.
 * SurfaceFlinger then runs its ordinary hwc path (displays allocated, vsync through registerProcs/eventControl). Version
 * 1.1 has the framebuffer-target layer, so SurfaceFlinger does the eglSwapBuffers itself, which reaches the screen
 * through the framebuffer window and the fb HAL exactly as before; set() has only the fences to close.
 * This replaces ElfPatch.hwcEventControlWithoutAllocation, a byte patch of libsurfaceflinger.
 *
 * Built by build-zig.sh against the 4.3 contract (hardware/hwcomposer.h, hwcomposer_defs.h). Needs libc only. No 64-bit
 * division and no libgcc helpers: the guest's bionic has none to give.
 */
#include <stddef.h>
#include <stdint.h>

struct hw_module;

extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern int ioctl(int fd, unsigned long req, ...);
extern int pthread_create(long *t, const void *attr, void *(*fn)(void *), void *arg);
struct timespec32 { long tv_sec, tv_nsec; };           /* 32-bit bionic: both fields are long */
extern int clock_gettime(int clk, struct timespec32 *ts);
extern int nanosleep(const struct timespec32 *req, struct timespec32 *rem);   /* clock_nanosleep only came with 5.0 */
/* Added for AEmulator Plus (2026-11-25): the open GL bridge (see set()) needs the gralloc framebuffer device */
extern int __system_property_get(const char *name, char *value);                /* libc */
extern int hw_get_module(const char *id, const struct hw_module **module);      /* libhardware: it loaded this module, so it is there */

#define EXPORT __attribute__((visibility("default")))
#define CLOCK_MONOTONIC 1
#define O_RDONLY 0
#define FBIOGET_VSCREENINFO 0x4600
#define EINVAL_ 22

#define HARDWARE_MODULE_TAG 0x48574d54u               /* 'H','W','M','T' */
#define HARDWARE_DEVICE_TAG 0x48574454u               /* 'H','W','D','T' */
#define HWC_DEVICE_API_VERSION_1_1 0x01010001u        /* (1 << 24) | (1 << 16) | HWC_HEADER_VERSION (1) */
#define HWC_MODULE_API_VERSION_0_1 0x0001u

enum { HWC_BACKGROUND_LAYER_SUPPORTED = 0, HWC_VSYNC_PERIOD = 1, HWC_DISPLAY_TYPES_SUPPORTED = 2 };
enum { HWC_DISPLAY_NO_ATTRIBUTE = 0, HWC_DISPLAY_VSYNC_PERIOD = 1, HWC_DISPLAY_WIDTH = 2, HWC_DISPLAY_HEIGHT = 3,
       HWC_DISPLAY_DPI_X = 4, HWC_DISPLAY_DPI_Y = 5 };
enum { HWC_EVENT_VSYNC = 0 };

struct hw_module;
struct hw_device;
struct hw_module_methods { int (*open)(const struct hw_module *m, const char *id, struct hw_device **dev); };
struct hw_module {                                     /* hardware.h: hw_module_t, 128 bytes in a 32-bit program */
    uint32_t tag;
    uint16_t module_api_version, hal_api_version;
    const char *id, *name, *author;
    struct hw_module_methods *methods;
    void *dso;
    uint32_t reserved[25];
};
struct hw_device {                                     /* hw_device_t, 64 bytes */
    uint32_t tag, version;
    struct hw_module *module;
    uint32_t reserved[12];
    int (*close)(struct hw_device *dev);
};

struct layer {                                         /* hwc_layer_1_t: 96 bytes in a 32-bit program (24 words) */
    int32_t type;
    uint32_t hints, flags;
    const void *handle;
    uint32_t transform;
    int32_t blending;
    int32_t crop[4], frame[4];
    uint32_t visible_n; const void *visible;
    int acquire_fence, release_fence;
    uint8_t plane_alpha, pad[3];
    int32_t reserved[24 - 19];
};
struct contents {                                      /* hwc_display_contents_1_t */
    int retire_fence;
    void *dpy, *sur;
    uint32_t flags;
    size_t n;
    struct layer layers[];
};
struct procs {
    void (*invalidate)(const struct procs *p);
    void (*vsync)(const struct procs *p, int disp, int64_t ts);
    void (*hotplug)(const struct procs *p, int disp, int connected);
};
struct hwc {                                           /* hwc_composer_device_1_t */
    struct hw_device common;
    int (*prepare)(struct hwc *d, size_t n, struct contents **c);
    int (*set)(struct hwc *d, size_t n, struct contents **c);
    int (*event_control)(struct hwc *d, int disp, int event, int enabled);
    int (*blank)(struct hwc *d, int disp, int blank);
    int (*query)(struct hwc *d, int what, int *value);
    void (*register_procs)(struct hwc *d, const struct procs *p);
    void (*dump)(struct hwc *d, char *buf, int len);
    int (*get_configs)(struct hwc *d, int disp, uint32_t *configs, size_t *n);
    int (*get_attributes)(struct hwc *d, int disp, uint32_t config, const uint32_t *attrs, int32_t *values);
    void *reserved_proc[4];
};
_Static_assert(sizeof(struct hw_module) == 128, "hw_module_t");
_Static_assert(sizeof(struct hw_device) == 64, "hw_device_t");
_Static_assert(sizeof(struct layer) == 96, "hwc_layer_1_t");
_Static_assert(__builtin_offsetof(struct contents, layers) == 20, "hwc_display_contents_1_t");

struct fb_var {                                        /* linux/fb.h fb_var_screeninfo (160 bytes) */
    uint32_t xres, yres, xres_virtual, yres_virtual, xoffset, yoffset, bits_per_pixel, grayscale;
    uint32_t color[4][3];                              /* red, green, blue, transp: offset, length, msb_right */
    uint32_t nonstd, activate, height, width, accel_flags;
    uint32_t pixclock, left_margin, right_margin, upper_margin, lower_margin, hsync_len, vsync_len;
    uint32_t sync, vmode, rotate, colorspace, reserved[4];
};
_Static_assert(sizeof(struct fb_var) == 160, "fb_var_screeninfo");

/* hardware/fb.h: framebuffer_device_t as the gralloc module's "fb0" device hands it out. Only post() is used; the float fields are kept as
   plain words (nothing here does arithmetic on them, and the guest's soft-float ABI needs no helper to move them). 4.0 and 4.2 differ only in
   what the words after maxSwapInterval are called (reserved[8] / numFramebuffers + reserved[7]): post() sits at the same offset. */
struct fbdev {
    struct hw_device common;
    uint32_t flags, width, height;
    int32_t stride, format;
    uint32_t xdpi, ydpi, fps;
    int32_t min_swap, max_swap;
    int32_t reserved[8];
    int (*set_swap_interval)(struct fbdev *d, int interval);
    int (*set_update_rect)(struct fbdev *d, int l, int t, int w, int h);
    int (*post)(struct fbdev *d, const void *buffer);
    int (*composition_complete)(struct fbdev *d);
    void (*dump)(struct fbdev *d, char *buf, int len);
    int (*enable_screen)(struct fbdev *d, int enable);
    void *reserved_proc[6];
};
_Static_assert(__builtin_offsetof(struct fbdev, post) == 144, "framebuffer_device_t.post");

#define HWC_FRAMEBUFFER_TARGET 3                       /* hwc_layer_1_t.compositionType of the layer SurfaceFlinger's own GLES frame is in */
#define SYNC_IOC_WAIT 0x40043e00u                      /* _IOW('>', 0, __s32): wait for a sync fence, the argument is the timeout in ms */

#define DEFAULT_PERIOD_NS 16666667

static struct {
    int w, h;
    uint32_t period_ns, xdpi1000, ydpi1000;
    const struct procs *procs;
    volatile int vsync_on, thread_started;
    int post;                                          /* debug.aemu.fbpost: the frame is for this composer to put on the screen (see hwc_set) */
    int fb_tried;
    struct fbdev *fb;                                  /* the gralloc module's framebuffer device, opened by the first frame */
} g;

/* the guest's bionic has no __aeabi_uidiv to give: a plain shift-and-subtract divide, for the few non-constant ones */
static uint32_t udiv(uint32_t n, uint32_t d) {
    uint32_t q = 0, r = 0;
    if (!d) return 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

/* Added for AEmulator Plus (2026-12-03): spoofed physical density, see hwcomposer.c (ro.aemu.dpi_x / ro.aemu.dpi_y, dpi * 1000) */
static uint32_t dpi_prop(const char *name, uint32_t fallback) {
    char v[92]; long n = 0;   /* no "= {0}": that is a memset call, which this guest's import list (build-zig.sh) does not allow; v is read only after a successful get, which NUL-terminates it */
    if (__system_property_get(name, v) <= 0) return fallback;
    for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++) { n = n * 10 + (v[i] - '0'); if (n > 2000000) return fallback; }
    return (n >= 20000 && n <= 1500000) ? (uint32_t)n : fallback;
}
static void read_fb_raw(void);
static void read_fb(void) {
    read_fb_raw();
    g.xdpi1000 = dpi_prop("ro.aemu.dpi_x", g.xdpi1000);
    g.ydpi1000 = dpi_prop("ro.aemu.dpi_y", g.ydpi1000);
}
/* the same numbers the fb HAL derives from fb0, so the two agree on the refresh rate and the density */
static void read_fb_raw(void) {
    g.w = 540; g.h = 960; g.period_ns = DEFAULT_PERIOD_NS; g.xdpi1000 = g.ydpi1000 = 160000;
    int fd = open("/dev/graphics/fb0", O_RDONLY);
    if (fd < 0) fd = open("/dev/fb0", O_RDONLY);
    if (fd < 0) return;
    struct fb_var v;
    for (size_t i = 0; i < sizeof v; i++) ((uint8_t *)&v)[i] = 0;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0 && v.xres && v.yres) {
        g.w = (int)v.xres; g.h = (int)v.yres;
        /* ns per frame = total pixels * pixclock (ps) / 1000; the pixel count is divided first so 32 bits are enough */
        uint32_t pix = (v.upper_margin + v.lower_margin + v.yres) * (v.left_margin + v.right_margin + v.xres);
        uint32_t ns = (pix / 1000u) * v.pixclock + ((pix % 1000u) * v.pixclock) / 1000u;
        if (v.pixclock && ns >= 4000000u && ns <= 100000000u) g.period_ns = ns;   /* 10 - 250 Hz, else keep 60 */
        if (v.width && v.width < 10000 && v.height && v.height < 10000) {
            g.xdpi1000 = udiv(v.xres * 25400u, v.width);             /* mm -> dpi * 1000 */
            g.ydpi1000 = udiv(v.yres * 25400u, v.height);
        }
    }
    close(fd);
}

/* ------------------------------------------------------------------------------------------ vsync */

static void *vsync_thread(void *arg) {
    (void)arg;
    struct timespec32 now;
    long long next = 0;                                /* ns on CLOCK_MONOTONIC */
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long t = (long long)now.tv_sec * 1000000000LL + now.tv_nsec;
        if (!g.vsync_on) {                             /* off: look again in a few ms, costs nothing */
            struct timespec32 s = { 0, 8000000 };
            nanosleep(&s, 0);
            next = 0;
            continue;
        }
        if (!next || next < t - 4LL * g.period_ns) next = t;   /* just switched on, or fell far behind: start from now */
        next += g.period_ns;
        long long wait = next - t;                     /* never more than one period (<= 100 ms) ahead */
        if (wait > 0) {
            struct timespec32 s = { 0, (long)(wait > 999999999LL ? 999999999LL : wait) };
            nanosleep(&s, 0);
        }
        const struct procs *p = g.procs;
        if (g.vsync_on && p && p->vsync) p->vsync(p, 0, next);
    }
    return 0;
}

static void start_thread(void) {
    if (g.thread_started) return;
    g.thread_started = 1;
    long tid;
    if (pthread_create(&tid, 0, vsync_thread, 0) != 0) g.thread_started = 0;
}

/* -------------------------------------------------------------------------------------- the device */

static int hwc_prepare(struct hwc *d, size_t n, struct contents **c) {
    (void)d; (void)n; (void)c;
    return 0;                                          /* every layer stays HWC_FRAMEBUFFER: SurfaceFlinger's GLES draws them */
}

/* The framebuffer device of the gralloc module: what SurfaceFlinger's HWComposer calls post() on when there is no composer or a 1.0 one. */
static struct fbdev *open_fbdev(void) {
    if (g.fb_tried) return g.fb;
    g.fb_tried = 1;
    const struct hw_module *m = 0;
    struct hw_device *dev = 0;
    if (hw_get_module("gralloc", &m) != 0 || !m || !m->methods || !m->methods->open) return 0;
    if (m->methods->open(m, "fb0", &dev) != 0 || !dev) return 0;       /* GRALLOC_HARDWARE_FB0 */
    g.fb = (struct fbdev *)dev;
    return g.fb;
}

static int hwc_set(struct hwc *d, size_t n, struct contents **c) {
    (void)d;
    /* A composer of version 1.1 is what SurfaceFlinger (4.2 - 4.4) hands the finished GLES frame to: its framebuffer window is a buffer queue
       whose consumer calls HWComposer::fbPost(), and with a 1.1 composer that is setFramebufferTarget() + this set(), not the fb HAL's post().
       The engine's closed GL driver wrote the frame to fb0 from inside eglSwapBuffers, so there was nothing to do here. The open bridge fills
       the window's buffer instead (a plain buffer of fb0's layout while fb0 has a single page) and relies on the fb HAL to put it on the
       screen: here that is post() of the gralloc module's fb0 device, which copies it to fb0 (or pans). Only when the VM said so
       (debug.aemu.fbpost): with the closed driver the buffer is empty and a post would blank the frame the driver has just written. */
    struct fbdev *fb = g.post && n >= 1 && c && c[0] ? open_fbdev() : 0;
    for (size_t i = 0; i < n; i++) {
        struct contents *l = c ? c[i] : 0;
        if (!l) continue;
        const void *target = 0;
        for (size_t k = 0; k < l->n; k++) {
            struct layer *y = &l->layers[k];
            if (i == 0 && fb && y->type == HWC_FRAMEBUFFER_TARGET && y->handle) {
                if (y->acquire_fence >= 0) { int ms = 1000; ioctl(y->acquire_fence, SYNC_IOC_WAIT, &ms); }
                target = y->handle;
            }
            if (y->acquire_fence >= 0) { close(y->acquire_fence); y->acquire_fence = -1; }
            y->release_fence = -1;
        }
        if (target) fb->post(fb, target);
        l->retire_fence = -1;       /* everything is already complete (-1) */
    }
    return 0;
}

static int hwc_event_control(struct hwc *d, int disp, int event, int enabled) {
    (void)d;
    if (event != HWC_EVENT_VSYNC || (enabled != 0 && enabled != 1)) return -EINVAL_;
    if (disp != 0) return -EINVAL_;
    g.vsync_on = enabled;
    return 0;
}

static int hwc_blank(struct hwc *d, int disp, int blank) { (void)d; (void)disp; (void)blank; return 0; }

static int hwc_query(struct hwc *d, int what, int *value) {
    (void)d;
    switch (what) {
    case HWC_BACKGROUND_LAYER_SUPPORTED: *value = 0; return 0;
    case HWC_VSYNC_PERIOD: *value = (int)g.period_ns; return 0;
    case HWC_DISPLAY_TYPES_SUPPORTED: *value = 1; return 0;        /* HWC_DISPLAY_PRIMARY_BIT */
    }
    return -EINVAL_;
}

static void hwc_register_procs(struct hwc *d, const struct procs *p) { (void)d; g.procs = p; }

static void hwc_dump(struct hwc *d, char *buf, int len) {
    (void)d;
    static const char s[] = "aemu hwc1fb: HWC 1.1, GLES composition only, software vsync thread\n";
    int i = 0;
    for (; i < len - 1 && s[i]; i++) buf[i] = s[i];
    if (len > 0) buf[i] = 0;
}

static int hwc_get_configs(struct hwc *d, int disp, uint32_t *configs, size_t *n) {
    (void)d;
    if (disp != 0) return -EINVAL_;                    /* no external display */
    if (n && *n >= 1 && configs) { configs[0] = 0; *n = 1; }
    return 0;
}

static int hwc_get_attributes(struct hwc *d, int disp, uint32_t config, const uint32_t *attrs, int32_t *values) {
    (void)d; (void)config;
    if (disp != 0) return -EINVAL_;
    for (int i = 0; attrs[i] != HWC_DISPLAY_NO_ATTRIBUTE; i++) {
        switch (attrs[i]) {
        case HWC_DISPLAY_VSYNC_PERIOD: values[i] = (int32_t)g.period_ns; break;
        case HWC_DISPLAY_WIDTH: values[i] = g.w; break;
        case HWC_DISPLAY_HEIGHT: values[i] = g.h; break;
        case HWC_DISPLAY_DPI_X: values[i] = (int32_t)g.xdpi1000; break;
        case HWC_DISPLAY_DPI_Y: values[i] = (int32_t)g.ydpi1000; break;
        default: values[i] = -1; break;
        }
    }
    return 0;
}

static int hwc_close(struct hw_device *dev) { (void)dev; return 0; }   /* one device for the life of the process; the thread idles */

/* ------------------------------------------------------------------------------------- the module */

static struct hwc the_device;
extern struct hw_module HMI;                           /* HAL_MODULE_INFO_SYM: the symbol hw_get_module() dlsym()s */

static int hwc_open(const struct hw_module *m, const char *id, struct hw_device **dev) {
    (void)m;
    /* "composer" is HWC_HARDWARE_COMPOSER */
    const char want[] = "composer";
    for (int i = 0; i < 9; i++) if (id[i] != want[i]) return -EINVAL_;
    read_fb();
    {   char v[92];
        v[0] = 0;
        g.post = __system_property_get("debug.aemu.fbpost", v) > 0 && v[0] == '1';
    }
    the_device.common.tag = HARDWARE_DEVICE_TAG;
    the_device.common.version = HWC_DEVICE_API_VERSION_1_1;
    the_device.common.module = &HMI;
    the_device.common.close = hwc_close;
    the_device.prepare = hwc_prepare;
    the_device.set = hwc_set;
    the_device.event_control = hwc_event_control;
    the_device.blank = hwc_blank;
    the_device.query = hwc_query;
    the_device.register_procs = hwc_register_procs;
    the_device.dump = hwc_dump;
    the_device.get_configs = hwc_get_configs;
    the_device.get_attributes = hwc_get_attributes;
    start_thread();
    *dev = &the_device.common;
    return 0;
}

static struct hw_module_methods hwc_methods = { hwc_open };

EXPORT struct hw_module HMI = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = HWC_MODULE_API_VERSION_0_1,
    .hal_api_version = 0,
    .id = "hwcomposer",
    .name = "AEmulator framebuffer hwcomposer",
    .author = "AEmulator Plus",
    .methods = &hwc_methods,
};
