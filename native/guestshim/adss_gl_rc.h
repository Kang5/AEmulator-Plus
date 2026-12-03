/*
 * adss_gl_rc.h - the Project A renderControl calls that need a renderer, on the open GL bridge. Added for AEmulator Plus (2026-11-29).
 *
 * What the firmware does (static analysis, see docs/project-a-gpu.md):
 *   gralloc.hyperv  rcAllocGraphicBuffer(sectionHandle64, width, height, halFormat, usage, strideInPixels) -> buffer handle. The section is
 *                   the CPU view of the buffer (0 for GPU only usage); the host keeps the buffer.
 *   libEGL_hyperv   rcCreateWindowSurface / rcCreatePbufferSurface, rcMakeCurrent(ctx, draw, read), rcProduceGraphicBuffer(surface, buffer)
 *                   when it dequeues a window buffer, rcSwapBuffers(surface) when the frame is done
 *   SurfaceFlinger  CompositionSurface: rcCreateCompositionSurface(width, height, flag); for every queued buffer
 *                   rcConsumeGraphicBuffer(compositionSurface, buffer, x): the host (Windows) shows it
 * Here the host is: GLES on the bridge (adss_gl2.h) rendering into the surface, the frame read back at swap into the buffer's memory
 * (shared with every process through a registry: a buffer is a memfd, others reach it as /proc/<pid>/fd/<fd>), and on Consume the buffer is
 * put on the screen (fb0) by the CPU. All render-control payload layouts come from lib_renderControl_enc.so; the meaning of the arguments of
 * Produce / Consume / Alloc / CreateCompositionSurface is read off their callers. Not verified: nothing here ran on a device.
 */
#ifndef ADSS_GL_RC_H
#define ADSS_GL_RC_H
#include "adss_gl2.h"

#define RCX_BUFS 256
#define RCX_SURFS 64
#define RCX_MAGIC 0x41445347u

struct rcx_rec { volatile unsigned id; int pid, fd; unsigned w, h, stride, fmt, size; volatile unsigned frame; };
struct rcx_reg { volatile unsigned magic, next; struct rcx_rec rec[RCX_BUFS]; };

/* what the includer provides */
struct rcx_plat {
    struct rcx_reg *reg;
    int pid;
    void *ctx;
    unsigned char *(*map_fd)(void *c, unsigned id, int pid, int fd, unsigned size);     /* pixels of a registered buffer (cached by the includer, by id) */
    int (*new_store)(void *c, unsigned size);                                           /* a shareable store, fd or -1 */
    int (*section)(void *c, unsigned long long handle, int *fd, unsigned *size);        /* this process' section by handle: 1 found */
    /* the screen */
    unsigned char *fb; unsigned fb_w, fb_h, fb_pitch, fb_bpp, fb_ro, fb_go, fb_bo; unsigned long long posts;
    void (*fb_done)(void *c);
    int (*fb_open)(void *c);                                                             /* maps the screen (once); 0 = no screen */
};

struct rcx_surf { unsigned h, kind, w, hgt, buf; };          /* kind: 1 window, 2 pbuffer, 3 composition */
struct rcx {
    struct rcx_plat *P;
    struct rcx_surf s[RCX_SURFS];
    unsigned next;
    unsigned long long consumed, swapped, stored;
};
struct rcx_chan { struct gl2x x; struct rcx *R; const struct glc_env *env; unsigned cur_ctx, cur_draw; };

static unsigned rcx_bpp(unsigned fmt) { return fmt == 3 ? 3 : fmt == 4 ? 2 : 4; }       /* HAL: 1 RGBA 2 RGBX 3 RGB888 4 RGB565 5 BGRA */

static struct rcx_surf *rcx_surf(struct rcx *R, unsigned h) {
    for (int i = 0; i < RCX_SURFS; i++) if (R->s[i].h == h && R->s[i].kind) return &R->s[i];
    return 0;
}
static struct rcx_surf *rcx_surf_new(struct rcx *R, unsigned kind, unsigned w, unsigned h) {
    for (int i = 0; i < RCX_SURFS; i++) if (!R->s[i].kind) {
        R->s[i].h = 0x2000 + R->next++; R->s[i].kind = kind; R->s[i].w = w; R->s[i].hgt = h; R->s[i].buf = 0;
        return &R->s[i];
    }
    return 0;
}
static struct rcx_rec *rcx_rec(struct rcx_reg *reg, unsigned id) {
    if (!reg || !id) return 0;
    for (int i = 0; i < RCX_BUFS; i++) if (reg->rec[i].id == id) return &reg->rec[i];
    return 0;
}

