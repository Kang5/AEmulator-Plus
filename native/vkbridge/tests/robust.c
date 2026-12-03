/*
 * What the host does with a guest that is broken or hostile - at the wire, not in the Vulkan sense. This is a hand-made guest
 * (raw socket, the generated encoders of g_codec.h) that sends:
 *   - traffic before the hello, a wrong protocol / command hash, headers that promise too much, unknown opcodes, a message that
 *     stops half way and a connection that is dropped in the middle of one
 *   - handles that are of the wrong kind, that were never made, that were destroyed
 *   - memory transfers that are out of range or overflow
 *   - counts that are huge
 *   - every valid message we can make, cut off at every length, and with every 4-byte unit replaced by awkward values
 * After each one the host must still answer a new connection (and, where the protocol allows the connection to go on, this one).
 * Run it against a host built with -fsanitize=address,undefined (run-desktop.sh --asan) to see what the checks cannot.
 *
 *   robust <socket>
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include "../wire.h"
#include "../g_ops.h"
#define VKB_ENC_D(v) ((uint64_t)(uintptr_t)(v))
#define VKB_ENC_N(v) ((uint64_t)(v))
#define VKB_DEC_D(r, K, T, id) ((void)(id), (T)0)
#define VKB_DEC_N(r, K, T, id) ((void)(id), (T)0)
#define vkb_pnext_dropped(n) ((void)(n))
#include "../g_codec.h"

static const char *g_sock;
static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static int dial(void) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strncpy(a.sun_path, g_sock, sizeof(a.sun_path) - 1);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { if (fd >= 0) close(fd); return -1; }
    return fd;
}
static int wfull(int fd, const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *)b;
    while (n) { ssize_t k = send(fd, p, n, MSG_NOSIGNAL); if (k < 0) { if (errno == EINTR) continue; return -1; } p += k; n -= (size_t)k; }
    return 0;
}
/* 0: got n bytes, -1: closed / timeout (ms) */
static int rfull(int fd, void *b, size_t n, int ms) {
    uint8_t *p = (uint8_t *)b;
    while (n) {
        struct pollfd pf = { fd, POLLIN, 0 };
        int pr = poll(&pf, 1, ms);
        if (pr <= 0) return -1;
        ssize_t k = read(fd, p, n);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        if (k == 0) return -1;
        p += k; n -= (size_t)k;
    }
    return 0;
}
static int send_msg(int fd, uint32_t op, const void *pl, uint32_t n) {
    uint32_t h[2] = { op, n };
    return wfull(fd, h, 8) < 0 || (n && wfull(fd, pl, n) < 0) ? -1 : 0;
}
/* the answer of a call: payload in *out (malloc), length in *n; -1 when the host closed */
static int recv_reply(int fd, uint8_t **out, uint32_t *n) {
    uint32_t len;
    if (rfull(fd, &len, 4, 5000) < 0 || len > (64u << 20)) return -1;
    *out = (uint8_t *)malloc(len ? len : 1);
    if (len && rfull(fd, *out, len, 5000) < 0) { free(*out); return -1; }
    *n = len; return 0;
}
static int hello(int fd) {
    uint32_t pl[2] = { AEMU_VK_PROTOCOL, VKB_COMMAND_HASH }; uint8_t *r; uint32_t n;
    if (send_msg(fd, VKB_OP_HELLO, pl, 8) < 0 || recv_reply(fd, &r, &n) < 0) return -1;
    uint32_t v = n >= 4 ? *(uint32_t *)r : 0; free(r);
    return v == AEMU_VK_PROTOCOL ? 0 : -1;
}
static int session(void) { int fd = dial(); if (fd < 0) return -1; if (hello(fd) < 0) { close(fd); return -1; } return fd; }
static int ping(int fd) {
    uint8_t *r; uint32_t n;
    if (send_msg(fd, VKB_OP_PING, 0, 0) < 0 || recv_reply(fd, &r, &n) < 0) return 0;
    int ok = n == 4 && *(uint32_t *)r == 1; free(r); return ok;
}
static int host_up(void) { int fd = session(); if (fd < 0) return 0; int ok = ping(fd); close(fd); return ok; }
/* true when the host has closed this connection (within ms) */
static int closed(int fd, int ms) { char c; struct pollfd pf = { fd, POLLIN, 0 }; if (poll(&pf, 1, ms) <= 0) return 0; return read(fd, &c, 1) <= 0; }
#define UP(what) CHECK(host_up(), "the host does not answer after: %s", what)

