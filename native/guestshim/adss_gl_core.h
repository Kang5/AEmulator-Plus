/*
 * adss_gl_core.h - host side of the Windows 10 Mobile "Project A" graphics channel ("GLRender"), portable part.
 *
 * Added for AEmulator Plus (2026-11-29). No system calls in here: adss_gl.h (guest glue) and tests/adss_gl_test.c include it.
 *
 * Everything below was read off the firmware with static analysis only (libOpenglSystemCommonHyperv.so: AdssOglClient,
 * lib_renderControl_enc.so: the rc*_enc encoders and SharedPointer; tools/armdis.py, tools/extract_ops.py).
 *
 * SHARED COMMAND BUFFER (one section per channel, 0x8000 bytes, AdssOglClient::AllocateCommandBuffer):
 *
 *   0x0000 u32  server read offset      owned by the host; the client's sync loop waits until it equals the write offset
 *   0x0004 u32  host-sleeping flag      host sets it before it blocks; EndSend() rings WakeServer when it is non-zero
 *   0x0008 u32  result length           bytes valid at 0x000c (ReadResult reads from 0x000c + position)
 *   0x000c      result area             0xff4 bytes (AdssOglClient::MaxResultSize)
 *   0x1000 u32  client write offset     published by EndSend() after the command was written
 *   0x1004 u32  command ring size       = section size - 0x1008
 *   0x1008      command ring            entries {u32 payloadSize, u32 opcode | (sync << 31), payload...}, 8-byte aligned,
 *                                       entry length = (payloadSize + 0xf) & ~7. When the next entry does not fit at the end,
 *                                       the client writes {remaining - 8, 0xffffffff}, publishes write offset 0 and the host
 *                                       continues at offset 0.
 *   sync commands: the client rings WakeServer (ioctl 0x220067), then epoll_waits for EPOLLPRI on the channel (the host
 *   signals), ioctl 0x22006b clears the signal; it loops until read offset == write offset.
 *
 * renderControl commands (opcodes 10000..10023, payload layouts from the encoders; replies are written to the result area
 * in the order the encoder calls ReadResult):
 *   a "SharedPointer" inside a payload is {u32 size, u8 mapped, pad[3], u64 handle | inline data from +8}; an out-pointer that
 *   is not mapped comes back inline in the result area right after the int result, a mapped one is written through the
 *   handle (ShareMemory, ioctl 0x220037) into guest memory.
 */
#ifndef ADSS_GL_CORE_H
#define ADSS_GL_CORE_H

#define GLC_RING_OFF   0x1008u
#define GLC_RESULT_MAX 0xff4u

#define GLC_ATTRIBS 16
#define GLC_CONFIGS 2

struct glc_reply { unsigned char b[GLC_RESULT_MAX]; unsigned n; };

struct glc_env {
    int width, height, dpi;
    /* guest memory behind a ShareMemory handle: pointer valid for n bytes or 0 */
    unsigned char *(*share_ptr)(void *ctx, unsigned long long handle, unsigned n);
    void (*log)(void *ctx, const char *what, long a, long b, const unsigned char *hex, int n);
    void (*flush)(void *ctx);            /* the ring is drained: push what was buffered to the renderer */
    /* first look at every command: GL calls and the render-control calls that need a renderer. Returns -1: not handled (the stand-in answers
     * below), else 0 / 1: handled, 1 = the client waits (its answer is in r). */
    int (*exec)(void *ctx, unsigned op, const unsigned char *p, unsigned n, int sync, struct glc_reply *r);
    void *ctx;
};

struct glc {
    unsigned char *base;      /* the mapped command buffer */
    unsigned size;            /* section size */
    unsigned rd;              /* read offset inside the ring */
    unsigned next;            /* next handle */
    unsigned seen[24];        /* how often each opcode was logged */
    unsigned long long cmds;
};

static unsigned glc_rd32(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24; }
static void glc_wr32(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }
static unsigned long long glc_rd64(const unsigned char *p) { return glc_rd32(p) | (unsigned long long)glc_rd32(p + 4) << 32; }
static void glc_copy(unsigned char *d, const unsigned char *s, unsigned n) { while (n--) *d++ = *s++; }
static unsigned glc_slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }

static void glc_init(struct glc *g, unsigned char *base, unsigned size) {
    unsigned char *p = (unsigned char *)g;
    for (unsigned i = 0; i < sizeof *g; i++) p[i] = 0;
    g->base = base; g->size = size; g->next = 0x100;
}
static unsigned glc_ring_size(const struct glc *g) { return glc_rd32(g->base + 0x1004); }

