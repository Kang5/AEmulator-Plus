/* End to end: firmware-format (goldfish style) GLES2 + renderControl commands -> ring -> adss_gl2.h / adss_gl_rc.h -> the open bridge host
 * (host.c on Mesa llvmpipe, tests/run-exec.sh starts it) -> pixels in a graphic buffer and on a stand-in fb0. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include "../adss_gl_rc.h"
#include "../../glbridge/common.h"
_Static_assert(OP_SWAP_FMT == BR_OP_SWAP_FMT && OP_MAKE_CURRENT == BR_OP_MAKE_CURRENT && OP_DRAW_CLIENT == BR_OP_DRAW_CLIENT && OP_CTX_CREATE == BR_OP_CTX_CREATE &&
               OP_SURF_SIZE == BR_OP_SURF_SIZE && OP_PING == BR_OP_PING && OP_RELEASE == BR_OP_RELEASE, "bridge opcodes");

#define SECT 0x8000u
static unsigned char *mem; static struct glc g; static struct glc_env env; static struct rcx R; static struct rcx_plat P; static struct rcx_chan C;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: %s  ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)
static unsigned wr_off;
static unsigned *U(unsigned off) { return (unsigned *)(mem + off); }
static void lg(void *c, const char *w, long a, long b, const unsigned char *h, int n) { (void)c; (void)h; (void)n; if (getenv("V")) printf("  log: %s %ld %ld\n", w, a, b); }

/* stores: "fd" = index */
static unsigned char *stores[64]; static unsigned store_sz[64]; static int nstore = 1;
static unsigned char *map_fd(void *c, unsigned id, int pid, int fd, unsigned size) { (void)c; (void)id; (void)pid; (void)size; return fd > 0 && fd < nstore ? stores[fd] : 0; }
static int new_store(void *c, unsigned size) { (void)c; stores[nstore] = calloc(1, size); store_sz[nstore] = size; return nstore++; }

static unsigned char *start_send(unsigned op, unsigned size, int sync) {
    unsigned ring = *U(0x1004), need = (size + 0xf) & ~7u, w, r, *slot; int rep;
    for (;;) {
        w = *U(0x1000); r = *U(0);
        if (r > w) { if (r - w > need) break; }
        else { unsigned room = ring - w; if (need < room || (need == room && r != 0)) break;
               if (need > room && r != 0) { unsigned char *m = mem + 0x1008 + w; *(unsigned *)m = room - 8; *(unsigned *)(m + 4) = 0xffffffffu; wr_off = 0; *U(0x1000) = 0; glc_process(&g, &env, &rep); continue; } }
        glc_process(&g, &env, &rep);
    }
    w = *U(0x1000); slot = (unsigned *)(mem + 0x1008 + w); wr_off = w + need; if (wr_off >= ring) wr_off = 0;
    slot[0] = size; slot[1] = op | (sync ? 0x80000000u : 0);
    memset(slot + 2, 0, size);
    return (unsigned char *)(slot + 2);
}
static unsigned rd_pos;
static void end_send(int sync) { int rep; *U(0x1000) = wr_off; glc_process(&g, &env, &rep); rd_pos = 0; if (sync) CHECK(*U(0) == *U(0x1000), "sync not answered"); }
static unsigned rd_res(void) { unsigned v; memcpy(&v, mem + 0xc + rd_pos, 4); rd_pos += 4; return v; }
static void put(unsigned char **p, unsigned v) { memcpy(*p, &v, 4); *p += 4; }
/* an input SharedPointer, inline: {size, mapped = 0, data at +8}, 16 + size bytes in all (EncodeBufferSize) */
static void sp_in(unsigned char **p, const void *d, unsigned len) { put(p, len); put(p, 0); memcpy(*p, d, len); memset(*p + len, 0, 8); *p += len + 8; }
static unsigned fbits(float f) { unsigned u; memcpy(&u, &f, 4); return u; }
static unsigned opof(const char *name) { for (int i = 0; i < GL2_OPS; i++) if (gl2_tab[i].name && !strcmp(gl2_tab[i].name, name)) return 2048u + (unsigned)i; printf("no op %s\n", name); exit(2); }