/* ---- messages of a valid session, built with the generated encoders ---- */
typedef struct { uint32_t op; Wr w; int answers; } Msg;
static uint8_t *g_rep; static uint32_t g_rep_n;
static int call(int fd, uint32_t op, Wr *w, int answers) {
    if (send_msg(fd, op, w->p, (uint32_t)w->len) < 0) return -1;
    if (!answers) return 0;
    free(g_rep); g_rep = 0;
    return recv_reply(fd, &g_rep, &g_rep_n);
}
static uint32_t rep_u32(size_t at) { uint32_t v = 0; if (g_rep && at + 4 <= g_rep_n) memcpy(&v, g_rep + at, 4); return v; }
static uint64_t rep_u64(size_t at) { uint64_t v = 0; if (g_rep && at + 8 <= g_rep_n) memcpy(&v, g_rep + at, 8); return v; }

typedef struct { int fd; uint64_t inst, pd, dev, mem; uint32_t memsize; VkPhysicalDeviceMemoryProperties mp; uint64_t queue, image; } St;
static Wr w_create_instance(void) {
    Wr w = {0};
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "robust", 1, "e", 2, VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app };
    wr_u32(&w, 1); enc_VkInstanceCreateInfo(&w, &ci); wr_u32(&w, 1);
    return w;
}
static Wr w_enum_pd(uint64_t inst, uint32_t count, int with_array) {
    Wr w = {0}; wr_u64(&w, inst); wr_u32(&w, 1); wr_u32(&w, count); wr_u32(&w, with_array); return w;
}
static Wr w_memprops(uint64_t pd) { Wr w = {0}; wr_u64(&w, pd); wr_u32(&w, 1); return w; }
static Wr w_create_device(uint64_t pd) {
    Wr w = {0}; float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &qi };
    wr_u64(&w, pd); wr_u32(&w, 1); enc_VkDeviceCreateInfo(&w, &di); wr_u32(&w, 1);
    return w;
}
static Wr w_alloc(uint64_t dev, uint64_t size, uint32_t type) {
    Wr w = {0}; VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, size, type };
    wr_u64(&w, dev); wr_u32(&w, 1); enc_VkMemoryAllocateInfo(&w, &ai); wr_u32(&w, 1);
    return w;
}
static int mk_queue(St *s);
static int mk_image(St *s, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, int bind, uint64_t *id);
/* instance, physical device, device, 4 KiB of host visible memory: everything the destructive tests need, on a new connection */
static int setup(St *s) {
    memset(s, 0, sizeof *s);
    s->fd = session(); if (s->fd < 0) return -1;
    Wr w = w_create_instance();
    int r = call(s->fd, VKB_OP_vkCreateInstance, &w, 1); free(w.p);
    if (r < 0 || rep_u32(0) != 0) return -1;
    s->inst = rep_u64(4);
    w = w_enum_pd(s->inst, 1, 1); r = call(s->fd, VKB_OP_vkEnumeratePhysicalDevices, &w, 1); free(w.p);
    if (r < 0 || (rep_u32(0) != 0 && rep_u32(0) != (uint32_t)VK_INCOMPLETE) || rep_u32(8) < 1) return -1;
    s->pd = rep_u64(12);
    w = w_memprops(s->pd); r = call(s->fd, VKB_OP_vkGetPhysicalDeviceMemoryProperties, &w, 1); free(w.p);
    if (r < 0) return -1;
    Rd rd; rd_init(&rd, g_rep, g_rep_n); dec_VkPhysicalDeviceMemoryProperties(&rd, &s->mp);
    if (rd.err) return -1;
    w = w_create_device(s->pd); r = call(s->fd, VKB_OP_vkCreateDevice, &w, 1); free(w.p);
    if (r < 0 || rep_u32(0) != 0) return -1;
    s->dev = rep_u64(4);
    int type = -1;
    for (uint32_t i = 0; i < s->mp.memoryTypeCount; i++) if ((s->mp.memoryTypes[i].propertyFlags & 3) == 3) { type = (int)i; break; }   /* visible + coherent */
    if (type < 0) return -1;
    s->memsize = 4096;
    w = w_alloc(s->dev, s->memsize, (uint32_t)type); r = call(s->fd, VKB_OP_vkAllocateMemory, &w, 1); free(w.p);
    if (r < 0 || rep_u32(0) != 0) return -1;
    s->mem = rep_u64(4);
    if (mk_queue(s) < 0 || mk_image(s, 64, 64, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 1, &s->image) < 0) return -1;
    return 0;
}

