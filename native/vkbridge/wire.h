/* The Vulkan bridge's wire format: what the guest driver (guest.c) and the host renderer (host.c) share.
 *
 * A message is { u32 opcode, u32 payload length in bytes } and the payload. Everything in it is made of 4-byte units, so it does
 * not depend on the ABI of either side (a 32-bit armv7 guest talks to a 64-bit host): scalars of up to 4 bytes are one unit (a
 * bool, an enum, a float's bits), 8-byte ones (VkDeviceSize, size_t, handles) are two. A pointer is a unit (0: null, 1: present)
 * and, when present, an array's element count and the elements; a string is its length and its bytes padded to 4.
 *
 * A call with nothing to answer (every vkCmd*, a vkDestroy*) is queued by the guest and sent with the next call that has an answer.
 * A call with an answer is {u32 payload length} and the payload: the VkResult first (when the command has one), then the "out"
 * parameters in the order they are declared. Handles go over as the host's ids (guest.c makes the objects), see codec/h_table. */
#ifndef AEMU_VKBRIDGE_WIRE_H
#define AEMU_VKBRIDGE_WIRE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef AEMU_VK_SOCKET
#define AEMU_VK_SOCKET "/dev/socket/aemu_vk"     /* (the desktop test builds with another path) */
#endif
#define AEMU_VK_PROTOCOL 4u
#define VKB_MAX_MSG (256u << 20)                 /* the largest payload either side accepts */
#define VKB_MAX_COUNT (1u << 22)                 /* the largest array either side accepts */

/* Calls that are not Vulkan entry points. Opcodes of Vulkan commands (g_ops.h) start at VKB_OP_FIRST_CMD. */
enum {
    VKB_OP_HELLO = 1,       /* u32 protocol, u32 command-list hash -> u32 protocol (0: refused) */
    VKB_OP_MEM_WRITE,       /* u64 memory id, u64 offset, u64 size, block: bytes into the host's mapping, then flushed */
    VKB_OP_MEM_READ,        /* u64 memory id, u64 offset, u64 size -> u32 ok, block: invalidated, then read */
    VKB_OP_PING,            /* -> u32 */
    VKB_OP_PRESENT,         /* u64 queue id, u32 n, n * u64 semaphore ids, u64 image id -> u32 VkResult and, when it is VK_SUCCESS,
                             * u32 width, u32 height, u32 bytes per pixel, block: the image's pixels (tight rows, the image's own
                             * format, top row first) once the semaphores are signalled and the queue has drained the image */
    VKB_OP_ALLOC_SHARED,    /* u64 device id, u32 memory type, u64 size, [u32 flags: bit 0 = the guest can take a descriptor back (VKB_CAP_SHARED_FD)],
                             * and ONE FD sent with the message (SCM_RIGHTS: a memfd of at least size bytes)
                             * -> u32 shared (0: not possible, the guest allocates the usual way), u32 VkResult, u64 memory id.
                             * shared 1: the host maps the fd, imports the pages as the memory (VK_EXT_external_memory_host): guest and GPU see the same bytes.
                             * shared 2: the host could not import them and made the memory itself, an AHardwareBuffer in BLOB format (its dma-buf mapped here and
                             * imported as the device memory); the answer's first bytes carry ITS descriptor (SCM_RIGHTS) and the guest maps that instead of its memfd.
                             * Not shared: the VkResult slot holds a reason code (host.c SH_*), the id slot its detail. */
    VKB_OP_MEM_SYNC,        /* u64 memory id, u64 offset, u64 size, u32 invalidate: vkFlush / vkInvalidateMappedMemoryRanges of shared memory that is not
                             * coherent. Only an invalidate (1) is answered: u32 1 */
    VKB_OP_PD_CAPS,         /* u64 physical device id -> u32 VKB_PDCAP_* bits: what the phone's driver can do that Vulkan 1.0 cannot say */
    VKB_OP_IMAGE_READ,      /* u64 queue id, u64 image id, u32 layout the image is in -> u32 VkResult and, when it is VK_SUCCESS, u32 width, u32 height,
                             * u32 bytes per pixel, block: the image's pixels (tight rows, top row first); the image is left in the layout it was in.
                             * The mirror of an AHardwareBuffer image (guest.c "AHardwareBuffer"): the guest copies what the GPU drew into the buffer. */
    VKB_OP_IMAGE_WRITE,     /* u64 queue id, u64 image id, u32 layout the image is in (0: undefined), u32 layout to leave it in, u32 width, u32 height,
                             * u32 bytes per pixel, block: the pixels (tight rows) -> u32 VkResult. The other way: what the guest's CPU put in the buffer. */
    VKB_OP_FIRST_CMD = 0x100
};
#define VKB_PDCAP_YCBCR 1u   /* samplerYcbcrConversion (the host enables it on the device; the guest reports it in Features2) */
/* what the host's HELLO answer offers (a second u32 after the protocol) */
#define VKB_CAP_SHARED 1u    /* VKB_OP_ALLOC_SHARED may be tried */
#define VKB_CAP_SHARED_FD 2u /* ... and the guest may say (flags bit 0) that it can take a descriptor back: the host then falls back to an AHardwareBuffer it made itself */

