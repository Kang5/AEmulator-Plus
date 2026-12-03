/* Host-side test of adss_gl_core.h: a model of AdssOglClient (StartSend/EndSend/ReadResult, exactly the ring arithmetic read
 * from libOpenglSystemCommonHyperv.so) drives the core. Build: cc -O1 -Wall -o /tmp/adss_gl_test tests/adss_gl_test.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../adss_gl_core.h"

#define SECT 0x8000u
static unsigned char *mem;            /* the section */
static struct glc g;
static struct glc_env env;
static int fails, logged;
static unsigned wr_off, rd_pos;       /* client: this[0x10], this[0x14] */
static unsigned char guest[65536];    /* "guest memory" for mapped SharedPointers */

static unsigned char *share_ptr(void *c, unsigned long long h, unsigned n) { (void)c; return h == 0x1234 && n <= sizeof guest ? guest : 0; }
static void lg(void *c, const char *w, long a, long b, const unsigned char *hex, int n) { (void)c; (void)a; (void)b; (void)hex; (void)n; logged++; if (getenv("V")) printf("  log: %s %ld %ld\n", w, a, b); }
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void client_init(void) {
    memset(mem, 0, SECT);
    *(unsigned *)(mem + 0x1004) = SECT - 0x1008;          /* AllocateCommandBuffer */
    wr_off = 0; rd_pos = 0;
    glc_init(&g, mem, SECT);
}
static unsigned *U(unsigned off) { return (unsigned *)(mem + off); }

/* returns payload pointer; mirrors StartSend. sync = AdssOglSendOption 2 */
static unsigned char *start_send(unsigned op, unsigned size, int sync) {
    unsigned ring = *U(0x1004), need = (size + 0xf) & ~7u, w, r, *slot;
    for (;;) {
        w = *U(0x1000); r = *U(0);
        if (r > w) { if (r - w > need) break; }
        else {
            unsigned room = ring - w;
            if (need < room || (need == room && r != 0)) break;
            /* does not fit before the end: wrap marker */
            if (need > room || r == 0) {
                if (need > room && r != 0) {
                    unsigned char *m = mem + 0x1008 + w;
                    *(unsigned *)m = room - 8; *(unsigned *)(m + 4) = 0xffffffffu;
                    wr_off = 0; *U(0x1000) = 0;
                    int rep; glc_process(&g, &env, &rep);        /* the host runs concurrently in real life */
                    continue;
                }
            }
        }
        { int rep; glc_process(&g, &env, &rep); if (*U(0) == *U(0x1000)) { /* caller will retry with an empty ring */ } }
    }
    w = *U(0x1000);
    slot = (unsigned *)(mem + 0x1008 + w);
    wr_off = w + need; if (wr_off >= ring) wr_off = 0;
    rd_pos = 0;
    slot[0] = size; slot[1] = op | (sync ? 0x80000000u : 0);
    return (unsigned char *)(slot + 2);
}
static void end_send(int sync) {
    int rep;
    *U(0x1000) = wr_off;
    glc_process(&g, &env, &rep);                           /* WakeServer */
    if (sync) CHECK(*U(0) == *U(0x1000));                  /* the client's wait loop would exit */
}
static void read_result(unsigned n, void *dst) {
    CHECK(*U(8) - rd_pos >= n);
    memcpy(dst, mem + 0xc + rd_pos, n); rd_pos += n;
}
static int rc_int(unsigned op, unsigned size, const void *payload) {
    unsigned char *p = start_send(op, size, 1); int r;
    if (size) memcpy(p, payload, size);
    end_send(1); read_result(4, &r); return r;
}