/* ------------------------------------------------------------------------------------------------- EGL configs */

static const unsigned glc_attr_ids[GLC_ATTRIBS] = {
    0x3024 /* RED */, 0x3023 /* GREEN */, 0x3022 /* BLUE */, 0x3021 /* ALPHA */, 0x3025 /* DEPTH */, 0x3026 /* STENCIL */,
    0x3040 /* RENDERABLE_TYPE */, 0x3033 /* SURFACE_TYPE */, 0x3028 /* CONFIG_ID */, 0x3039 /* BIND_TO_TEXTURE_RGB */,
    0x303a /* BIND_TO_TEXTURE_RGBA */, 0x303b /* MIN_SWAP_INTERVAL */, 0x303c /* MAX_SWAP_INTERVAL */,
    0x302d /* NATIVE_RENDERABLE */, 0x302e /* NATIVE_VISUAL_ID */, 0x3027 /* CONFIG_CAVEAT */
};
/* RGBA8888 + depth24/stencil8, and RGB565 + depth16; window|pbuffer surfaces, ES1|ES2 */
static const unsigned glc_cfg[GLC_CONFIGS][GLC_ATTRIBS] = {
    { 8, 8, 8, 8, 24, 8, 5, 5, 1, 1, 1, 0, 1, 1, 1, 0x3038 },
    { 5, 6, 5, 0, 16, 0, 5, 5, 2, 1, 0, 0, 1, 1, 4, 0x3038 },
};
static unsigned glc_cfg_value(int c, unsigned id) {
    for (int i = 0; i < GLC_ATTRIBS; i++) if (glc_attr_ids[i] == id) return glc_cfg[c][i];
    return 0;
}
/* EGL_NONE terminated (attribute, value) pairs, `n` bytes; returns the indices of the matching configs */
static int glc_choose(const unsigned char *a, unsigned n, int *out) {
    int cnt = 0;
    for (int c = 0; c < GLC_CONFIGS; c++) {
        int ok = 1;
        for (unsigned i = 0; i + 8 <= n; i += 8) {
            unsigned id = glc_rd32(a + i), want = glc_rd32(a + i + 4), have;
            if (id == 0x3038) break;                         /* EGL_NONE */
            have = glc_cfg_value(c, id);
            switch (id) {
            case 0x3024: case 0x3023: case 0x3022: case 0x3021: case 0x3025: case 0x3026:
                if (want != 0 && want != 0xffffffffu && have < want) ok = 0;     /* sizes: at least (EGL_DONT_CARE = -1) */
                break;
            case 0x3040: case 0x3033:
                if ((want & have) != want) ok = 0;    /* bitmasks: every requested bit */
                break;
            case 0x3028:
                if (have != want) ok = 0;
                break;
            default: break;                                  /* everything else: not constrained here */
            }
        }
        if (ok) out[cnt++] = c;
    }
    return cnt;
}

/* ------------------------------------------------------------------------------------------------- replies */

static void glc_put(struct glc_reply *r, unsigned v) { if (r->n + 4 <= GLC_RESULT_MAX) { glc_wr32(r->b + r->n, v); r->n += 4; } }

/* Output SharedPointer at sp[0..16): write `data` (n bytes) either through its handle or append it to the reply */
static void glc_sp_out(const struct glc_env *e, const unsigned char *sp, const unsigned char *data, unsigned n, struct glc_reply *r) {
    unsigned want = glc_rd32(sp);
    if (!want) return;
    if (n > want) n = want;
    if (sp[4]) {                                              /* mapped: the guest memory itself */
        unsigned char *m = e->share_ptr ? e->share_ptr(e->ctx, glc_rd64(sp + 8), want) : 0;
        if (m) { glc_copy(m, data, n); for (unsigned i = n; i < want; i++) m[i] = 0; }
    } else {                                                  /* inline: exactly `want` bytes come back, zero padded */
        unsigned i;
        if (r->n + want > GLC_RESULT_MAX) return;
        glc_copy(r->b + r->n, data, n);
        for (i = n; i < want; i++) r->b[r->n + i] = 0;
        r->n += want;
    }
}