/* ---- a queue and an image that can be presented (for VKB_OP_PRESENT) ---- */
static int mk_image(St *s, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, int bind, uint64_t *id) {
    Wr x = {0};
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, 0, VK_IMAGE_TYPE_2D, fmt, { w, h, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED };
    wr_u64(&x, s->dev); wr_u32(&x, 1); enc_VkImageCreateInfo(&x, &ii); wr_u32(&x, 1);
    int r = call(s->fd, VKB_OP_vkCreateImage, &x, 1); free(x.p);
    if (r < 0 || rep_u32(0) != 0) return -1;
    *id = rep_u64(4);
    if (!bind) return 0;
    x = (Wr){0}; wr_u64(&x, s->dev); wr_u64(&x, *id); wr_u32(&x, 1);
    r = call(s->fd, VKB_OP_vkGetImageMemoryRequirements, &x, 1); free(x.p);
    if (r < 0) return -1;
    Rd rd; rd_init(&rd, g_rep, g_rep_n); VkMemoryRequirements rq; dec_VkMemoryRequirements(&rd, &rq);
    if (rd.err || !rq.memoryTypeBits) return -1;
    uint32_t type = 0; while (!(rq.memoryTypeBits & (1u << type))) type++;
    x = w_alloc(s->dev, rq.size, type); r = call(s->fd, VKB_OP_vkAllocateMemory, &x, 1); free(x.p);
    if (r < 0 || rep_u32(0) != 0) return -1;
    uint64_t mem = rep_u64(4);
    x = (Wr){0}; wr_u64(&x, s->dev); wr_u64(&x, *id); wr_u64(&x, mem); wr_u64(&x, 0);
    r = call(s->fd, VKB_OP_vkBindImageMemory, &x, 1); free(x.p);
    return r < 0 || rep_u32(0) != 0 ? -1 : 0;
}
static int mk_queue(St *s) {
    Wr x = {0}; wr_u64(&x, s->dev); wr_u32(&x, 0); wr_u32(&x, 0); wr_u32(&x, 1);
    int r = call(s->fd, VKB_OP_vkGetDeviceQueue, &x, 1); free(x.p);
    if (r < 0) return -1;
    s->queue = rep_u64(0);
    return s->queue ? 0 : -1;
}
static Wr w_present(uint64_t q, const uint64_t *sems, uint32_t n, uint64_t image) {
    Wr w = {0}; wr_u64(&w, q); wr_u32(&w, n); for (uint32_t i = 0; i < n; i++) wr_u64(&w, sems[i]); wr_u64(&w, image); return w;
}
static Wr w_memwrite(uint64_t id, uint64_t off, uint64_t size, uint32_t bytes) {
    Wr w = {0}; wr_u64(&w, id); wr_u64(&w, off); wr_u64(&w, size);
    uint8_t *b = (uint8_t *)calloc(1, bytes ? bytes : 1); for (uint32_t i = 0; i < bytes; i++) b[i] = (uint8_t)(i * 7 + 1);
    wr_bytes(&w, b, bytes); free(b); return w;
}
static Wr w_memread(uint64_t id, uint64_t off, uint64_t size) { Wr w = {0}; wr_u64(&w, id); wr_u64(&w, off); wr_u64(&w, size); return w; }