/* RGBA (R first, top row first, pitch w * 4) into a buffer in its own format */
static void rcx_store(unsigned char *dst, unsigned fmt, unsigned stride, const unsigned char *rgba, unsigned w, unsigned h) {
    unsigned bpp = rcx_bpp(fmt);
    for (unsigned y = 0; y < h; y++) {
        unsigned char *d = dst + (unsigned long)y * stride * bpp;
        const unsigned char *s = rgba + (unsigned long)y * w * 4;
        for (unsigned x = 0; x < w; x++, s += 4) {
            unsigned R = s[0], G = s[1], B = s[2], A = s[3];
            switch (fmt) {
            case 1: d[0] = (unsigned char)R; d[1] = (unsigned char)G; d[2] = (unsigned char)B; d[3] = (unsigned char)A; d += 4; break;
            case 2: d[0] = (unsigned char)R; d[1] = (unsigned char)G; d[2] = (unsigned char)B; d[3] = 0xff; d += 4; break;
            case 3: d[0] = (unsigned char)R; d[1] = (unsigned char)G; d[2] = (unsigned char)B; d += 3; break;
            case 4: { unsigned v = (R >> 3) << 11 | (G >> 2) << 5 | B >> 3; d[0] = (unsigned char)v; d[1] = (unsigned char)(v >> 8); d += 2; break; }
            case 5: d[0] = (unsigned char)B; d[1] = (unsigned char)G; d[2] = (unsigned char)R; d[3] = (unsigned char)A; d += 4; break;
            default: d += 4; break;
            }
        }
    }
}

/* the shim has no division helper: shift and subtract */
static unsigned long long rcx_udiv(unsigned long long a, unsigned long long b) {
    unsigned long long q = 0, r = 0;
    if (!b) return 0;
    for (int i = 63; i >= 0; i--) { r = r << 1 | ((a >> i) & 1); if (r >= b) { r -= b; q |= 1ULL << i; } }
    return q;
}

/* a buffer onto the screen: nearest neighbour to the screen's size (16.16 steps), the screen's own pixel layout */
static void rcx_blit(struct rcx_plat *P, const struct rcx_rec *rc, const unsigned char *src) {
    unsigned bpp = rcx_bpp(rc->fmt), sw = rc->w, sh = rc->h, stride = rc->stride ? rc->stride : rc->w;
    unsigned xstep, ystep, fy;
    if (!P->fb && P->fb_open) P->fb_open(P->ctx);
    if (!P->fb || !sw || !sh || !P->fb_w || !P->fb_h) return;
    xstep = (unsigned)rcx_udiv((unsigned long long)sw << 16, P->fb_w);
    ystep = (unsigned)rcx_udiv((unsigned long long)sh << 16, P->fb_h);
    for (unsigned y = 0, fx0 = 0; y < P->fb_h; y++) {
        const unsigned char *srow;
        unsigned char *drow = P->fb + (unsigned long)y * P->fb_pitch;
        fy = (y * ystep) >> 16; if (fy >= sh) fy = sh - 1;
        srow = src + (unsigned long)fy * stride * bpp;
        fx0 = 0;
        for (unsigned x = 0; x < P->fb_w; x++, fx0 += xstep) {
            unsigned sx = fx0 >> 16;
            const unsigned char *s = srow + (unsigned long)(sx >= sw ? sw - 1 : sx) * bpp;
            unsigned R, G, B;
            switch (rc->fmt) {
            case 4: { unsigned v = s[0] | (unsigned)s[1] << 8; R = (v >> 11) << 3; G = ((v >> 5) & 63) << 2; B = (v & 31) << 3; break; }
            case 5: B = s[0]; G = s[1]; R = s[2]; break;
            default: R = s[0]; G = s[1]; B = s[2]; break;
            }
            if (P->fb_bpp == 16) { unsigned v = (R >> 3) << 11 | (G >> 2) << 5 | B >> 3; drow[0] = (unsigned char)v; drow[1] = (unsigned char)(v >> 8); drow += 2; }
            else {
                unsigned v = R << P->fb_ro | G << P->fb_go | B << P->fb_bo;
                if (P->fb_bpp == 32 && P->fb_ro != 24 && P->fb_go != 24 && P->fb_bo != 24) v |= 0xff000000u;
                drow[0] = (unsigned char)v; drow[1] = (unsigned char)(v >> 8); drow[2] = (unsigned char)(v >> 16);
                if (P->fb_bpp == 32) drow[3] = (unsigned char)(v >> 24);
                drow += P->fb_bpp / 8;
            }
        }
    }
    P->posts++;
    if (P->fb_done) P->fb_done(P->ctx);
}

/* ------------------------------------------------------------------------------------------------- the calls */

static void rcx_size(struct rcx *R, struct rcx_surf *s) {              /* a window surface is as big as the buffer it renders into */
    struct rcx_rec *rc = rcx_rec(R->P->reg, s->buf);
    if (rc && s->kind == 1) { s->w = rc->w; s->hgt = rc->h; }
}