/* ---- writing ---- */
typedef struct { uint8_t *p; size_t len, cap; int err; } Wr;
static inline void wr_reserve(Wr *w, size_t n) {
    if (w->err) return;
    if (w->len + n > w->cap) {
        size_t c = w->cap ? w->cap : 4096;
        while (c < w->len + n) c *= 2;
        uint8_t *q = (uint8_t *)realloc(w->p, c);
        if (!q) { w->err = 1; return; }
        w->p = q; w->cap = c;
    }
}
static inline void wr_u32(Wr *w, uint32_t v) { wr_reserve(w, 4); if (!w->err) { memcpy(w->p + w->len, &v, 4); w->len += 4; } }
static inline void wr_u64(Wr *w, uint64_t v) { wr_reserve(w, 8); if (!w->err) { memcpy(w->p + w->len, &v, 8); w->len += 8; } }
static inline void wr_f32(Wr *w, float f) { uint32_t v; memcpy(&v, &f, 4); wr_u32(w, v); }
static inline void wr_f64(Wr *w, double f) { uint64_t v; memcpy(&v, &f, 8); wr_u64(w, v); }
/* n bytes, padded to 4 */
static inline void wr_bytes(Wr *w, const void *s, size_t n) {
    size_t pad = (4 - (n & 3)) & 3;
    wr_reserve(w, n + pad);
    if (w->err) return;
    if (n) memcpy(w->p + w->len, s, n);
    if (pad) memset(w->p + w->len + n, 0, pad);
    w->len += n + pad;
}
static inline void wr_str(Wr *w, const char *s) { size_t n = strlen(s); wr_u32(w, (uint32_t)n); wr_bytes(w, s, n); }

/* ---- reading: every read is bounds-checked, a short message sets err and the reads give 0 ---- */
struct arena_blk { struct arena_blk *next; };
typedef struct { const uint8_t *p, *end; int err; struct arena_blk *blk; size_t used; void *ctx; } Rd;   /* ctx: the host's connection */
#define VKB_ARENA_MAX (512u << 20)
static inline void rd_init(Rd *r, const void *p, size_t n) { r->p = (const uint8_t *)p; r->end = r->p + n; r->err = 0; r->blk = 0; r->used = 0; r->ctx = 0; }
static inline void rd_free(Rd *r) { while (r->blk) { struct arena_blk *n = r->blk->next; free(r->blk); r->blk = n; } r->used = 0; }
static inline size_t rd_left(const Rd *r) { return (size_t)(r->end - r->p); }
static inline uint32_t rd_u32(Rd *r) {
    uint32_t v = 0;
    if (rd_left(r) < 4) { r->err = 1; return 0; }
    memcpy(&v, r->p, 4); r->p += 4; return v;
}
static inline uint64_t rd_u64(Rd *r) {
    uint64_t v = 0;
    if (rd_left(r) < 8) { r->err = 1; return 0; }
    memcpy(&v, r->p, 8); r->p += 8; return v;
}
static inline float rd_f32(Rd *r) { uint32_t v = rd_u32(r); float f; memcpy(&f, &v, 4); return f; }
static inline double rd_f64(Rd *r) { uint64_t v = rd_u64(r); double f; memcpy(&f, &v, 8); return f; }
static inline void rd_bytes(Rd *r, void *dst, size_t n) {
    size_t pad = (4 - (n & 3)) & 3;
    if (rd_left(r) < n + pad) { r->err = 1; if (n) memset(dst, 0, n); return; }
    if (n) memcpy(dst, r->p, n);
    r->p += n + pad;
}
/* zeroed memory that lives until rd_free (an array or a string a decoded structure points to) */
static inline void *rd_alloc(Rd *r, size_t n) {
    if (r->err) return 0;
    if (n > VKB_ARENA_MAX || r->used + n > VKB_ARENA_MAX) { r->err = 1; return 0; }
    struct arena_blk *b = (struct arena_blk *)calloc(1, sizeof(*b) + n + 16);
    if (!b) { r->err = 1; return 0; }
    b->next = r->blk; r->blk = b; r->used += n;
    return (uint8_t *)(b + 1);
}
/* an array's element count: sane, and no larger than the bytes left could hold at one byte each */
static inline uint32_t rd_count(Rd *r) {
    uint32_t n = rd_u32(r);
    if (n > VKB_MAX_COUNT || n > rd_left(r)) { r->err = 1; return 0; }
    return n;
}
static inline char *rd_str(Rd *r) {
    uint32_t n = rd_u32(r);
    if (n > rd_left(r)) { r->err = 1; return 0; }
    char *s = (char *)rd_alloc(r, (size_t)n + 1);
    if (!s) return 0;
    rd_bytes(r, s, n);
    s[n] = 0;
    return s;
}
#endif