/* ---- the cases ---- */
static void t_protocol(void) {
    int fd = dial(); CHECK(fd >= 0, "cannot connect");
    send_msg(fd, VKB_OP_PING, 0, 0);
    CHECK(closed(fd, 3000), "a message before the hello was not refused"); close(fd);
    UP("ping before hello");

    uint32_t bad[2][2] = { { AEMU_VK_PROTOCOL + 1, VKB_COMMAND_HASH }, { AEMU_VK_PROTOCOL, VKB_COMMAND_HASH ^ 1 } };
    for (int i = 0; i < 2; i++) {
        fd = dial(); uint8_t *r; uint32_t n;
        send_msg(fd, VKB_OP_HELLO, bad[i], 8);
        CHECK(recv_reply(fd, &r, &n) == 0 && n == 4 && *(uint32_t *)r == 0, "a wrong hello %d was accepted", i);
        send_msg(fd, VKB_OP_PING, 0, 0);
        CHECK(closed(fd, 3000), "the connection went on after a refused hello %d", i); close(fd);
    }
    fd = dial(); send_msg(fd, VKB_OP_HELLO, bad[0], 3);          /* a short hello */
    uint8_t *r; uint32_t n; CHECK(recv_reply(fd, &r, &n) == 0 && n == 4 && *(uint32_t *)r == 0, "a short hello was accepted"); close(fd);
    UP("bad hellos");

    fd = session();
    uint32_t big[2] = { VKB_OP_PING, VKB_MAX_MSG + 1 }; wfull(fd, big, 8);
    CHECK(closed(fd, 3000), "a header promising %u bytes was not refused", VKB_MAX_MSG + 1); close(fd);
    fd = session(); big[1] = 0xFFFFFFFFu; wfull(fd, big, 8);
    CHECK(closed(fd, 3000), "a header promising 4 GiB was not refused"); close(fd);
    UP("oversize header");

    uint32_t ops[] = { 0, VKB_OP_MEM_SYNC + 1, 0xFF, 0x100 + VKB_COMMAND_COUNT, 0x100 + VKB_COMMAND_COUNT + 1, 0x7FFFFFFF, 0xFFFFFFFFu };
    for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; i++) {
        fd = session(); send_msg(fd, ops[i], 0, 0);
        CHECK(closed(fd, 3000), "unknown opcode %#x was not refused", ops[i]); close(fd);
    }
    UP("unknown opcodes");

    /* the shared-memory messages: no descriptor, a descriptor with a device that is not one, a sync of memory that is not there */
    { Wr w; memset(&w, 0, sizeof w); wr_u64(&w, 12345); wr_u32(&w, 0); wr_u64(&w, 4096);
      fd = session(); send_msg(fd, VKB_OP_ALLOC_SHARED, w.p, (uint32_t)w.len);
      CHECK(closed(fd, 3000), "VKB_OP_ALLOC_SHARED without a descriptor was not refused"); close(fd);
      fd = session();
      int mf = (int)syscall(SYS_memfd_create, "robust", 1u);
      if (mf >= 0) {
          uint32_t hd[2] = { VKB_OP_ALLOC_SHARED, (uint32_t)w.len };
          struct iovec iov[2] = { { hd, 8 }, { w.p, w.len } };
          union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u; memset(&u, 0, sizeof u);
          struct msghdr m; memset(&m, 0, sizeof m); m.msg_iov = iov; m.msg_iovlen = 2; m.msg_control = u.b; m.msg_controllen = sizeof u.b;
          struct cmsghdr *cm = CMSG_FIRSTHDR(&m); cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int)); memcpy(CMSG_DATA(cm), &mf, sizeof(int));
          CHECK(sendmsg(fd, &m, MSG_NOSIGNAL) > 0, "sendmsg");
          CHECK(closed(fd, 3000), "VKB_OP_ALLOC_SHARED for a device that does not exist was not refused");
          close(mf);
      }
      close(fd); free(w.p);
      memset(&w, 0, sizeof w); wr_u64(&w, 777); wr_u64(&w, 0); wr_u64(&w, 4096); wr_u32(&w, 1);
      fd = session(); send_msg(fd, VKB_OP_MEM_SYNC, w.p, (uint32_t)w.len);
      CHECK(closed(fd, 3000), "VKB_OP_MEM_SYNC of memory that is not there was not refused"); close(fd); free(w.p); }
    UP("shared memory messages");

    fd = session(); uint32_t half[2] = { VKB_OP_PING, 64 }; wfull(fd, half, 8); wfull(fd, "abcd", 4); close(fd);    /* promises 64, sends 4, vanishes */
    fd = session(); wfull(fd, half, 5); close(fd);                                                              /* vanishes inside the header */
    fd = session(); close(fd);
    usleep(100000);
    UP("messages cut by a disconnect");
    for (int i = 0; i < 64; i++) { fd = dial(); if (fd >= 0) close(fd); }                                         /* many connections that say nothing */
    UP("connections that never speak");
}

static void t_handles(void) {
    St s;
    CHECK(setup(&s) == 0, "setup failed");
    int fd = s.fd;
    /* the right handle works ... */
    Wr w = w_enum_pd(s.inst, 1, 1); CHECK(call(fd, VKB_OP_vkEnumeratePhysicalDevices, &w, 1) == 0 && (rep_u32(0) == 0 || rep_u32(0) == (uint32_t)VK_INCOMPLETE), "enumerate"); free(w.p);
    /* ... of the wrong kind: refused, and the connection goes on */
    uint64_t wrong[] = { s.dev, s.pd, s.mem, 0xFFFFFFFFFFFFFFFFull, 0x123456789ull, 9999 };
    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        w = w_enum_pd(wrong[i], 1, 1);
        CHECK(call(fd, VKB_OP_vkEnumeratePhysicalDevices, &w, 1) == 0 && rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "an id of the wrong kind (%llu) was used: result %d", (unsigned long long)wrong[i], (int)rep_u32(0));
        free(w.p);
        w = w_alloc(wrong[i], 4096, 0);
        CHECK(call(fd, VKB_OP_vkAllocateMemory, &w, 1) == 0 && (rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED || wrong[i] == s.dev), "vkAllocateMemory on id %llu: result %d", (unsigned long long)wrong[i], (int)rep_u32(0));
        free(w.p);
        w = w_memwrite(wrong[i], 0, 4, 4);                                   /* memory ids: also kind checked (a bad write ends the connection) */
        send_msg(fd, VKB_OP_MEM_WRITE, w.p, (uint32_t)w.len); free(w.p);
        if (wrong[i] != s.mem) { CHECK(closed(fd, 3000), "a memory write to id %llu (not memory) was not refused", (unsigned long long)wrong[i]); close(fd); CHECK(setup(&s) == 0, "setup"); fd = s.fd; }
    }
    CHECK(ping(fd), "connection lost after wrong ids");
    /* destroyed objects: the id is gone */
    Wr d = {0}; wr_u64(&d, s.inst); send_msg(fd, VKB_OP_vkDestroyInstance, d.p, (uint32_t)d.len);
    w = w_enum_pd(s.inst, 1, 1);
    CHECK(call(fd, VKB_OP_vkEnumeratePhysicalDevices, &w, 1) == 0 && rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "an instance id works after vkDestroyInstance: %d", (int)rep_u32(0)); free(w.p);
    send_msg(fd, VKB_OP_vkDestroyInstance, d.p, (uint32_t)d.len);      /* destroyed twice */
    w = w_alloc(s.dev, 4096, 0);
    CHECK(call(fd, VKB_OP_vkAllocateMemory, &w, 1) == 0 && rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "a device id works after its instance was destroyed: %d", (int)rep_u32(0)); free(w.p);
    free(d.p);
    CHECK(ping(fd), "connection lost after use of destroyed ids");
    close(fd);
    UP("handle kinds");
}