static const char *glc_egl_string(unsigned name) {
    switch (name) {
    case 0x3053: return "Microsoft";                          /* EGL_VENDOR */
    case 0x3054: return "1.4 AEmulator Plus";                 /* EGL_VERSION */
    case 0x3055: return "";                                   /* EGL_EXTENSIONS: none advertised */
    }
    return "";
}
static const char *glc_gl_string(unsigned name) {
    switch (name) {
    case 0x1f00: return "Microsoft";                          /* GL_VENDOR */
    case 0x1f01: return "AEmulator Plus";                     /* GL_RENDERER */
    case 0x1f02: return "OpenGL ES 2.0";                      /* GL_VERSION */
    case 0x1f03: return "";                                   /* GL_EXTENSIONS */
    }
    return "";
}
static int glc_fbparam(const struct glc_env *e, unsigned id) {
    switch (id) {
    case 1: return e->width;
    case 2: return e->height;
    case 3: case 4: return e->dpi;
    case 5: return 16666667;                                  /* vsync period in ns (hwcomposer.hyperv stores it as is) */
    }
    return -1;
}

/* ---------------------------------------------------------------------------------------- one command */

static const char *const glc_rc_name[24] = {
    "rcGetRendererVersion", "rcGetEGLVersion", "rcQueryEGLString", "rcGetGLString", "rcGetNumConfigs", "rcGetConfigs",
    "rcChooseConfig", "rcGetFBParam", "rcCreateContext", "rcDestroyContext", "rcCreateWindowSurface", "rcMakeCurrent",
    "rcCommitSurfaceTransaction", "rcSwapBuffers", "rcCreatePBufferSurface", "rcEglDestroySurface", "rcCreateCompositionSurface",
    "rcRemoveCompositionSurface", "rcProduceGraphicBuffer", "rcConsumeGraphicBuffer", "rcConsumeGraphicBufferDirtyRegion",
    "rcAllocGraphicBuffer", "rcFreeGraphicBuffer", "rcGlEGLImageTargetTexture2DOES"
};

/* returns 1 when a reply was produced (sync command) */
static int glc_dispatch(struct glc *g, const struct glc_env *e, unsigned op, const unsigned char *p, unsigned n, int sync, struct glc_reply *r) {
    unsigned idx = op - 10000u;
    r->n = 0;
    if (idx < 24 && g->seen[idx] < 3 && e->log) {                  /* first calls of each command, with their raw payload */
        g->seen[idx]++;
        e->log(e->ctx, glc_rc_name[idx], (long)n, sync, p, n > 24 ? 24 : (int)n);
    }
    if (e->exec) { int x = e->exec(e->ctx, op, p, n, sync, r); if (x >= 0) return x; }
    if (idx >= 24 && e->log && op < 0x7fffff00u) e->log(e->ctx, "unknown opcode", (long)op, (long)n, p, n > 24 ? 24 : (int)n);
    if (!sync) return 0;
    switch (op) {
    case 10000: glc_put(r, 1); break;                         /* rcGetRendererVersion */
    case 10001: glc_put(r, 1); glc_put(r, 4); glc_put(r, 1); break;     /* rcGetEGLVersion: major, minor, EGL_TRUE */
    case 10002: {                                             /* rcQueryEGLString {name, -, bufsize, SP} */
        if (n >= 0x1c) {
            const char *s = glc_egl_string(glc_rd32(p)); unsigned len = glc_slen(s) + 1, bs = glc_rd32(p + 8);
            int res = len > bs ? -(int)len : (int)len;
            glc_put(r, (unsigned)res);
            glc_sp_out(e, p + 0xc, (const unsigned char *)s, res > 0 ? len : 0, r);
        } else glc_put(r, 0);
        break; }
    case 10003: {                                             /* rcGetGLString {name, ?, -, bufsize, SP} */
        if (n >= 0x20) {
            const char *s = glc_gl_string(glc_rd32(p)); unsigned len = glc_slen(s) + 1, bs = glc_rd32(p + 0xc);
            int res = len > bs ? -(int)len : (int)len;
            glc_put(r, (unsigned)res);
            glc_sp_out(e, p + 0x10, (const unsigned char *)s, res > 0 ? len : 0, r);
        } else glc_put(r, 0);
        break; }
    case 10004: glc_put(r, GLC_ATTRIBS); glc_put(r, GLC_CONFIGS); break;   /* rcGetNumConfigs: numAttribs, then numConfigs */
    case 10005: {                                             /* rcGetConfigs {bufsize, -, SP}: row of attribute ids, then one row per config */
        unsigned tot = (GLC_CONFIGS + 1) * GLC_ATTRIBS, bs = n >= 4 ? glc_rd32(p) : 0;
        unsigned char tmp[(GLC_CONFIGS + 1) * GLC_ATTRIBS * 4];
        if (bs < tot * 4 || n < 0x18) { glc_put(r, 0); break; }
        for (int i = 0; i < GLC_ATTRIBS; i++) glc_wr32(tmp + i * 4, glc_attr_ids[i]);
        for (int c = 0; c < GLC_CONFIGS; c++) for (int i = 0; i < GLC_ATTRIBS; i++) glc_wr32(tmp + ((c + 1) * GLC_ATTRIBS + i) * 4, glc_cfg[c][i]);
        glc_put(r, GLC_CONFIGS);
        glc_sp_out(e, p + 8, tmp, sizeof tmp, r);
        break; }
    case 10006: {                                             /* rcChooseConfig {attribBytes, attribBytes, -, nconfigs, attribs..., SP out ids} */
        unsigned ab = n >= 4 ? glc_rd32(p) : 0, ncfg = n >= 0x10 ? glc_rd32(p + 0xc) : 0;
        int idx2[GLC_CONFIGS], cnt;
        unsigned char ids[GLC_CONFIGS * 4];
        if (n < 0x10 + ab) { glc_put(r, 0); break; }
        cnt = glc_choose(p + 0x10, ab, idx2);
        if (ncfg && cnt > (int)ncfg) cnt = (int)ncfg;
        for (int i = 0; i < cnt; i++) glc_wr32(ids + i * 4, (unsigned)idx2[i]);
        glc_put(r, (unsigned)cnt);
        if (n >= 0x10 + ab + 0x10) glc_sp_out(e, p + 0x10 + ab, ids, ncfg ? (unsigned)cnt * 4 : 0, r);
        break; }
    case 10007: glc_put(r, (unsigned)glc_fbparam(e, n >= 4 ? glc_rd32(p) : 0)); break;           /* rcGetFBParam */
    case 10008: case 10010: case 10014: case 10016: case 10021:     /* create context / window surface / pbuffer / composition surface / graphic buffer */
        glc_put(r, g->next++); break;
    case 10011: case 10013: glc_put(r, 1); break;                /* rcMakeCurrent, rcSwapBuffers: EGL_TRUE */
    case 10018: case 10019: case 10020: case 10023: glc_put(r, 0); break;   /* produce / consume graphic buffer, EGLImage target: 0 = ok (meaning not verified) */
    default: glc_put(r, 0); break;
    }
    return 1;
}