static void cmd(const char *name, int nw, ...) { /* all-scalar GL call, async */
    unsigned char *p = start_send(opof(name), (unsigned)nw * 4, 0); __builtin_va_list ap; __builtin_va_start(ap, nw);
    for (int i = 0; i < nw; i++) put(&p, __builtin_va_arg(ap, unsigned)); __builtin_va_end(ap); end_send(0);
}
static unsigned cmd_ret(const char *name, int nw, ...) { /* all-scalar, sync, 4 byte result */
    unsigned char *p = start_send(opof(name), (unsigned)nw * 4, 1); __builtin_va_list ap; __builtin_va_start(ap, nw);
    for (int i = 0; i < nw; i++) put(&p, __builtin_va_arg(ap, unsigned)); __builtin_va_end(ap); end_send(1); return rd_res();
}
static unsigned rc(unsigned op, int nw, ...) {
    unsigned char *p = start_send(op, (unsigned)nw * 4, 1); __builtin_va_list ap; __builtin_va_start(ap, nw);
    for (int i = 0; i < nw; i++) put(&p, __builtin_va_arg(ap, unsigned)); __builtin_va_end(ap); end_send(1); return rd_res();
}
/* glShaderString {shader, -, len, SP{size, 0, -, -, inline}} */
static void shader_source(unsigned sh, const char *src) {
    unsigned len = (unsigned)strlen(src) + 1; unsigned char *p = start_send(opof("glShaderString"), 0xc + 16 + len, 0);
    put(&p, sh); put(&p, 0); put(&p, len); sp_in(&p, src, len); end_send(0);
}
static unsigned compile(unsigned type, const char *src) {
    unsigned sh = cmd_ret("glCreateShader", 1, type);
    shader_source(sh, src); cmd("glCompileShader", 1, sh);
    { unsigned char *p = start_send(opof("glGetShaderiv"), 12, 1); put(&p, sh); put(&p, 0x8B81); put(&p, 4); end_send(1); /* reply: params(4) */ unsigned ok = rd_res(); CHECK(ok == 1, "compile status %u", ok); }
    return sh;
}

