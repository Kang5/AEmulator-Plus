/*
 * adss_gl.h - the "GLRender" channel of the Windows 10 Mobile "Project A" image (guest glue; the protocol is in adss_gl_core.h).
 *
 * Added for AEmulator Plus (2026-11-29). Included by adss.h; hooks are called from aemushim.c's ioctl(), close(), epoll_ctl(),
 * epoll_wait(). Nothing in the firmware is patched.
 *
 * Who talks to it: libOpenglSystemCommonHyperv.so (HostConnection -> AppProxyChannelAdssPushBuffer -> AdssOglClient), loaded by
 * libsurfaceflinger.so, libgui.so, libEGL_hyperv.so, gralloc.hyperv.so, hwcomposer.hyperv.so, i.e. by every process that touches
 * graphics. The RAT hands it a channel descriptor named "GLRender" (adss.h: the host proxy has to claim that name, or the RAT
 * answers "the proxy is not registered with the RunningAppTable" and HostConnection::get() fails, which SurfaceFlinger does not survive).
 * On a phone that descriptor is an ADSS driver object; here it is the SEQPACKET end that adss_connect_server() delivered. The firmware
 * then uses it like this (all read off AdssOglClient with tools/armdis.py):
 *
 *   epoll_create + epoll_ctl(ADD, fd, EPOLLPRI)   the host raises EPOLLPRI to answer; a socket never does, so the registration is
 *                                                 redirected to a private pipe (adss_gl_epoll_ctl) and EPOLLIN is turned back into
 *                                                 EPOLLPRI in epoll_wait (adss_gl_epoll_wait)
 *   ioctl 0x220053 {size} -> fd                   create a section (memfd here)
 *   ioctl 0x22005b {fd, size} -> u64 handle       register it with the host; the 0x8000 byte one is the command buffer
 *   ioctl 0x22005f {u64}                          unregister
 *   ioctl 0x220037 {addr, size, mode} -> u64      share guest memory with the host (handle); 0x22003b {u64} unshares
 *   ioctl 0x220067                                wake the host            ioctl 0x22006b   clear the signal
 *   mmap(section) ; write(fd, {0, pad, handle})   the token that tells the host which section is the command buffer
 *
 * The host is a thread of the SAME process here (one per process, created on the first command buffer): it maps the section
 * itself, consumes the ring and answers the renderControl commands (adss_gl_core.h). Nothing is drawn yet: GL commands are consumed
 * and dropped, EGL configs/versions/strings and framebuffer parameters are real enough for SurfaceFlinger, HWC, gralloc and EGL to
 * initialise. The first calls of every command are logged (tag AdssHost, "AdssGL ..."), which is what the composition work needs.
 */
#ifndef ADSS_GL_H
#define ADSS_GL_H
__attribute__((naked, noinline)) static long adss_sys6(long n, long a, long b, long c, long d, long e, long f) {
    __asm__ volatile(
        "push {r4, r5, r7}; mov r7, r0; mov r0, r1; mov r1, r2; mov r2, r3;"
        "ldr r3, [sp, #12]; ldr r4, [sp, #16]; ldr r5, [sp, #20]; svc #0; pop {r4, r5, r7}; bx lr");
}

/* the bridge client's I/O (adss_br.h) on raw system calls: EINTR is retried, a peer that went away must not raise SIGPIPE */
#define BR_PLAT 1
static int br_connect(const char *path) {
    struct { unsigned short fam; char p[108]; } a;
    unsigned i = 0;
    long fd;
    for (i = 0; i < sizeof a; i++) ((char *)&a)[i] = 0;
    a.fam = 1;
    for (i = 0; path[i] && i < 107; i++) a.p[i] = path[i];
    fd = sys3(281 /* socket */, 1 /* AF_UNIX */, 1 /* SOCK_STREAM */ | 02000000 /* SOCK_CLOEXEC */, 0);
    if (fd < 0) return -1;
    if (sys3(283 /* connect */, fd, (long)&a, 2 + i + 1) < 0) { sys3(6, fd, 0, 0); return -1; }
    return (int)fd;
}
static long br_write(int fd, const void *p, unsigned n) { long r; do r = adss_sys6(290 /* sendto */, fd, (long)p, n, 0x4000 /* MSG_NOSIGNAL */, 0, 0); while (r == -4); return r; }
static long br_read(int fd, void *p, unsigned n) { long r; do r = sys3(3, fd, (long)p, n); while (r == -4); return r; }
static void br_close(int fd) { sys3(6, fd, 0, 0); }
static void *br_map(unsigned n) { long m = adss_sys6(192 /* mmap2 */, 0, n, 3, 0x22 /* MAP_PRIVATE | MAP_ANONYMOUS */, -1, 0); return (unsigned long)m > (unsigned long)-4096 ? 0 : (void *)m; }
#include "adss_gl_rc.h"