static int rcx_exec(void *vc, unsigned op, const unsigned char *p, unsigned n, int sync, struct glc_reply *r) {
    struct rcx_chan *C = vc;
    struct rcx *R = C->R;
    struct rcx_plat *P = R->P;
    struct br *B = &C->x.br;
    r->n = 0;
    if (op >= 2048 && op < 2048 + GL2_OPS) return gl2x_op(&C->x, C->env, op, p, n, sync, r);
    if (op >= 1024 && op < 1400) {                                   /* GLES 1: no fixed function renderer behind the bridge for this stream */
        static int said; if (said++ < 3 && C->env->log) C->env->log(C->env->ctx, "AdssGL GLES1 call dropped", (long)op, (long)n, p, 0);
        return sync;
    }
    switch (op) {
    case 10008: {                                                    /* rcCreateContext {config, share, glversion} -> host context id */
        unsigned id = 0;
        if (!gl2x_ready(&C->x) || n < 12) { glc_put(r, 0); return 1; }
        br_begin(B, BR_OP_CTX_CREATE, 8); br_put32(B, glc_rd32(p + 4)); br_put32(B, glc_rd32(p + 8) >= 2 ? 2 : 1); br_flush(B);
        id = br_get32(B);
        glc_put(r, id);
        return 1; }
    case 10009:                                                      /* rcDestroyContext {ctx} */
        if (gl2x_ready(&C->x) && n >= 4) { br_begin(B, BR_OP_CTX_DESTROY, 4); br_put32(B, glc_rd32(p)); }
        return 0;
    case 10010: case 10014: {                                        /* rcCreateWindowSurface {config, ?} / rcCreatePbufferSurface {config, w, h} */
        struct rcx_surf *s = rcx_surf_new(R, op == 10010 ? 1 : 2, op == 10014 && n >= 12 ? glc_rd32(p + 4) : P->fb_w, op == 10014 && n >= 12 ? glc_rd32(p + 8) : P->fb_h);
        glc_put(r, s ? s->h : 0);
        return 1; }
    case 10015: {                                                    /* rcEglDestroySurface {surface} */
        struct rcx_surf *s = n >= 4 ? rcx_surf(R, glc_rd32(p)) : 0;
        if (s) { if (gl2x_ready(&C->x)) { br_begin(B, BR_OP_SURF_DESTROY, 4); br_put32(B, s->h); } s->kind = 0; }
        return 0; }
    case 10011: {                                                    /* rcMakeCurrent {ctx, draw, read} -> EGL_TRUE */
        unsigned ctx = n >= 4 ? glc_rd32(p) : 0, draw = n >= 8 ? glc_rd32(p + 4) : 0, ok = 1;
        struct rcx_surf *s = rcx_surf(R, draw);
        if (!gl2x_ready(&C->x)) { glc_put(r, 1); return 1; }
        if (!ctx) { br_begin(B, BR_OP_RELEASE, 0); br_flush(B); br_get32(B); }
        else {
            br_begin(B, BR_OP_MAKE_CURRENT, 20);
            br_put32(B, ctx); br_put32(B, draw); br_put32(B, s ? s->w : P->fb_w); br_put32(B, s ? s->hgt : P->fb_h); br_put32(B, 0);
            br_flush(B); ok = br_get32(B);
        }
        C->cur_ctx = ctx; C->cur_draw = draw;
        glc_put(r, ok ? 1u : 0u);
        return 1; }
    case 10018: {                                                    /* rcProduceGraphicBuffer {surface, buffer}: the next frame of the surface goes into it */
        struct rcx_surf *s = n >= 8 ? rcx_surf(R, glc_rd32(p)) : 0;
        if (s) {
            s->buf = glc_rd32(p + 4);
            rcx_size(R, s);
            if (s->h == C->cur_draw && gl2x_ready(&C->x)) { br_begin(B, BR_OP_SURF_SIZE, 8); br_put32(B, s->w); br_put32(B, s->hgt); }
        }
        glc_put(r, 0);
        return 1; }
    case 10013: {                                                    /* rcSwapBuffers {surface}: read the frame back into the buffer */
        struct rcx_surf *s = n >= 4 ? rcx_surf(R, glc_rd32(p)) : 0;
        struct rcx_rec *rc = s ? rcx_rec(P->reg, s->buf) : 0;
        R->swapped++;
        if (s && s->kind == 1 && rc && gl2x_ready(&C->x) && C->cur_draw == s->h) {
            unsigned w = s->w, h = s->hgt;
            unsigned long len = (unsigned long)w * h * 4;
            unsigned char *px = P->map_fd ? P->map_fd(P->ctx, rc->id, rc->pid, rc->fd, rc->size) : 0;
            if (px && w && h && w <= 8192 && h <= 8192) {
                if (!C->x.arena) { C->x.arena = br_map(GL2X_ARENA); C->x.arena_cap = GL2X_ARENA; }
                if (C->x.arena && len <= C->x.arena_cap) {
                    br_begin(B, BR_OP_SWAP_FMT, 48);
                    br_put32(B, w); br_put32(B, h); br_put32(B, 32); br_put32(B, w * 4);
                    br_put32(B, 0); br_put32(B, 8); br_put32(B, 8); br_put32(B, 8); br_put32(B, 16); br_put32(B, 8); br_put32(B, 24); br_put32(B, 8);
                    br_flush(B);
                    br_get(B, C->x.arena, (unsigned)len);
                    rcx_store(px, rc->fmt, rc->stride ? rc->stride : w, C->x.arena, w < rc->w ? w : rc->w, h < rc->h ? h : rc->h);
                    rc->frame++; R->stored++;
                }
            }
        }
        glc_put(r, 1);
        return 1; }
    case 10016: {                                                    /* rcCreateCompositionSurface {width, height, flag} -> handle */
        struct rcx_surf *s = rcx_surf_new(R, 3, n >= 4 ? glc_rd32(p) : 0, n >= 8 ? glc_rd32(p + 4) : 0);
        glc_put(r, s ? s->h : 0);
        return 1; }
    case 10017: {                                                    /* rcRemoveCompositionSurface {surface} */
        struct rcx_surf *s = n >= 4 ? rcx_surf(R, glc_rd32(p)) : 0;
        if (s) s->kind = 0;
        return 0; }
    case 10019: case 10020: {                                        /* rcConsumeGraphicBuffer {compositionSurface, buffer, x}: show it */
        struct rcx_surf *s = n >= 8 ? rcx_surf(R, glc_rd32(p)) : 0;
        struct rcx_rec *rc = n >= 8 ? rcx_rec(P->reg, glc_rd32(p + 4)) : 0;
        int res = 0;
        R->consumed++;
        if (s) s->buf = glc_rd32(p + 4);
        if (rc && P->map_fd) {
            unsigned char *px = P->map_fd(P->ctx, rc->id, rc->pid, rc->fd, rc->size);
            if (px) rcx_blit(P, rc, px); else res = -1;
        } else res = -1;
        glc_put(r, (unsigned)res);
        return 1; }
    case 10021: {                                                    /* rcAllocGraphicBuffer {section u64, width, height, format, usage, stride} -> handle */
        struct rcx_reg *reg = P->reg;
        unsigned w, h, fmt, stride, size; int fd = -1, i, got = 0; unsigned ssz = 0;
        unsigned long long sec;
        if (n < 28 || !reg) { glc_put(r, 0); return 1; }
        sec = glc_rd64(p); w = glc_rd32(p + 8); h = glc_rd32(p + 12); fmt = glc_rd32(p + 16); stride = glc_rd32(p + 24);
        if (!stride) stride = w;
        size = stride * h * rcx_bpp(fmt);
        if (!w || !h || w > 8192 || h > 8192) { glc_put(r, 0); return 1; }
        if (sec && P->section) got = P->section(P->ctx, sec, &fd, &ssz);
        if (!got || ssz < size) { fd = P->new_store ? P->new_store(P->ctx, size) : -1; }
        if (fd < 0) { glc_put(r, 0); return 1; }
        for (i = 0; i < RCX_BUFS; i++) {
            if (!reg->rec[i].id && __sync_bool_compare_and_swap(&reg->rec[i].id, 0, 0xffffffffu)) {
                unsigned id = __sync_add_and_fetch(&reg->next, 1);
                reg->rec[i].pid = P->pid; reg->rec[i].fd = fd; reg->rec[i].w = w; reg->rec[i].h = h; reg->rec[i].stride = stride;
                reg->rec[i].fmt = fmt; reg->rec[i].size = size; reg->rec[i].frame = 0;
                __sync_synchronize();
                reg->rec[i].id = id;
                glc_put(r, id);
                return 1;
            }
        }
        glc_put(r, 0);
        return 1; }
    case 10022: {                                                    /* rcFreeGraphicBuffer {buffer} */
        struct rcx_rec *rc = n >= 4 ? rcx_rec(P->reg, glc_rd32(p)) : 0;
        if (rc) { rc->id = 0; }
        return 0; }
    case 10012: case 10023:                                          /* commit transaction (no caller in the firmware) / EGLImage target: not implemented */
        if (op == 10023) { glc_put(r, 0); return 1; }
        return 0;
    }
    return -1;
}

static void rcx_flush(void *vc) { struct rcx_chan *C = vc; if (C->x.br.fd > 0 && !C->x.br.dead && C->x.br.n) br_flush(&C->x.br); }
#endif