static void t_memory(void) {
    St s; uint8_t *want = (uint8_t *)malloc(4096);
    for (int i = 0; i < 4096; i++) want[i] = (uint8_t)(i * 7 + 1);
    CHECK(setup(&s) == 0, "setup failed");
    /* a good round trip */
    Wr w = w_memwrite(s.mem, 0, 4096, 4096); send_msg(s.fd, VKB_OP_MEM_WRITE, w.p, (uint32_t)w.len); free(w.p);
    w = w_memread(s.mem, 0, 4096);
    CHECK(call(s.fd, VKB_OP_MEM_READ, &w, 1) == 0 && g_rep_n == 4 + 4096 && rep_u32(0) == 1 && !memcmp(g_rep + 4, want, 4096), "write/read round trip (%u bytes)", g_rep_n);
    free(w.p);
    /* an odd range */
    w = w_memwrite(s.mem, 5, 11, 11); send_msg(s.fd, VKB_OP_MEM_WRITE, w.p, (uint32_t)w.len); free(w.p);
    w = w_memread(s.mem, 5, 11); CHECK(call(s.fd, VKB_OP_MEM_READ, &w, 1) == 0 && g_rep_n == 4 + 12 && rep_u32(0) == 1 && !memcmp(g_rep + 4, want, 11), "unaligned range (%u bytes)", g_rep_n); free(w.p);
    /* reads out of range are answered "no" and the connection goes on */
    struct { uint64_t off, size; } rd[] = { { 0, 4097 }, { 4096, 1 }, { 4097, 0 }, { ~0ull, 2 }, { 1, ~0ull }, { 0, 1ull << 63 }, { 0, VKB_MAX_MSG }, { ~0ull, ~0ull } };
    for (unsigned i = 0; i < sizeof rd / sizeof rd[0]; i++) {
        w = w_memread(s.mem, rd[i].off, rd[i].size);
        CHECK(call(s.fd, VKB_OP_MEM_READ, &w, 1) == 0 && rep_u32(0) == 0, "a read of [%llu +%llu] was answered %u", (unsigned long long)rd[i].off, (unsigned long long)rd[i].size, rep_u32(0));
        free(w.p);
    }
    w = w_memread(s.mem + 1000, 0, 16); CHECK(call(s.fd, VKB_OP_MEM_READ, &w, 1) == 0 && rep_u32(0) == 0, "a read of unknown memory"); free(w.p);
    CHECK(ping(s.fd), "connection lost after bad reads");
    close(s.fd);
    /* writes that are out of range, or shorter than they say, end the connection (a fresh state for each) */
    struct { uint64_t off, size; uint32_t bytes; } wr[] = { { 0, 4097, 4097 }, { 4096, 1, 1 }, { ~0ull, 2, 2 }, { 1, ~0ull, 4 }, { 0, 64, 4 }, { 0, 1ull << 40, 8 }, { 4090, 7, 8 } };
    for (unsigned i = 0; i < sizeof wr / sizeof wr[0]; i++) {
        CHECK(setup(&s) == 0, "setup failed");
        w = w_memwrite(s.mem, wr[i].off, wr[i].size, wr[i].bytes); send_msg(s.fd, VKB_OP_MEM_WRITE, w.p, (uint32_t)w.len); free(w.p);
        CHECK(closed(s.fd, 3000), "a write of [%llu +%llu] with %u bytes was not refused", (unsigned long long)wr[i].off, (unsigned long long)wr[i].size, wr[i].bytes);
        close(s.fd);
    }
    free(want);
    UP("memory transfers");
}