#define ADSS_GL_IOC_SHARE    0x220037u
#define ADSS_GL_IOC_UNSHARE  0x22003bu
#define ADSS_GL_IOC_SECTION  0x220053u
#define ADSS_GL_IOC_REGISTER 0x22005bu
#define ADSS_GL_IOC_UNREG    0x22005fu
#define ADSS_GL_IOC_SIGNAL   0x220067u
#define ADSS_GL_IOC_CLEAR    0x22006bu

#define ADSS_GL_CH 16
#define ADSS_GL_SEC 64
#define ADSS_GL_SHR 128
#define ADSS_GL_RING 0x8000u

struct adss_gl_chan {
    volatile int used, fd, epfd, has_ring;
    int sig[2], wake[2];                       /* host -> guest EPOLLPRI stand-in, guest -> host wake */
    unsigned long long ring_handle;
    struct glc g;
    struct glc_env env;
    struct rcx_chan x;
};
struct adss_gl_sec { volatile int used, chan; int fd; unsigned size; unsigned long long handle; unsigned char *map; };
struct adss_gl_shr { volatile int used; unsigned long long handle; unsigned addr, size; };
struct adss_gl_epe { unsigned events, pad; unsigned long long data; };           /* ARM EABI: not packed */

static struct adss_gl_chan g_glch[ADSS_GL_CH];
static struct adss_gl_sec g_glsec[ADSS_GL_SEC];
static struct adss_gl_shr g_glshr[ADSS_GL_SHR];
static volatile int g_gl_nchan, g_gl_started, g_gl_pid;
static unsigned long long g_gl_handle = 0x1000;
static int g_gl_ctl_r = -1, g_gl_ctl_w = -1;
static struct glc_env g_gl_env;
static char g_gl_stack[131072] __attribute__((aligned(16)));
static struct rcx g_rcx;
static struct rcx_plat g_rcxp;

static void adss_gl_log(void *ctx, const char *what, long a, long b, const unsigned char *hex, int n) {
    char m[96]; int i = 0; const char *t = what[0] == 'A' && what[1] == 'd' && what[2] == 's' && what[3] == 's' ? "" : "AdssGL ";
    (void)ctx;
    while (*t) m[i++] = *t++;
    while (*what && i < 90) m[i++] = *what++;
    m[i] = 0;
    adss_log(m, a, b, hex, n);
}
static unsigned char *adss_gl_share_ptr(void *ctx, unsigned long long h, unsigned n) {
    (void)ctx;
    for (int i = 0; i < ADSS_GL_SHR; i++)
        if (g_glshr[i].used && g_glshr[i].handle == h) return n <= g_glshr[i].size ? (unsigned char *)(unsigned long)g_glshr[i].addr : 0;
    return 0;
}


/* ----------------------------------------------------------------------------------- platform of the executor (adss_gl_rc.h) */

static struct { unsigned id; unsigned char *base; unsigned size; } g_gl_views[64];
static int g_gl_fbfd = -1;
static unsigned g_gl_fbvar[40];

static void adss_gl_utoa(char **o, unsigned v) { char t[12]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) *(*o)++ = t[--n]; }