int main(void) {
    mem = calloc(1, SECT);
    env.width = 720; env.height = 1280; env.dpi = 320; env.share_ptr = share_ptr; env.log = lg;
    client_init();

    /* rcGetFBParam 1..5 */
    for (unsigned id = 1; id <= 5; id++) { int v = rc_int(10007, 4, &id); printf("FBParam(%u)=%d\n", id, v); }
    { unsigned id = 1; CHECK(rc_int(10007, 4, &id) == 720); id = 2; CHECK(rc_int(10007, 4, &id) == 1280); id = 3; CHECK(rc_int(10007, 4, &id) == 320); }
    CHECK(rc_int(10000, 0, 0) == 1);

    /* rcGetEGLVersion: major, minor, result */
    { unsigned char pl[16] = { 4, 0, 0, 0, 4, 0, 0, 0 }; unsigned char *p = start_send(10001, 16, 1); int ma, mi, res; memcpy(p, pl, 16); end_send(1);
      read_result(4, &ma); read_result(4, &mi); read_result(4, &res); CHECK(ma == 1 && mi == 4 && res == 1); }

    /* rcGetNumConfigs: numAttribs, result = numConfigs */
    { unsigned char *p = start_send(10004, 8, 1); int na, nc; memset(p, 0, 8); *(unsigned *)p = 4; end_send(1);
      read_result(4, &na); read_result(4, &nc); CHECK(na == GLC_ATTRIBS && nc == GLC_CONFIGS); }

    /* rcGetConfigs inline output: payload {bufsize, -, SP{size, 0, -, -}} */
    { unsigned bs = (GLC_CONFIGS + 1) * GLC_ATTRIBS * 4; unsigned char *p = start_send(10005, 8 + 16, 1); int res; unsigned buf[(GLC_CONFIGS + 1) * GLC_ATTRIBS];
      memset(p, 0, 24); *(unsigned *)p = bs; *(unsigned *)(p + 8) = bs; end_send(1);
      read_result(4, &res); read_result(bs, buf);
      CHECK(res == GLC_CONFIGS); CHECK(buf[0] == 0x3024 && buf[GLC_ATTRIBS] == 8 && buf[2 * GLC_ATTRIBS] == 5); }

    /* rcGetConfigs mapped output: the SP carries a handle, data lands in guest memory */
    { unsigned bs = (GLC_CONFIGS + 1) * GLC_ATTRIBS * 4; unsigned char *p = start_send(10005, 8 + 16, 1); int res;
      memset(p, 0, 24); *(unsigned *)p = bs; *(unsigned *)(p + 8) = bs; p[12] = 1; *(unsigned long long *)(p + 16) = 0x1234; end_send(1);
      read_result(4, &res); CHECK(res == GLC_CONFIGS); CHECK(*(unsigned *)guest == 0x3024); CHECK(*U(8) == 4); }

    /* rcChooseConfig: want RGBA8888 + ES2 window -> config 0 only; RGB565 request -> both */
    { unsigned at[] = { 0x3024, 8, 0x3040, 4, 0x3038, 0 }; unsigned ab = sizeof at; unsigned char *p = start_send(10006, 0x10 + ab + 16, 1); int res, id = -1;
      memset(p, 0, 0x10 + ab + 16); *(unsigned *)p = ab; *(unsigned *)(p + 4) = ab; *(unsigned *)(p + 0xc) = 4; memcpy(p + 0x10, at, ab);
      *(unsigned *)(p + 0x10 + ab) = 4; end_send(1); read_result(4, &res); read_result(4, &id); CHECK(res == 1 && id == 0); }
    { unsigned at[] = { 0x3024, 5, 0x3038, 0 }; unsigned ab = sizeof at; unsigned char *p = start_send(10006, 0x10 + ab + 16, 1); int res;
      memset(p, 0, 0x10 + ab + 16); *(unsigned *)p = ab; *(unsigned *)(p + 4) = ab; *(unsigned *)(p + 0xc) = 8; memcpy(p + 0x10, at, ab);
      *(unsigned *)(p + 0x10 + ab) = 8; end_send(1); read_result(4, &res); CHECK(res == 2); }

    /* rcQueryEGLString(EGL_VERSION) with room, then without */
    { unsigned char *p = start_send(10002, 0xc + 16, 1); int res; char s[64] = { 0 };
      memset(p, 0, 0x1c); *(unsigned *)p = 0x3054; *(unsigned *)(p + 8) = 64; *(unsigned *)(p + 0xc) = 64; end_send(1);
      read_result(4, &res); read_result(64, s); CHECK(res == (int)strlen("1.4 AEmulator Plus") + 1); CHECK(!strcmp(s, "1.4 AEmulator Plus")); }
    { unsigned char *p = start_send(10002, 0xc + 16, 1); int res;
      memset(p, 0, 0x1c); *(unsigned *)p = 0x3054; *(unsigned *)(p + 8) = 4; *(unsigned *)(p + 0xc) = 4; end_send(1);
      read_result(4, &res); CHECK(res < 0); }

    /* async burst that wraps the ring many times; handles stay monotonic */
    { int last = 0; unsigned long long before = g.cmds;
      for (int i = 0; i < 4000; i++) { unsigned char *p = start_send(10012, 80, 0); memset(p, i & 255, 80); end_send(0); }
      CHECK(g.cmds - before == 4000);
      for (int i = 0; i < 5; i++) { unsigned a[3] = { 0, 0, 0 }; int h = rc_int(10008, 12, a); CHECK(h > last); last = h; } }

    /* unknown opcode: logged, answered with 0, ring stays in step */
    { int l0 = logged; unsigned char *p = start_send(12345, 4, 1); int res = 77; memset(p, 0, 4); end_send(1); read_result(4, &res); CHECK(res == 0); CHECK(logged > l0); }
    { unsigned id = 2; CHECK(rc_int(10007, 4, &id) == 1280); }

    if (fails) printf("FAILED (%d)\n", fails); else printf("ok: %llu commands, 0 failures\n", (unsigned long long)g.cmds);
    return fails != 0;
}