static void t_present(void) {
    St s; CHECK(setup(&s) == 0, "setup failed");
    int fd = s.fd;
    /* a good one, twice (the host keeps its buffer), and a bigger image after it (the buffer grows) */
    Wr w = w_present(s.queue, 0, 0, s.image);
    for (int i = 0; i < 2; i++) {
        CHECK(call(fd, VKB_OP_PRESENT, &w, 1) == 0 && rep_u32(0) == 0 && rep_u32(4) == 64 && rep_u32(8) == 64 && rep_u32(12) == 4 && g_rep_n == 16 + 64 * 64 * 4, "a present: result %d, %ux%u, %u bytes", (int)rep_u32(0), rep_u32(4), rep_u32(8), g_rep_n);
    }
    free(w.p);
    uint64_t big; CHECK(mk_image(&s, 160, 120, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1, &big) == 0, "big image");
    w = w_present(s.queue, 0, 0, big);
    CHECK(call(fd, VKB_OP_PRESENT, &w, 1) == 0 && rep_u32(0) == 0 && rep_u32(4) == 160 && rep_u32(8) == 120 && g_rep_n == 16 + 160 * 120 * 4, "a bigger present: result %d, %u bytes", (int)rep_u32(0), g_rep_n);
    free(w.p);
    /* refused with an answer, and the connection goes on */
    uint64_t unbound, notsrc, odd, sem = 0;
    CHECK(mk_image(&s, 64, 64, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &unbound) == 0, "unbound image");
    CHECK(mk_image(&s, 64, 64, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 1, &notsrc) == 0, "image without TRANSFER_SRC");
    CHECK(mk_image(&s, 64, 64, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1, &odd) == 0, "image of a format that is not shown");
    Wr sw = {0}; VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    wr_u64(&sw, s.dev); wr_u32(&sw, 1); enc_VkSemaphoreCreateInfo(&sw, &sci); wr_u32(&sw, 1);
    CHECK(call(fd, VKB_OP_vkCreateSemaphore, &sw, 1) == 0 && rep_u32(0) == 0, "semaphore"); sem = rep_u64(4); free(sw.p);
    uint64_t many[65]; for (int i = 0; i < 65; i++) many[i] = sem;
    struct { const char *what; uint64_t q; uint64_t img; const uint64_t *sems; uint32_t n; } bad[] = {
        { "an image that has no memory", s.queue, unbound, 0, 0 },
        { "an image that cannot be copied from", s.queue, notsrc, 0, 0 },
        { "a format that is not shown", s.queue, odd, 0, 0 },
        { "a queue id that is no queue", s.dev, s.image, 0, 0 },
        { "an image id that is no image", s.queue, s.mem, 0, 0 },
        { "ids that were never made", 777777, 888888, 0, 0 },
        { "ids of zero", 0, 0, 0, 0 },
        { "a semaphore id that is no semaphore", s.queue, s.image, &s.image, 1 },
        { "65 semaphores", s.queue, s.image, many, 65 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        Wr x = w_present(bad[i].q, bad[i].sems, bad[i].n > 64 ? 64 : bad[i].n, bad[i].img);
        if (bad[i].n > 64) { x.p[8] = (uint8_t)bad[i].n; }          /* (the count says 65, the rest of the message is as for 64) */
        CHECK(call(fd, VKB_OP_PRESENT, &x, 1) == 0 && rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED && g_rep_n == 4, "a present of %s: result %d, %u bytes", bad[i].what, (int)rep_u32(0), g_rep_n);
        free(x.p);
    }
    CHECK(ping(fd), "connection lost after refused presents");
    /* a destroyed image, then the device destroyed with the present's buffer still on it */
    Wr dx = {0}; wr_u64(&dx, s.dev); wr_u64(&dx, s.image); send_msg(fd, VKB_OP_vkDestroyImage, dx.p, (uint32_t)dx.len); free(dx.p);
    w = w_present(s.queue, 0, 0, s.image);
    CHECK(call(fd, VKB_OP_PRESENT, &w, 1) == 0 && rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "a present of a destroyed image: %d", (int)rep_u32(0)); free(w.p);
    dx = (Wr){0}; wr_u64(&dx, s.dev); send_msg(fd, VKB_OP_vkDestroyDevice, dx.p, (uint32_t)dx.len); free(dx.p);
    CHECK(ping(fd), "connection lost after the device was destroyed");
    close(fd);
    /* a device that is left with a present's buffers on it when the guest goes away */
    CHECK(setup(&s) == 0, "setup failed");
    w = w_present(s.queue, 0, 0, s.image);
    CHECK(call(s.fd, VKB_OP_PRESENT, &w, 1) == 0 && rep_u32(0) == 0, "a present"); free(w.p);
    close(s.fd);
    usleep(200000);
    UP("present");
}

static void t_counts(void) {
    St s; CHECK(setup(&s) == 0, "setup failed");
    uint32_t counts[] = { 0xFFFFFFFFu, 0x80000000u, VKB_MAX_COUNT + 1, VKB_MAX_COUNT, 0x100000 };
    for (unsigned i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        Wr w = w_enum_pd(s.inst, counts[i], 1);
        int r = call(s.fd, VKB_OP_vkEnumeratePhysicalDevices, &w, 1); free(w.p);
        CHECK(r == 0, "the host closed on an array of %u", counts[i]);
        if (r < 0) { close(s.fd); CHECK(setup(&s) == 0, "setup"); }
    }
    /* a string, an array, a block that claim more than the message holds */
    Wr w = {0}; wr_u32(&w, 1); wr_u32(&w, 0);                      /* a vkCreateInstance whose first string says it is huge */
    wr_u32(&w, 1); wr_u32(&w, 0xFFFFFFF0u);
    int r = call(s.fd, VKB_OP_vkCreateInstance, &w, 1); free(w.p);
    CHECK(r == 0 && rep_u32(0) == (uint32_t)VK_ERROR_INITIALIZATION_FAILED, "an oversized string in a message: %d", (int)rep_u32(0));
    CHECK(ping(s.fd), "connection lost after oversized fields");
    close(s.fd);
    UP("counts");
}

/* ---- every valid message, cut and altered ---- */
typedef struct { const char *name; uint32_t op; int answers; Wr (*make)(const St *); } Case;
static Wr m_create_instance(const St *s) { (void)s; return w_create_instance(); }
static Wr m_enum(const St *s) { return w_enum_pd(s->inst, 4, 1); }
static Wr m_memprops(const St *s) { return w_memprops(s->pd); }
static Wr m_create_device(const St *s) { return w_create_device(s->pd); }
static Wr m_alloc(const St *s) { return w_alloc(s->dev, 4096, 0); }
static Wr m_free_mem(const St *s) { Wr w = {0}; wr_u64(&w, s->dev); wr_u64(&w, s->mem); wr_u32(&w, 0); return w; }
static Wr m_fence(const St *s) { Wr w = {0}; VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; wr_u64(&w, s->dev); wr_u32(&w, 1); enc_VkFenceCreateInfo(&w, &fi); wr_u32(&w, 1); return w; }
static Wr m_buffer(const St *s) {
    Wr w = {0}; VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    wr_u64(&w, s->dev); wr_u32(&w, 1); enc_VkBufferCreateInfo(&w, &bi); wr_u32(&w, 1); return w;
}
static Wr m_shader(const St *s) {
    Wr w = {0}; uint32_t spv[5] = { 0x07230203, 0x00010000, 0, 1, 0 };       /* a header and nothing else: the driver must say no */
    VkShaderModuleCreateInfo si = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof spv, spv };
    wr_u64(&w, s->dev); wr_u32(&w, 1); enc_VkShaderModuleCreateInfo(&w, &si); wr_u32(&w, 1); return w;
}
static Wr m_wait(const St *s) { (void)s; Wr w = {0}; wr_u64(&w, s->dev); wr_u32(&w, 0); wr_u32(&w, 0); wr_u32(&w, 1); wr_u64(&w, 1000); return w; }
static Wr m_present(const St *s) { return w_present(s->queue, 0, 0, s->image); }
static Wr m_pool(const St *s) { Wr w = {0}; VkCommandPoolCreateInfo ci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, 0, 0 }; wr_u64(&w, s->dev); wr_u32(&w, 1); enc_VkCommandPoolCreateInfo(&w, &ci); wr_u32(&w, 1); return w; }
static const Case g_cases[] = {
    { "vkCreateInstance", VKB_OP_vkCreateInstance, 1, m_create_instance },
    { "vkEnumeratePhysicalDevices", VKB_OP_vkEnumeratePhysicalDevices, 1, m_enum },
    { "vkGetPhysicalDeviceMemoryProperties", VKB_OP_vkGetPhysicalDeviceMemoryProperties, 1, m_memprops },
    { "vkCreateDevice", VKB_OP_vkCreateDevice, 1, m_create_device },
    { "vkAllocateMemory", VKB_OP_vkAllocateMemory, 1, m_alloc },
    { "vkFreeMemory", VKB_OP_vkFreeMemory, 0, m_free_mem },
    { "vkCreateFence", VKB_OP_vkCreateFence, 1, m_fence },
    { "vkCreateBuffer", VKB_OP_vkCreateBuffer, 1, m_buffer },
    { "vkCreateShaderModule", VKB_OP_vkCreateShaderModule, 1, m_shader },
    { "vkWaitForFences", VKB_OP_vkWaitForFences, 1, m_wait },
    { "vkCreateCommandPool", VKB_OP_vkCreateCommandPool, 1, m_pool },
    { "present", VKB_OP_PRESENT, 1, m_present },
};
/* sends one message and, if it answers, reads the answer; then pings. 0: fine, -1: the connection is gone */
static int exchange(int fd, const Case *c, const void *p, uint32_t n) {
    if (send_msg(fd, c->op, p, n) < 0) return -1;
    if (c->answers) { uint8_t *r; uint32_t rn; if (recv_reply(fd, &r, &rn) < 0) return -1; free(r); }
    return ping(fd) ? 0 : -1;
}
static void t_truncate(void) {
    for (unsigned k = 0; k < sizeof g_cases / sizeof g_cases[0]; k++) {
        const Case *c = &g_cases[k];
        St s; CHECK(setup(&s) == 0, "setup failed");
        Wr w = c->make(&s);
        int bad = 0;
        for (size_t n = 0; n < w.len && bad < 3; n++) {
            if (exchange(s.fd, c, w.p, (uint32_t)n) < 0) {
                CHECK(0, "%s cut to %zu of %zu bytes: connection lost", c->name, n, w.len); bad++;
                close(s.fd); CHECK(setup(&s) == 0, "setup failed"); if (s.fd < 0) return;
            }
        }
        free(w.p); close(s.fd);
        UP(c->name);
    }
}
static void t_mutate(void) {
    static const uint32_t vals[] = { 0, 1, 2, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0x10000, 0x400000, 0x400001, 0xDEADBEEFu };
    for (unsigned k = 0; k < sizeof g_cases / sizeof g_cases[0]; k++) {
        const Case *c = &g_cases[k];
        St s; CHECK(setup(&s) == 0, "setup failed");
        Wr w = c->make(&s);
        uint8_t *m = (uint8_t *)malloc(w.len);
        int bad = 0;
        for (size_t at = 0; at + 4 <= w.len && bad < 3; at += 4) {
            for (unsigned v = 0; v < sizeof vals / sizeof vals[0] && bad < 3; v++) {
                memcpy(m, w.p, w.len); memcpy(m + at, &vals[v], 4);
                /* a changed handle id may name another object: that is allowed, only the connection and the process must live */
                if (exchange(s.fd, c, m, (uint32_t)w.len) < 0) {
                    CHECK(0, "%s with unit %zu = %#x: connection lost", c->name, at / 4, vals[v]); bad++;
                    close(s.fd);
                    if (!host_up()) { CHECK(0, "the host is DOWN after %s unit %zu = %#x", c->name, at / 4, vals[v]); return; }
                    CHECK(setup(&s) == 0, "setup failed"); if (s.fd < 0) return;
                }
            }
        }
        free(m); free(w.p); close(s.fd);
        UP(c->name);
    }
}
/* random bytes behind every opcode, no handle exists yet (so nothing reaches the driver but the calls that take none) */
static void t_random(void) {
    uint64_t x = 0x9E3779B97F4A7C15ull;
#define RND() (x ^= x << 13, x ^= x >> 7, x ^= x << 17, x)
    for (uint32_t op = VKB_OP_FIRST_CMD; op < VKB_OP_FIRST_CMD + VKB_COMMAND_COUNT; op++) {
        if (op == VKB_OP_vkCreateInstance) continue;       /* (reaches the driver with random flags: not a wire test) */
        int fd = session(); CHECK(fd >= 0, "session");
        for (int i = 0; i < 40; i++) {
            uint8_t b[300]; uint32_t n = (uint32_t)(RND() % sizeof b);
            for (uint32_t j = 0; j < n; j++) b[j] = (uint8_t)RND();
            if (i & 1) for (uint32_t j = 0; j + 4 <= n; j += 4) if (RND() & 1) { uint32_t v = (uint32_t)(RND() % 6); memcpy(b + j, &v, 4); }   /* small numbers: ids, counts, flags */
            send_msg(fd, op, b, n);
        }
        uint8_t *r; uint32_t rn;
        int ok = 1;
        /* drain whatever was answered, then check the connection with a ping (answers come in order) */
        send_msg(fd, VKB_OP_PING, 0, 0);
        for (;;) {
            if (recv_reply(fd, &r, &rn) < 0) { ok = 0; break; }
            int is_ping = rn == 4 && *(uint32_t *)r == 1; free(r);
            if (is_ping) break;
        }
        CHECK(ok, "random messages to opcode %u ended the connection", op);
        close(fd);
        if (!host_up()) { CHECK(0, "the host is DOWN after random messages to opcode %u", op); return; }
    }
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: robust <socket>\n"); return 2; }
    g_sock = argv[1];
    CHECK(host_up(), "the host does not answer");
    t_protocol(); fprintf(stderr, "robust: protocol done\n");
    t_handles();  fprintf(stderr, "robust: handles done\n");
    t_memory();   fprintf(stderr, "robust: memory done\n");
    t_counts();   fprintf(stderr, "robust: counts done\n");
    t_present();  fprintf(stderr, "robust: present done\n");
    t_truncate(); fprintf(stderr, "robust: truncation done\n");
    t_mutate();   fprintf(stderr, "robust: mutation done\n");
    t_random();   fprintf(stderr, "robust: random done\n");
    fprintf(stderr, "robust: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