/* pixels of a graphic buffer: this process' own memfd, or another process' as /proc/<pid>/fd/<fd> (cached per buffer id) */
static unsigned char *adss_gl_map_buf(void *c, unsigned id, int pid, int fd, unsigned size) {
    int slot = -1, use = fd, opened = -1;
    long m;
    (void)c;
    for (int i = 0; i < 64; i++) if (g_gl_views[i].id == id) return g_gl_views[i].base;
    for (int i = 0; i < 64 && slot < 0; i++) if (!g_gl_views[i].id) slot = i;
    if (slot < 0) { slot = (int)(id % 64); sys3(91, (long)g_gl_views[slot].base, g_gl_views[slot].size, 0); g_gl_views[slot].id = 0; }
    if (pid != g_gl_pid) {
        char path[40], *o = path; const char *a = "/proc/";
        while (*a) *o++ = *a++;
        adss_gl_utoa(&o, (unsigned)pid); a = "/fd/"; while (*a) *o++ = *a++;
        adss_gl_utoa(&o, (unsigned)fd); *o = 0;
        opened = (int)sys3(5, (long)path, 2 /* O_RDWR */ | 02000000, 0);
        if (opened < 0) { static int said; if (said++ < 4) adss_log("AdssGL cannot open another process' buffer", pid, fd, 0, 0); return 0; }
        use = opened;
    }
    m = adss_sys6(192, 0, size, 3, 1, use, 0);
    if (opened >= 0) sys3(6, opened, 0, 0);
    if ((unsigned long)m > (unsigned long)-4096) return 0;
    g_gl_views[slot].id = id; g_gl_views[slot].base = (unsigned char *)m; g_gl_views[slot].size = size;
    return (unsigned char *)m;
}
static int adss_gl_new_store(void *c, unsigned size) {
    long m = sys3(385 /* memfd_create */, (long)"adss-buffer", 0, 0);
    (void)c;
    if (m < 0) return -1;
    if (sys3(93 /* ftruncate */, m, size, 0) < 0) { sys3(6, m, 0, 0); return -1; }
    return (int)m;
}
static int adss_gl_section(void *c, unsigned long long h, int *fd, unsigned *size) {
    (void)c;
    for (int i = 0; i < ADSS_GL_SEC; i++) if (g_glsec[i].used && g_glsec[i].handle == h) { *fd = g_glsec[i].fd; *size = g_glsec[i].size; return 1; }
    return 0;
}
/* the screen: /dev/graphics/fb0 (FBIOGET_VSCREENINFO 0x4600, FBIOGET_FSCREENINFO 0x4602) */
static int adss_gl_fb_open(void *c) {
    unsigned fix[24]; long fd, m; (void)c;
    if (g_rcxp.fb) return 1;
    if (g_gl_fbfd < 0) {
        fd = sys3(5, (long)"/dev/graphics/fb0", 2 | 02000000, 0);
        if (fd < 0) fd = sys3(5, (long)"/dev/fb0", 2 | 02000000, 0);
        if (fd < 0) return 0;
        g_gl_fbfd = (int)fd;
    }
    if (sys3(54, g_gl_fbfd, 0x4600, (long)g_gl_fbvar) != 0 || sys3(54, g_gl_fbfd, 0x4602, (long)fix) != 0) return 0;
    if (!g_gl_fbvar[0] || !g_gl_fbvar[1] || !fix[11]) return 0;
    m = adss_sys6(192, 0, fix[11] * g_gl_fbvar[3] > fix[5] ? fix[5] : fix[11] * g_gl_fbvar[3], 3, 1, g_gl_fbfd, 0);
    if ((unsigned long)m > (unsigned long)-4096) return 0;
    g_rcxp.fb_w = g_gl_fbvar[0]; g_rcxp.fb_h = g_gl_fbvar[1]; g_rcxp.fb_pitch = fix[11]; g_rcxp.fb_bpp = g_gl_fbvar[6];
    g_rcxp.fb_ro = g_gl_fbvar[8]; g_rcxp.fb_go = g_gl_fbvar[11]; g_rcxp.fb_bo = g_gl_fbvar[14];
    g_rcxp.fb = (unsigned char *)m;
    adss_log("AdssGL screen", g_rcxp.fb_w, g_rcxp.fb_h, 0, 0);
    return 1;
}
static void adss_gl_fb_done(void *c) { (void)c; if (g_gl_fbfd >= 0) { g_gl_fbvar[5] = 0; sys3(54, g_gl_fbfd, 0x4606 /* FBIOPAN_DISPLAY */, (long)g_gl_fbvar); } }