int main(void) {
    struct rcx_reg *reg = calloc(1, sizeof *reg);
    static unsigned char fb[128 * 128 * 4];
    mem = calloc(1, SECT); *(unsigned *)(mem + 0x1004) = SECT - 0x1008; glc_init(&g, mem, SECT);
    env.width = 128; env.height = 128; env.dpi = 160; env.log = lg; env.exec = rcx_exec; env.flush = rcx_flush; env.ctx = &C;
    P.reg = reg; P.pid = 1; P.map_fd = map_fd; P.new_store = new_store; P.fb = fb; P.fb_w = 128; P.fb_h = 128; P.fb_pitch = 128 * 4; P.fb_bpp = 32; P.fb_ro = 0; P.fb_go = 8; P.fb_bo = 16;
    R.P = &P; C.R = &R; C.env = &env;

    /* graphic buffer, context, window surface */
    unsigned buf = rc(10021, 7, 0, 0, 64, 64, 1, 0x933, 64);          /* {section u64 = 0, w, h, format RGBA_8888, usage, stride} */
    CHECK(buf != 0, "alloc");
    unsigned ctx = rc(10008, 3, 0, 0, 2);
    CHECK(ctx != 0, "ctx %u (is the bridge host running at %s?)", ctx, BR_SOCKET_PATH);
    if (!ctx) { printf("FAILED: no host\n"); return 1; }
    unsigned surf = rc(10010, 2, 0, 0);
    CHECK(surf != 0, "surface");
    CHECK(rc(10018, 2, surf, buf) == 0, "produce");
    CHECK(rc(10011, 3, ctx, surf, surf) == 1, "make current");

    /* clear */
    cmd("glViewport", 4, 0, 0, 64, 64);
    cmd("glClearColor", 4, fbits(0.0f), fbits(0.0f), fbits(1.0f), fbits(1.0f));
    cmd("glClear", 1, 0x4100);
    /* a program: attribute 0 position, constant red */
    unsigned vs = compile(0x8B31, "attribute vec2 p; void main(){ gl_Position = vec4(p, 0.0, 1.0); }");
    unsigned fs = compile(0x8B30, "precision mediump float; void main(){ gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }");
    unsigned pr = cmd_ret("glCreateProgram", 0);
    cmd("glAttachShader", 2, pr, vs); cmd("glAttachShader", 2, pr, fs);
    { unsigned char *p = start_send(opof("glBindAttribLocation"), 12 + 2, 0); put(&p, pr); put(&p, 0); put(&p, 2); p[0] = 'p'; p[1] = 0; end_send(0); }
    cmd("glLinkProgram", 1, pr);
    { unsigned char *p = start_send(opof("glGetProgramiv"), 12, 1); put(&p, pr); put(&p, 0x8B82); put(&p, 4); end_send(1); unsigned ok = rd_res(); CHECK(ok == 1, "link status %u", ok); }
    cmd("glUseProgram", 1, pr);
    cmd("glEnableVertexAttribArray", 1, 0);
    /* client side array: a triangle covering the middle (client array -> OP_DRAW_CLIENT) */
    {
        float tri[6] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f };
        unsigned char *p = start_send(opof("glVertexAttribPointerData"), 0x19 + 16 + sizeof tri, 0);
        put(&p, 0); put(&p, 2); put(&p, 0x1406); *p++ = 0; memset(p, 0, 4); p += 4; put(&p, 0); put(&p, (unsigned)sizeof tri);
        sp_in(&p, tri, sizeof tri); end_send(0);
    }
    cmd("glDrawArrays", 3, 4, 0, 3);
    CHECK(cmd_ret("glGetError", 0) == 0, "GL error after the client array draw");

    /* swap: the frame goes into the buffer */
    CHECK(rc(10013, 1, surf) == 1, "swap");
    unsigned char *px = stores[1];
    CHECK(px != 0, "buffer store");
    if (px) {
        unsigned char *c = px + (32 * 64 + 32) * 4, *k = px + (2 * 64 + 2) * 4;            /* centre; corner */
        printf("centre pixel %d %d %d %d, corner %d %d %d %d\n", c[0], c[1], c[2], c[3], k[0], k[1], k[2], k[3]);
        CHECK(c[0] == 255 && c[1] == 0 && c[2] == 0, "centre should be the red triangle");
        CHECK(k[0] == 0 && k[1] == 0 && k[2] == 255, "corner should be the blue clear colour");
    }

    /* VBO + indices (glBufferData with its SharedPointer, glVertexAttribPointerOffset, glDrawElementsOffset): a triangle in the bottom left */
    {
        unsigned bufs[2];
        { unsigned char *p = start_send(opof("glGenBuffers"), 8, 1); put(&p, 2); put(&p, 8); end_send(1); bufs[0] = rd_res(); bufs[1] = rd_res(); }
        CHECK(bufs[0] && bufs[1] && bufs[0] != bufs[1], "gen buffers");
        float v[6] = { -1.0f, -1.0f, -0.6f, -1.0f, -1.0f, -0.6f };
        unsigned short idx[3] = { 0, 1, 2 };
        cmd("glBindBuffer", 2, 0x8892, bufs[0]);
        { unsigned char *p = start_send(opof("glBufferData"), 12 + 4 + 16 + sizeof v, 0); put(&p, 0x8892); put(&p, sizeof v); put(&p, 0); put(&p, 0x88E4);
          sp_in(&p, v, sizeof v); end_send(0); }
        cmd("glBindBuffer", 2, 0x8893, bufs[1]);
        { unsigned char *p = start_send(opof("glBufferData"), 12 + 4 + 16 + sizeof idx, 0); put(&p, 0x8893); put(&p, sizeof idx); put(&p, 0); put(&p, 0x88E4);
          sp_in(&p, idx, sizeof idx); end_send(0); }
        cmd("glBindBuffer", 2, 0x8892, bufs[0]);
        { unsigned char *p = start_send(opof("glVertexAttribPointerOffset"), 0x15, 0); put(&p, 0); put(&p, 2); put(&p, 0x1406); *p++ = 0; memset(p, 0, 8); end_send(0); }
        { unsigned char *p = start_send(opof("glDrawElementsOffset"), 16, 0); put(&p, 4); put(&p, 3); put(&p, 0x1403); put(&p, 0); end_send(0); }
        CHECK(cmd_ret("glGetError", 0) == 0, "GL error after the buffer draw");
        CHECK(rc(10013, 1, surf) == 1, "swap 2");
        unsigned char *c = px + (60 * 64 + 2) * 4;
        printf("VBO triangle pixel %d %d %d %d\n", c[0], c[1], c[2], c[3]);
        CHECK(c[0] == 255 && c[1] == 0 && c[2] == 0, "bottom left should be red");
    }

    /* SurfaceFlinger: a composition surface consumes the buffer: it lands on the (stand-in) fb0, scaled 64 -> 128 */
    {
        unsigned comp = rc(10016, 3, 64, 64, 0);
        CHECK(comp != 0, "composition surface");
        CHECK(rc(10019, 3, comp, buf, 0) == 0, "consume");
        unsigned char *c = fb + (64 * 128 + 64) * 4, *k = fb + (4 * 128 + 4) * 4;
        printf("screen centre %d %d %d %d, corner %d %d %d %d (posts %llu)\n", c[0], c[1], c[2], c[3], k[0], k[1], k[2], k[3], P.posts);
        CHECK(c[0] == 255 && c[1] == 0 && c[2] == 0 && c[3] == 255, "screen centre");
        CHECK(k[0] == 0 && k[1] == 0 && k[2] == 255, "screen corner");
    }
    if (fails) printf("FAILED (%d)\n", fails); else printf("ok: GL executed on the bridge host, frame in the graphic buffer and on the screen (%llu GL calls)\n", C.x.calls);
    return fails != 0;
}