/* ---------------------------------------------------------------------------------------- the ring */

/* Consume everything the client published. Returns the number of commands executed; *replied is set when a sync command
 * answered (the caller then signals the guest). Safe to call whenever the client wakes the host. */
static int glc_process(struct glc *g, const struct glc_env *e, int *replied) {
    unsigned char *b = g->base;
    unsigned ring = glc_ring_size(g), done = 0;
    static struct glc_reply rep;                               /* one host thread per process runs this */
    *replied = 0;
    if (!ring || ring > g->size) return 0;
    for (;;) {
        unsigned wr, size, op, total;
        __sync_synchronize();
        wr = glc_rd32(b + 0x1000);
        if (g->rd == wr || wr >= ring) break;                  /* nothing new (or a corrupt write offset) */
        if (g->rd + 8 > ring) { g->rd = 0; continue; }
        size = glc_rd32(b + GLC_RING_OFF + g->rd);
        op = glc_rd32(b + GLC_RING_OFF + g->rd + 4);
        if (op == 0xffffffffu) {                               /* wrap marker */
            g->rd = 0;
        } else {
            int sync = (int)(op >> 31);
            total = (size + 0xfu) & ~7u;
            if (size > ring || g->rd + total > ring) { g->rd = wr; break; }       /* garbage: resync */
            op &= 0x7fffffffu;
            g->cmds++;
            done++;
            if (glc_dispatch(g, e, op, b + GLC_RING_OFF + g->rd + 8, size, sync, &rep)) {
                glc_copy(b + 0xc, rep.b, rep.n);
                glc_wr32(b + 8, rep.n);
                *replied = 1;
            }
            g->rd += total;
            if (g->rd >= ring) g->rd = 0;
        }
        __sync_synchronize();
        glc_wr32(b, g->rd);                                    /* publish only after the reply is in place */
    }
    if (done && e->flush) e->flush(e->ctx);
    return (int)done;
}

#endif /* ADSS_GL_CORE_H */