/* the registry of graphic buffers, one file all graphics processes map: a buffer id is global, its pixels are somebody's memfd */
static int adss_gl_plat_init(void) {
    long fd, m;
    struct rcx_reg *reg;
    if (g_rcxp.reg) return 0;
    fd = sys3(5, (long)"/dev/aemu_adssgl", 2 | 0100 | 02000000, 0666);
    if (fd < 0) fd = sys3(5, (long)"/data/local/tmp/.aemu_adssgl", 2 | 0100 | 02000000, 0666);
    if (fd < 0) return -1;
    sys3(93, fd, sizeof(struct rcx_reg), 0);
    m = adss_sys6(192, 0, sizeof(struct rcx_reg), 3, 1, fd, 0);
    sys3(6, fd, 0, 0);
    if ((unsigned long)m > (unsigned long)-4096) return -1;
    reg = (struct rcx_reg *)m;
    if (__sync_bool_compare_and_swap(&reg->magic, 0, 1)) { reg->next = 0x100; __sync_synchronize(); reg->magic = RCX_MAGIC; }
    else { for (int i = 0; i < 2000 && reg->magic != RCX_MAGIC; i++) sys3(158 /* sched_yield */, 0, 0, 0); if (reg->magic != RCX_MAGIC) { reg->next = 0x100; reg->magic = RCX_MAGIC; } }
    g_rcxp.reg = reg; g_rcxp.pid = g_gl_pid; g_rcxp.map_fd = adss_gl_map_buf; g_rcxp.new_store = adss_gl_new_store; g_rcxp.section = adss_gl_section;
    g_rcxp.fb_open = adss_gl_fb_open; g_rcxp.fb_done = adss_gl_fb_done;
    g_rcx.P = &g_rcxp;
    return 0;
}

/* a fork child must not drive its parent's channels: forget everything inherited (the descriptors stay, the pages are shared with the
 * parent, the new process builds its own HostConnection) */
static void adss_gl_check_pid(void) {
    int pid = (int)sys3(20 /* getpid */, 0, 0, 0);
    if (g_gl_pid && g_gl_pid != pid) {
        for (int i = 0; i < ADSS_GL_CH; i++) g_glch[i].used = 0;
        for (int i = 0; i < ADSS_GL_SEC; i++) g_glsec[i].used = 0;
        for (int i = 0; i < ADSS_GL_SHR; i++) g_glshr[i].used = 0;
        g_gl_nchan = 0; g_gl_started = 0; g_gl_ctl_r = g_gl_ctl_w = -1;
    }
    g_gl_pid = pid;
    if (g_rcxp.reg && g_rcxp.pid != pid) { g_rcxp.pid = pid; g_rcxp.fb = 0; g_gl_fbfd = -1; for (int i = 0; i < 64; i++) g_gl_views[i].id = 0; }
}

static struct adss_gl_chan *adss_gl_chan_by_fd(int fd) {
    for (int i = 0; i < ADSS_GL_CH; i++) if (g_glch[i].used && g_glch[i].fd == fd) return &g_glch[i];
    return 0;
}

/* ----------------------------------------------------------------------------------------------- the host thread */

static void adss_gl_host_main(void) {
    unsigned long long all = ~0ULL;
    struct adss_pollfd pf[ADSS_GL_CH + 1];
    int idx[ADSS_GL_CH + 1];
    char junk[64];
    sys4(175 /* rt_sigprocmask */, 0 /* SIG_BLOCK */, (long)&all, 0, 8);
    adss_log("AdssGL host thread up", 0, 0, 0, 0);
    for (;;) {
        int n = 1;
        pf[0].fd = g_gl_ctl_r; pf[0].events = 1; pf[0].revents = 0; idx[0] = -1;
        adss_lock();
        for (int i = 0; i < ADSS_GL_CH; i++) {
            struct adss_gl_chan *c = &g_glch[i];
            int replied = 0;
            if (!c->used || !c->has_ring) continue;
            glc_process(&c->g, &c->env, &replied);
            if (replied) sys3(4, c->sig[1], (long)"x", 1);          /* EPOLLPRI for the client's WaitForServer */
            glc_wr32(c->g.base + 4, 1);                              /* going to sleep: EndSend() wakes us from now on... */
            __sync_synchronize();
            glc_process(&c->g, &c->env, &replied);                /* ...and whatever slipped in meanwhile */
            if (replied) sys3(4, c->sig[1], (long)"x", 1);
            pf[n].fd = c->wake[0]; pf[n].events = 1; pf[n].revents = 0; idx[n] = i; n++;
        }
        adss_unlock();
        sys3(168 /* poll */, (long)pf, n, -1);
        if (pf[0].revents) sys3(3, g_gl_ctl_r, (long)junk, sizeof junk);
        adss_lock();
        for (int k = 1; k < n; k++) {
            struct adss_gl_chan *c = &g_glch[idx[k]];
            if (!c->used) continue;
            if (pf[k].revents) while (sys3(3, c->wake[0], (long)junk, sizeof junk) > 0) {}
            if (c->has_ring) glc_wr32(c->g.base + 4, 0);
        }
        adss_unlock();
    }
}

