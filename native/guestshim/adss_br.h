/*
 * adss_br.h - a client of the open GL bridge host (native/glbridge/host.c, GlHost in the app) for the Project A graphics channel.
 * Added for AEmulator Plus (2026-11-29). The stream is the one guest.c speaks (see gen.py / common.h): {u32 opcode, u32 payload length,
 * payload}, scalars 4 bytes (8 for pointers / offsets), a block is {u32 length | NIL, bytes padded to 4}; a call that returns something is
 * answered at once. Platform: the includer defines BR_PLAT and br_connect / br_write / br_read / br_close / br_map; otherwise libc is used
 * (the host side test).
 */
#ifndef ADSS_BR_H
#define ADSS_BR_H

#define BR_NIL 0xffffffffu
#define BR_PROTOCOL 1
#ifndef BR_SOCKET_PATH
#define BR_SOCKET_PATH "/dev/socket/aemu_gl"
#endif
/* the calls that are not GL entry points (common.h) */
#define BR_OP_HELLO 0x4000u
#define BR_OP_CTX_CREATE 0x4001u
#define BR_OP_CTX_DESTROY 0x4002u
#define BR_OP_MAKE_CURRENT 0x4003u
#define BR_OP_RELEASE 0x4004u
#define BR_OP_SURF_SIZE 0x4005u
#define BR_OP_SURF_DESTROY 0x4006u
#define BR_OP_SWAP 0x4007u
#define BR_OP_DRAW_CLIENT 0x4008u
#define BR_OP_PING 0x400eu
#define BR_OP_SWAP_FMT 0x4017u
#define BR_CAPS_PROBE 0xAE000001u
#define BR_CAP_SWAP_FMT 1u

#ifndef BR_PLAT
#include <unistd.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
static int br_connect(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX; strncpy(a.sun_path, path, sizeof a.sun_path - 1);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}
static long br_write(int fd, const void *p, unsigned n) { return send(fd, p, n, MSG_NOSIGNAL); }
static long br_read(int fd, void *p, unsigned n) { return read(fd, p, n); }
static void br_close(int fd) { close(fd); }
static void *br_map(unsigned n) { void *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); return m == MAP_FAILED ? 0 : m; }
#endif

static void br_copy(void *d, const void *s, unsigned n) { unsigned char *a = d; const unsigned char *b = s; while (n--) *a++ = *b++; }
static void br_zero(void *d, unsigned n) { unsigned char *a = d; while (n--) *a++ = 0; }

struct br {
    int fd, dead, open_tried;
    unsigned caps;
    unsigned char *buf;
    unsigned n, cap;
};

static void br_flush(struct br *B) {
    unsigned char *c = B->buf; unsigned n = B->n;
    while (n && !B->dead) {
        long k = br_write(B->fd, c, n);
        if (k <= 0) { B->dead = 1; break; }
        c += k; n -= (unsigned)k;
    }
    B->n = 0;
}
static void br_rd(struct br *B, void *p, unsigned n) {
    unsigned char *c = p;
    while (n && !B->dead) {
        long k = br_read(B->fd, c, n);
        if (k <= 0) { B->dead = 1; break; }
        c += k; n -= (unsigned)k;
    }
    if (n) br_zero(c, n);
}
static void br_get(struct br *B, void *p, unsigned n) {          /* p == 0: drop the bytes */
    unsigned char t[256];
    if (p) { br_rd(B, p, n); return; }
    while (n) { unsigned k = n < sizeof t ? n : (unsigned)sizeof t; br_rd(B, t, k); n -= k; }
}
static unsigned br_get32(struct br *B) { unsigned v = 0; br_rd(B, &v, 4); return v; }
static void br_room(struct br *B, unsigned n) { if (B->n + n > B->cap) br_flush(B); }
static void br_put32(struct br *B, unsigned v) { br_room(B, 4); br_copy(B->buf + B->n, &v, 4); B->n += 4; }
static void br_put64(struct br *B, unsigned long long v) { br_room(B, 8); br_copy(B->buf + B->n, &v, 8); B->n += 8; }
static void br_begin(struct br *B, unsigned op, unsigned total) { br_room(B, 8); br_put32(B, op); br_put32(B, total); }
static void br_putraw(struct br *B, const void *p, unsigned n) {      /* n bytes, padded to 4 */
    static const char zero[4];
    unsigned pad = (4 - (n & 3)) & 3;
    if (n + pad <= B->cap - B->n || n + pad <= B->cap / 4) {
        br_room(B, n + pad);
        br_copy(B->buf + B->n, p, n); br_zero(B->buf + B->n + n, pad); B->n += n + pad;
    } else {                                                          /* big: straight to the socket */
        const unsigned char *c = p; unsigned left = n;
        br_flush(B);
        while (left && !B->dead) { long k = br_write(B->fd, c, left); if (k <= 0) { B->dead = 1; break; } c += k; left -= (unsigned)k; }
        if (pad && !B->dead) br_write(B->fd, zero, pad);
    }
}
static void br_putblob(struct br *B, const void *p, unsigned n) { br_put32(B, n); if (n != BR_NIL) br_putraw(B, p, n); }
static unsigned br_blob_len(unsigned n) { return n == BR_NIL ? 0u : ((n + 3u) & ~3u); }

/* connect (once) and shake hands; returns 1 when the host is there */
static int br_open(struct br *B, const char *path) {
    if (B->fd > 0 && !B->dead) return 1;
    if (B->open_tried > 3) return 0;
    B->open_tried++;
    B->fd = br_connect(path);
    B->dead = 0;
    if (B->fd < 0) { B->dead = 1; return 0; }
    if (!B->buf) { B->cap = 256 * 1024; B->buf = br_map(B->cap); }
    if (!B->buf) { br_close(B->fd); B->fd = -1; B->dead = 1; return 0; }
    B->n = 0;
    br_begin(B, BR_OP_HELLO, 4); br_put32(B, BR_PROTOCOL); br_flush(B);
    if (br_get32(B) != BR_PROTOCOL) { br_close(B->fd); B->fd = -1; B->dead = 1; return 0; }
    br_begin(B, BR_OP_PING, 4); br_put32(B, BR_CAPS_PROBE); br_flush(B);
    { unsigned r = br_get32(B); B->caps = (r & 1) && r > 1 ? r >> 1 : 0; }
    return !B->dead;
}
#endif