/* The environment every channel gets a copy of (callbacks, real screen size). It must be complete BEFORE the first channel copies it
 * (ADSS_GL_IOC_REGISTER does that when the command buffer is registered, which is before the host thread is started): the first
 * channel of a process used to get width = height = dpi = 0 and no log/share callbacks, so hwcomposer.hyperv read 0 for the display
 * attributes ("Invalid value 0 obtained from attribute 2..5") and SurfaceFlinger created a 1 x 1 display. */
static volatile int g_gl_env_ready;
static void adss_gl_env_init(void) {
    if (g_gl_env_ready) return;
    g_gl_env.share_ptr = adss_gl_share_ptr; g_gl_env.log = adss_gl_log; g_gl_env.ctx = 0;
    { /* the real display size, when fb0 is there: FBIOGET_VSCREENINFO */
        unsigned v[40]; long fd = sys3(5, (long)"/dev/graphics/fb0", 2 /* O_RDWR */ | 02000000, 0);
        g_gl_env.width = 720; g_gl_env.height = 1280;
        if (fd >= 0) {
            if (sys3(54 /* ioctl */, fd, 0x4600, (long)v) == 0 && v[0] > 0 && v[1] > 0 && v[0] < 8192 && v[1] < 8192) { g_gl_env.width = (int)v[0]; g_gl_env.height = (int)v[1]; }
            sys3(6, fd, 0, 0);
        }
        { int s = g_gl_env.width < g_gl_env.height ? g_gl_env.width : g_gl_env.height;
          g_gl_env.dpi = s >= 1000 ? 480 : s >= 700 ? 320 : s >= 480 ? 240 : 160; }
    }
    __sync_synchronize();
    g_gl_env_ready = 1;
}

static int adss_gl_host_start(void) {
    int w[2], ok = 0;
    if (g_gl_started) return 0;
    if (sys3(359 /* pipe2 */, (long)w, 02000000 | 04000, 0) != 0) return -1;
    g_gl_ctl_r = w[0]; g_gl_ctl_w = w[1];
    adss_gl_env_init();
    adss_gl_plat_init();
    g_rcxp.fb_w = (unsigned)g_gl_env.width; g_rcxp.fb_h = (unsigned)g_gl_env.height;
    { long ct = adss_clone(0x50f00, g_gl_stack + sizeof g_gl_stack, adss_gl_host_main);
      if (ct > 0) { g_gl_started = 1; ok = 1; } else { sys3(6, w[0], 0, 0); sys3(6, w[1], 0, 0); g_gl_ctl_r = g_gl_ctl_w = -1; } }
    return ok ? 0 : -1;
}
static void adss_gl_poke(void) { if (g_gl_ctl_w >= 0) sys3(4, g_gl_ctl_w, (long)"x", 1); }

/* ------------------------------------------------------------------------------------------------- guest hooks */

/* epoll_ctl(ADD, fd, EPOLLPRI) on a SEQPACKET socket is AdssOglClient's constructor: raw result, -4096 = not ours */
static long adss_gl_epoll_ctl(int epfd, int op, int fd, void *ev) {
    struct adss_gl_epe *e = (struct adss_gl_epe *)ev;
    struct adss_gl_chan *c = 0;
    int type = 0; unsigned tl = sizeof type;
    if (op != 1 /* EPOLL_CTL_ADD */ || !e || e->events != 2 /* EPOLLPRI only */) return -4096;
    if (sys5(295 /* getsockopt */, fd, 1, 3 /* SO_TYPE */, (long)&type, (long)&tl) < 0 || type != 5 /* SEQPACKET */) return -4096;
    adss_gl_check_pid();
    adss_lock();
    for (int i = 0; i < ADSS_GL_CH && !c; i++) if (!g_glch[i].used) c = &g_glch[i];
    if (!c) { adss_unlock(); return -4096; }
    {
        struct adss_gl_epe re = *e;
        unsigned char *z = (unsigned char *)c;
        for (unsigned i = 0; i < sizeof *c; i++) z[i] = 0;
        if (sys3(359, (long)c->sig, 02000000 | 04000, 0) != 0) { adss_unlock(); return -4096; }
        if (sys3(359, (long)c->wake, 02000000 | 04000, 0) != 0) { sys3(6, c->sig[0], 0, 0); sys3(6, c->sig[1], 0, 0); adss_unlock(); return -4096; }
        re.events = 1;                                           /* EPOLLIN on the private pipe stands for EPOLLPRI */
        { long r = sys4(251 /* epoll_ctl */, epfd, 1, c->sig[0], (long)&re);
          if (r < 0) { sys3(6, c->sig[0], 0, 0); sys3(6, c->sig[1], 0, 0); sys3(6, c->wake[0], 0, 0); sys3(6, c->wake[1], 0, 0); adss_unlock(); return r; } }
        c->fd = fd; c->epfd = epfd; c->used = 1;
        g_gl_nchan++;
    }
    adss_unlock();
    adss_log("AdssGL channel", fd, epfd, 0, 0);
    return 0;
}

/* epoll_wait: pipe readiness of a channel becomes EPOLLPRI; returns -4096 when no channel exists (the caller does the plain call) */
static long adss_gl_epoll_wait(int epfd, void *evs, int max, int timeout) {
    long r;
    struct adss_gl_epe *e = (struct adss_gl_epe *)evs;
    if (!g_gl_nchan) return -4096;
    r = sys4(252 /* epoll_wait */, epfd, (long)evs, max, timeout);
    for (long i = 0; i < r; i++) {
        if (e[i].events != 1) continue;
        for (int k = 0; k < ADSS_GL_CH; k++)
            if (g_glch[k].used && g_glch[k].epfd == epfd && (unsigned)g_glch[k].fd == (unsigned)e[i].data) { e[i].events = 2; break; }
    }
    return r;
}

static void adss_gl_closed(int fd) {
    struct adss_gl_chan *c;
    if (!g_gl_nchan) return;
    adss_lock();
    c = adss_gl_chan_by_fd(fd);
    if (c) {
        c->used = 0; c->has_ring = 0; g_gl_nchan--;
        if (c->x.x.br.fd > 0) sys3(6, c->x.x.br.fd, 0, 0);
        if (c->x.x.br.buf) sys3(91, (long)c->x.x.br.buf, c->x.x.br.cap, 0);
        if (c->x.x.arena) sys3(91, (long)c->x.x.arena, c->x.x.arena_cap, 0);
        sys3(6, c->sig[0], 0, 0); sys3(6, c->sig[1], 0, 0); sys3(6, c->wake[0], 0, 0); sys3(6, c->wake[1], 0, 0);
        for (int i = 0; i < ADSS_GL_SEC; i++)
            if (g_glsec[i].used && g_glsec[i].map && g_glsec[i].chan == (int)(c - g_glch)) { sys3(91 /* munmap */, (long)g_glsec[i].map, g_glsec[i].size, 0); g_glsec[i].used = 0; }
    }
    adss_unlock();
    if (c) adss_gl_poke();
}

/* ioctl on a channel descriptor; -4096 = not a channel */
static long adss_gl_ioctl(int fd, unsigned req, void *arg) {
    unsigned *a = (unsigned *)arg;
    struct adss_gl_chan *c;
    long r = 0;
    if (!g_gl_nchan || (req >> 16) != 0x22) return -4096;
    adss_gl_check_pid();
    c = adss_gl_chan_by_fd(fd);
    if (!c) return -4096;
    switch (req) {
    case ADSS_GL_IOC_SECTION: {                                  /* {size} -> fd */
        long m;
        if (!a || !a[0] || a[0] > (64u << 20)) return -22;
        m = sys3(385 /* memfd_create */, (long)"adss-section", 0, 0);
        if (m < 0) return m;
        r = sys3(93 /* ftruncate */, m, a[0], 0);
        if (r < 0) { sys3(6, m, 0, 0); return r; }
        a[0] = (unsigned)m;
        return 0; }
    case ADSS_GL_IOC_REGISTER: {                                 /* {fd, size} -> u64 handle */
        int sfd, slot = -1; unsigned size;
        unsigned char *map;
        if (!a) return -22;
        sfd = (int)a[0]; size = a[1];
        if (!size || size > (64u << 20)) return -22;
        if (size == ADSS_GL_RING) adss_gl_env_init();            /* before the lock: the channel copies g_gl_env below */
        { long m = adss_sys6(192 /* mmap2 */, 0, size, 3, 1 /* MAP_SHARED */, sfd, 0);
          if ((unsigned long)m > (unsigned long)-4096) return m;
          map = (unsigned char *)m; }
        adss_lock();
        for (int i = 0; i < ADSS_GL_SEC; i++) if (!g_glsec[i].used) { slot = i; break; }
        if (slot < 0) { adss_unlock(); sys3(91, (long)map, size, 0); return -24; }
        g_glsec[slot].fd = sfd; g_glsec[slot].size = size; g_glsec[slot].map = map; g_glsec[slot].chan = (int)(c - g_glch);
        g_glsec[slot].handle = ++g_gl_handle; g_glsec[slot].used = 1;
        if (size == ADSS_GL_RING && !c->has_ring) {              /* AllocateCommandBuffer's section */
            glc_init(&c->g, map, size);
            c->env = g_gl_env; c->env.exec = rcx_exec; c->env.flush = rcx_flush; c->env.ctx = &c->x;
            { unsigned char *z = (unsigned char *)&c->x; for (unsigned zi = 0; zi < sizeof c->x; zi++) z[zi] = 0; }
            c->x.R = &g_rcx; c->x.env = &c->env;
            c->ring_handle = g_glsec[slot].handle;
            c->has_ring = 1;
        }
        { unsigned long long h = g_glsec[slot].handle; a[0] = (unsigned)h; a[1] = (unsigned)(h >> 32); }
        adss_unlock();
        if (size == ADSS_GL_RING) { adss_gl_host_start(); adss_gl_poke(); adss_log("AdssGL command buffer", fd, size, 0, 0); }
        return 0; }
    case ADSS_GL_IOC_UNREG: {                                    /* {u64} */
        unsigned long long h;
        if (!a) return -22;
        h = a[0] | (unsigned long long)a[1] << 32;
        adss_lock();
        for (int i = 0; i < ADSS_GL_SEC; i++)
            if (g_glsec[i].used && g_glsec[i].handle == h) {
                if (c->has_ring && c->ring_handle == h) c->has_ring = 0;
                sys3(91, (long)g_glsec[i].map, g_glsec[i].size, 0);
                g_glsec[i].used = 0;
            }
        adss_unlock();
        return 0; }
    case ADSS_GL_IOC_SHARE: {                                    /* {addr, size, mode} -> u64 handle */
        int slot = -1;
        if (!a) return -22;
        adss_lock();
        for (int i = 0; i < ADSS_GL_SHR; i++) if (!g_glshr[i].used) { slot = i; break; }
        if (slot < 0) { adss_unlock(); return -24; }
        g_glshr[slot].addr = a[0]; g_glshr[slot].size = a[1]; g_glshr[slot].handle = ++g_gl_handle; g_glshr[slot].used = 1;
        { unsigned long long h = g_glshr[slot].handle; a[0] = (unsigned)h; a[1] = (unsigned)(h >> 32); }
        adss_unlock();
        return 0; }
    case ADSS_GL_IOC_UNSHARE: {
        unsigned long long h;
        if (!a) return -22;
        h = a[0] | (unsigned long long)a[1] << 32;
        adss_lock();
        for (int i = 0; i < ADSS_GL_SHR; i++) if (g_glshr[i].used && g_glshr[i].handle == h) g_glshr[i].used = 0;
        adss_unlock();
        return 0; }
    case ADSS_GL_IOC_SIGNAL:
        sys3(4, c->wake[1], (long)"x", 1);
        return 0;
    case ADSS_GL_IOC_CLEAR: {
        char junk[16];
        while (sys3(3, c->sig[0], (long)junk, sizeof junk) > 0) {}
        return 0; }
    }
    return -4096;
}
#endif /* ADSS_GL_H */
