/*
 * libaemuvk.so - the host side of the Vulkan bridge (see guest.c): the application's Vulkan for guest programs.
 *
 * VkHost.start(path) listens on a unix socket. A guest process is one connection and one thread here; the thread plays the
 * guest's command stream (g_host.h, generated) on the phone's real Vulkan (the loader's libvulkan.so, every call goes through
 * its exported entry points). Objects the guest creates are numbered by this side: the guest only ever holds ids, a table per
 * connection turns an id back into the real handle, and checks that it is of the kind the call expects (the guest is not
 * trusted: nothing it sends is used before it is checked - see wire.h for the reads and the table for the handles).
 *
 * Memory the guest maps is a copy: the guest keeps a shadow of the mapped range and sends what it changed (VKB_OP_MEM_WRITE)
 * before the GPU may read it, and asks for what the GPU wrote (VKB_OP_MEM_READ) after it is done. Here that is a persistent
 * vkMapMemory of the whole allocation, flushed / invalidated around the copies.
 *
 * Built for Android (JNI at the end) and for a desktop test (tests/hostmain.c, no JNI).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <sys/un.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include "wire.h"
#include "g_ops.h"

#ifdef __ANDROID__
#include <android/log.h>
#include <jni.h>
#define LOGV(...) __android_log_print(ANDROID_LOG_INFO, "aemu-vk", __VA_ARGS__)
#else
#define LOGV(...) do { fprintf(stderr, "aemu-vk: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif
static void vkh_log(const char *fmt, ...) {
    char b[256];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    LOGV("%s", b);
}

/* ---- the objects of one guest process ---- */
typedef struct ent {
    uint64_t id, real, parent;
    int kind;
    void *user;                         /* a memory's mapping */
    struct ent *next_id, *next_real;    /* hash chains */
} ent;
#define BUCKETS 4096
typedef struct Conn {
    int fd;
    ent *by_id[BUCKETS], *by_real[BUCKETS];
    uint64_t next_id;
    uint64_t last_pd;                   /* the physical device id the guest used last (see vkh_id_of) */
    size_t count;
    int sendfd;                                                         /* a descriptor that goes out with the reply (SCM_RIGHTS), -1: none */
    const void *tail; size_t tail_len;                                  /* a reply's last block, sent straight from where it lives (the presenter's mapping) instead of copied into the reply first */
} Conn;

typedef struct { void *ptr; VkDeviceSize size; VkDevice dev; VkDeviceMemory mem; VkDeviceSize atom; void *span; size_t span_len; void *ahb; } MemInfo;   /* span: the pages shared with the guest (VKB_OP_ALLOC_SHARED); ahb: the AHardwareBuffer behind them when the host made them (alloc_shared_ahb) */
static void ahb_release_buf(void *ahb);

static inline unsigned h_id(uint64_t id) { return (unsigned)((id * 0x9E3779B97F4A7C15ull) >> 52) & (BUCKETS - 1); }
static inline unsigned h_real(int kind, uint64_t real) { return (unsigned)(((real ^ ((uint64_t)kind << 56)) * 0x9E3779B97F4A7C15ull) >> 52) & (BUCKETS - 1); }

static ent *tbl_find_id(Conn *c, uint64_t id) {
    for (ent *e = c->by_id[h_id(id)]; e; e = e->next_id) if (e->id == id) return e;
    return 0;
}
static ent *tbl_find_real(Conn *c, int kind, uint64_t real) {
    for (ent *e = c->by_real[h_real(kind, real)]; e; e = e->next_real) if (e->real == real && e->kind == kind) return e;
    return 0;
}
/* a physical device is an object of ONE instance: some drivers answer two instances with the same handle, and the guest must get two objects then (the loader
 * writes the instance it belongs to into the object: one object for two instances is freed with the first and used after it by the second) */
static ent *tbl_find_real_in(Conn *c, int kind, uint64_t real, uint64_t parent) {
    for (ent *e = c->by_real[h_real(kind, real)]; e; e = e->next_real) if (e->real == real && e->kind == kind && e->parent == parent) return e;
    return 0;
}
static uint64_t vkh_id_of(Conn *c, int kind, uint64_t real) {
    if (!real) return 0;
    ent *e = tbl_find_real(c, kind, real);
    if (e && kind == K_PhysicalDevice && e->id != c->last_pd) {       /* (two instances can have the same physical device handle: the one the guest is using) */
        for (ent *f = c->by_real[h_real(kind, real)]; f; f = f->next_real) if (f->real == real && f->kind == kind && f->id == c->last_pd) return f->id;
    }
    return e ? e->id : 0;
}
/* a handle the driver just made (or one the guest asks for again: a queue, a physical device) */
static uint64_t vkh_add(Conn *c, int kind, uint64_t real, uint64_t parent) {
    if (!real) return 0;
    ent *e = kind == K_PhysicalDevice ? tbl_find_real_in(c, kind, real, parent) : tbl_find_real(c, kind, real);
    if (e) return e->id;
    e = (ent *)calloc(1, sizeof(*e));
    if (!e) return 0;
    e->id = ++c->next_id; e->real = real; e->kind = kind; e->parent = parent;
    unsigned a = h_id(e->id), b = h_real(kind, real);
    e->next_id = c->by_id[a]; c->by_id[a] = e;
    e->next_real = c->by_real[b]; c->by_real[b] = e;
    c->count++;
    return e->id;
}
static void ent_free(Conn *c, ent *e) {
    if (e->kind == K_DeviceMemory && e->user && ((MemInfo *)e->user)->span) munmap(((MemInfo *)e->user)->span, ((MemInfo *)e->user)->span_len);
    if (e->kind == K_DeviceMemory && e->user && ((MemInfo *)e->user)->ahb) ahb_release_buf(((MemInfo *)e->user)->ahb);   /* (after the unmap: the buffer may go) */   /* (the driver let go of the pages before: see h_vkFreeMemory / conn_cleanup) */
    if ((e->kind == K_DeviceMemory || e->kind == K_Image || e->kind == K_Device) && e->user) free(e->user);   /* (a queue's user is a number) */
    free(e);
    c->count--;
}
static void vkh_remove_ent(Conn *c, ent *e) {
    for (ent **pp = &c->by_id[h_id(e->id)]; *pp; pp = &(*pp)->next_id) if (*pp == e) { *pp = e->next_id; break; }
    for (ent **pp = &c->by_real[h_real(e->kind, e->real)]; *pp; pp = &(*pp)->next_real) if (*pp == e) { *pp = e->next_real; break; }
    ent_free(c, e);
}
static void vkh_remove(Conn *c, int kind, uint64_t real) {
    ent *e = tbl_find_real(c, kind, real);
    if (e) vkh_remove_ent(c, e);
}
/* what belonged to an object that is gone (a pool's command buffers, a device's queues and memory ...) */
static void vkh_remove_children(Conn *c, uint64_t id) {
    if (!id) return;
    for (int again = 1; again;) {
        again = 0;
        for (unsigned b = 0; b < BUCKETS; b++) {
            for (ent *e = c->by_id[b]; e; e = e->next_id) {
                if (e->parent != id) continue;
                uint64_t cid = e->id;
                vkh_remove_ent(c, e);                       /* (this very entry: a physical device of another instance may have the same handle) */
                vkh_remove_children(c, cid);
                again = 1;
                break;                      /* the chain changed */
            }
            if (again) break;
        }
    }
}
/* the real handle of an id the guest sent, of the kind the call needs; 0 is VK_NULL_HANDLE */
static uint64_t vkh_lookup(Rd *r, int kind, uint64_t id) {
    if (!id) return 0;
    ent *e = tbl_find_id((Conn *)r->ctx, id);
    if (e && kind == K_PhysicalDevice && e->kind == kind) ((Conn *)r->ctx)->last_pd = id;
    if (!e || e->kind != kind) {
        vkh_log("a guest sent %s id %llu that is %s", vkb_kind_name[kind], (unsigned long long)id, e ? vkb_kind_name[e->kind] : "unknown");
        r->err = 1;
        return 0;
    }
    return e->real;
}

/* a dispatchable handle (instance, device, queue, command buffer ...) is never null: the driver reads its dispatch table through it */
static uint64_t vkh_lookup_d(Rd *r, int kind, uint64_t id) {
    if (!id) { vkh_log("a guest sent a null %s", vkb_kind_name[kind]); r->err = 1; return 0; }
    return vkh_lookup(r, kind, id);
}
#define VKB_DEC_D(r, K, T, id) ((T)(uintptr_t)vkh_lookup_d((r), (K), (id)))
#define VKB_DEC_N(r, K, T, id) ((T)(uintptr_t)vkh_lookup((r), (K), (id)))
#define VKB_ENC_D(v) ((uint64_t)0 * (uintptr_t)(v))           /* (the host never sends a handle inside a structure) */
#define VKB_ENC_N(v) ((uint64_t)0 * (uintptr_t)(v))
#define VKB_ADD(c, K, real, parent) vkh_add((c), (K), (real), (parent))
#define vkb_pnext_dropped(name) ((void)0)

static void vkh_post_vkAllocateMemory(Conn *c, VkDevice device, const VkMemoryAllocateInfo *pAllocateInfo, VkDeviceMemory *pMemory, VkResult res);
static void vkh_post_vkCreateImage(Conn *c, VkDevice device, const VkImageCreateInfo *pCreateInfo, VkImage *pImage, VkResult res);
static void vkh_post_vkBindImageMemory(Conn *c, VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize memoryOffset, VkResult res);
static void vkh_post_vkGetDeviceQueue(Conn *c, VkDevice device, uint32_t queueFamilyIndex, uint32_t queueIndex, VkQueue *pQueue);
static void vkh_pre_vkDestroyDevice(Conn *c, VkDevice device);
static void vkh_pre_vkCreateInstance(Conn *c, const VkInstanceCreateInfo *pCreateInfo, VkInstance *pInstance);
static void vkh_pre_vkCreateDevice(Conn *c, VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo *pCreateInfo, VkDevice *pDevice);
static void vkh_fix_vkGetPhysicalDeviceProperties(Conn *c, VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties *pProperties);

#include "g_codec.h"
#include "g_host.h"

/* ---- who the GPU says it is ----
 * The guest is shown the identity of the chip the VM reports (VM settings > SoC), not the phone's: deviceName, vendorID, deviceID, driverVersion and
 * deviceType of every VkPhysicalDeviceProperties answer. Set before the host starts (VkHost.identity); inactive = the phone's own values go through.
 * Only the identity: apiVersion (the guest driver clamps it to 1.0), the limits, the pipeline cache UUID and everything else are the phone's, because
 * the phone's GPU is what really runs the work. */
static struct {
    int active;
    uint32_t vendor_id, device_id, driver_version, device_type;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
} g_ident;
static pthread_mutex_t g_ident_mu = PTHREAD_MUTEX_INITIALIZER;

/* name == NULL or empty, or vendor_id == 0: back to the phone's own identity; driver_version 0: the phone's own driver version stays */
void vkhost_identity(uint32_t vendor_id, uint32_t device_id, uint32_t driver_version, uint32_t device_type, const char *name) {
    pthread_mutex_lock(&g_ident_mu);
    memset(&g_ident, 0, sizeof g_ident);
    if (name && name[0] && vendor_id) {
        g_ident.active = 1;
        g_ident.vendor_id = vendor_id; g_ident.device_id = device_id; g_ident.driver_version = driver_version;
        g_ident.device_type = device_type <= VK_PHYSICAL_DEVICE_TYPE_CPU ? device_type : (uint32_t)VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        strncpy(g_ident.name, name, sizeof g_ident.name - 1);
    }
    pthread_mutex_unlock(&g_ident_mu);
}
static void vkh_fix_vkGetPhysicalDeviceProperties(Conn *c, VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties *pProperties) {
    (void)c; (void)physicalDevice;
    if (!pProperties) return;
    pthread_mutex_lock(&g_ident_mu);
    if (g_ident.active) {
        pProperties->vendorID = g_ident.vendor_id; pProperties->deviceID = g_ident.device_id;
        if (g_ident.driver_version) pProperties->driverVersion = g_ident.driver_version;          /* (0: the phone's own) */
        pProperties->deviceType = (VkPhysicalDeviceType)g_ident.device_type;
        memset(pProperties->deviceName, 0, sizeof pProperties->deviceName);
        memcpy(pProperties->deviceName, g_ident.name, sizeof g_ident.name);
    }
    pthread_mutex_unlock(&g_ident_mu);
}

/* ---- calls the guest does not make through the generated table ---- */
static PFN_vkMapMemory p_vkMapMemory;
static PFN_vkFlushMappedMemoryRanges p_vkFlushMappedMemoryRanges;
static PFN_vkInvalidateMappedMemoryRanges p_vkInvalidateMappedMemoryRanges;

static void vkh_post_vkAllocateMemory(Conn *c, VkDevice device, const VkMemoryAllocateInfo *pAllocateInfo, VkDeviceMemory *pMemory, VkResult res) {
    (void)device;
    if (res != VK_SUCCESS || !pMemory) return;
    ent *e = tbl_find_real(c, K_DeviceMemory, (uint64_t)(uintptr_t)*pMemory);
    if (!e) return;
    MemInfo *m = (MemInfo *)calloc(1, sizeof(*m));
    if (!m) return;
    m->size = pAllocateInfo->allocationSize;
    e->user = m;
}

/* the memory's mapping (made on first use) and the device's non-coherent atom */
static MemInfo *mem_info(Conn *c, uint64_t id) {
    ent *e = tbl_find_id(c, id);
    if (!e || e->kind != K_DeviceMemory || !e->user) return 0;
    MemInfo *m = (MemInfo *)e->user;
    if (!m->ptr) {
        ent *d = tbl_find_id(c, e->parent);
        if (!d || d->kind != K_Device) return 0;
        void *p = 0;
        if (p_vkMapMemory((VkDevice)(uintptr_t)d->real, (VkDeviceMemory)(uintptr_t)e->real, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS || !p) return 0;
        m->ptr = p; m->dev = (VkDevice)(uintptr_t)d->real; m->mem = (VkDeviceMemory)(uintptr_t)e->real;
        m->atom = 256;
        ent *pd = tbl_find_id(c, d->parent);
        if (pd && pd->kind == K_PhysicalDevice) {
            VkPhysicalDeviceProperties pr;
            p_vkGetPhysicalDeviceProperties((VkPhysicalDevice)(uintptr_t)pd->real, &pr);
            if (pr.limits.nonCoherentAtomSize) m->atom = pr.limits.nonCoherentAtomSize;
        }
    }
    return m;
}
static void mem_range(MemInfo *m, VkDeviceSize off, VkDeviceSize size, VkMappedMemoryRange *rg) {
    VkDeviceSize a = m->atom, lo = off / a * a, hi = (off + size + a - 1) / a * a;
    memset(rg, 0, sizeof(*rg));
    rg->sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    rg->memory = m->mem;
    rg->offset = lo;
    rg->size = hi >= m->size ? VK_WHOLE_SIZE : hi - lo;
}
static int mem_write(Conn *c, Rd *r) {
    uint64_t id = rd_u64(r), off = rd_u64(r), size = rd_u64(r);
    if (r->err || size > rd_left(r)) return -1;
    MemInfo *m = mem_info(c, id);
    if (!m || off > m->size || size > m->size - off) return -1;
    rd_bytes(r, (uint8_t *)m->ptr + off, (size_t)size);
    VkMappedMemoryRange rg; mem_range(m, off, size, &rg);
    p_vkFlushMappedMemoryRanges(m->dev, 1, &rg);
    return 0;
}
/* the answer: u32 ok, then the block */
static int mem_read(Conn *c, Rd *r, Wr *w) {
    uint64_t id = rd_u64(r), off = rd_u64(r), size = rd_u64(r);
    if (r->err) return -1;
    MemInfo *m = mem_info(c, id);
    if (!m || off > m->size || size > m->size - off || size > VKB_MAX_MSG - 64) { wr_u32(w, 0); return 0; }
    VkMappedMemoryRange rg; mem_range(m, off, size, &rg);
    p_vkInvalidateMappedMemoryRanges(m->dev, 1, &rg);
    wr_u32(w, 1);
    wr_bytes(w, (uint8_t *)m->ptr + off, (size_t)size);
    return 0;
}

/* ---- presenting: the pixels of a swapchain image go back to the guest (VKB_OP_PRESENT) ----
 * The guest's Android loader makes the swapchain images itself (vkCreateImage with a gralloc buffer behind each) and calls the
 * driver when a frame is to be shown; the guest driver sends this, the host copies the image into a buffer it can read, and the
 * answer carries the pixels, which the guest driver writes into the gralloc buffer for SurfaceFlinger. Only what the host recorded
 * of the image itself counts (never what the guest says of it). */
typedef struct { uint32_t w, h, bpp, bound; VkImageUsageFlags usage; } ImgInfo;
typedef struct {
    VkCommandPool pool; VkCommandBuffer cb; VkFence fence; VkBuffer buf; VkDeviceMemory mem; void *ptr; VkDeviceSize cap;
    uint32_t family;
} Presenter;                                                   /* (one per device, in the device's entry) */
static uint32_t fmt_bpp(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return 4;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
    case VK_FORMAT_R5G6B5_UNORM_PACK16: return 2;
    case VK_FORMAT_R8_UNORM: return 1;
    default: return 0;
    }
}
static void vkh_post_vkCreateImage(Conn *c, VkDevice device, const VkImageCreateInfo *pCreateInfo, VkImage *pImage, VkResult res) {
    (void)device;
    if (res != VK_SUCCESS || !pImage || !pCreateInfo) return;
    ent *e = tbl_find_real(c, K_Image, (uint64_t)(uintptr_t)*pImage);
    if (!e) return;
    ImgInfo *ii = (ImgInfo *)calloc(1, sizeof(*ii));
    if (!ii) return;
    int plain = pCreateInfo->imageType == VK_IMAGE_TYPE_2D && pCreateInfo->extent.depth == 1 && pCreateInfo->samples == VK_SAMPLE_COUNT_1_BIT;
    ii->w = pCreateInfo->extent.width; ii->h = pCreateInfo->extent.height; ii->usage = pCreateInfo->usage;
    ii->bpp = plain ? fmt_bpp(pCreateInfo->format) : 0;       /* (0: not an image that can be presented) */
    e->user = ii;
}
static void vkh_post_vkBindImageMemory(Conn *c, VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize memoryOffset, VkResult res) {
    (void)device; (void)memory; (void)memoryOffset;
    if (res != VK_SUCCESS) return;
    ent *e = tbl_find_real(c, K_Image, (uint64_t)(uintptr_t)image);
    if (e && e->user) ((ImgInfo *)e->user)->bound = 1;
}
static void vkh_post_vkGetDeviceQueue(Conn *c, VkDevice device, uint32_t queueFamilyIndex, uint32_t queueIndex, VkQueue *pQueue) {
    (void)device; (void)queueIndex;
    if (!pQueue || !*pQueue) return;
    ent *e = tbl_find_real(c, K_Queue, (uint64_t)(uintptr_t)*pQueue);
    if (e) e->user = (void *)(uintptr_t)(queueFamilyIndex + 1);          /* the family the present's command pool needs */
}
static void pres_free_buf(VkDevice d, Presenter *p) {
    if (p->buf) p_vkDestroyBuffer(d, p->buf, 0);
    if (p->mem) p_vkFreeMemory(d, p->mem, 0);                              /* (frees the mapping with it) */
    p->buf = 0; p->mem = 0; p->ptr = 0; p->cap = 0;
}
static void pres_destroy(ent *dev) {
    Presenter *p = (Presenter *)dev->user;
    if (!p) return;
    VkDevice d = (VkDevice)(uintptr_t)dev->real;
    if (p->fence) p_vkDestroyFence(d, p->fence, 0);
    pres_free_buf(d, p);
    if (p->pool) p_vkDestroyCommandPool(d, p->pool, 0);                    /* (its command buffer goes with it) */
    free(p);
    dev->user = 0;
}
static void vkh_pre_vkDestroyDevice(Conn *c, VkDevice device) {
    ent *e = tbl_find_real(c, K_Device, (uint64_t)(uintptr_t)device);
    if (!e || !e->user) return;
    p_vkDeviceWaitIdle(device);
    pres_destroy(e);
}
static Presenter *pres_get(Conn *c, ent *dev, uint32_t family, VkDeviceSize need) {
    VkDevice d = (VkDevice)(uintptr_t)dev->real;
    Presenter *p = (Presenter *)dev->user;
    if (!p) { p = (Presenter *)calloc(1, sizeof(*p)); if (!p) return 0; dev->user = p; }
    if (p->pool && p->family != family) { p_vkDestroyCommandPool(d, p->pool, 0); p->pool = 0; p->cb = 0; }
    if (!p->pool) {
        VkCommandPoolCreateInfo pi; memset(&pi, 0, sizeof pi);
        pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = family;
        if (p_vkCreateCommandPool(d, &pi, 0, &p->pool) != VK_SUCCESS) { p->pool = 0; return 0; }
        VkCommandBufferAllocateInfo ai; memset(&ai, 0, sizeof ai);
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO; ai.commandPool = p->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
        if (p_vkAllocateCommandBuffers(d, &ai, &p->cb) != VK_SUCCESS) { p_vkDestroyCommandPool(d, p->pool, 0); p->pool = 0; p->cb = 0; return 0; }
        p->family = family;
    }
    if (!p->fence) {
        VkFenceCreateInfo fi; memset(&fi, 0, sizeof fi); fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (p_vkCreateFence(d, &fi, 0, &p->fence) != VK_SUCCESS) { p->fence = 0; return 0; }
    }
    if (p->buf && p->cap < need) pres_free_buf(d, p);
    if (!p->buf) {
        VkDeviceSize size = (need + 0xFFFF) & ~(VkDeviceSize)0xFFFF;
        VkBufferCreateInfo bi; memset(&bi, 0, sizeof bi);
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO; bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (p_vkCreateBuffer(d, &bi, 0, &p->buf) != VK_SUCCESS) { p->buf = 0; return 0; }
        VkMemoryRequirements rq; p_vkGetBufferMemoryRequirements(d, p->buf, &rq);
        ent *pd = tbl_find_id(c, dev->parent);
        if (!pd || pd->kind != K_PhysicalDevice) { pres_free_buf(d, p); return 0; }
        VkPhysicalDeviceMemoryProperties mp; p_vkGetPhysicalDeviceMemoryProperties((VkPhysicalDevice)(uintptr_t)pd->real, &mp);
        int type = -1;
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (int pass = 0; pass < 2 && type < 0; pass++)              /* (cached first: the host reads every byte of it) */
            for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
                if ((rq.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want &&
                    (pass || (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))) { type = (int)i; break; }
        if (type < 0) { pres_free_buf(d, p); return 0; }
        VkMemoryAllocateInfo mi; memset(&mi, 0, sizeof mi);
        mi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; mi.allocationSize = rq.size; mi.memoryTypeIndex = (uint32_t)type;
        if (p_vkAllocateMemory(d, &mi, 0, &p->mem) != VK_SUCCESS) { p->mem = 0; pres_free_buf(d, p); return 0; }
        if (p_vkBindBufferMemory(d, p->buf, p->mem, 0) != VK_SUCCESS || p_vkMapMemory(d, p->mem, 0, VK_WHOLE_SIZE, 0, &p->ptr) != VK_SUCCESS || !p->ptr) { pres_free_buf(d, p); return 0; }
        p->cap = size;
    }
    return p;
}
#define PRESENT_MAX_WAIT 64
/* the answer: u32 result, and for VK_SUCCESS: u32 width, height, bytes per pixel, the block */
static int present(Conn *c, Rd *r, Wr *w) {
    VkResult fail = VK_ERROR_INITIALIZATION_FAILED;
    uint64_t qid = rd_u64(r); uint32_t nw = rd_u32(r);
    uint64_t sid[PRESENT_MAX_WAIT];
    if (r->err || nw > PRESENT_MAX_WAIT) goto no;                       /* (a message that is not one is answered, like any call) */
    for (uint32_t i = 0; i < nw; i++) sid[i] = rd_u64(r);
    uint64_t iid = rd_u64(r);
    if (r->err) goto no;
    ent *q = tbl_find_id(c, qid), *im = tbl_find_id(c, iid);
    if (!q || q->kind != K_Queue || !q->user || !im || im->kind != K_Image || !im->user || im->parent != q->parent) goto no;
    ent *dev = tbl_find_id(c, q->parent);
    if (!dev || dev->kind != K_Device) goto no;
    ImgInfo *ii = (ImgInfo *)im->user;
    if (!ii->bound || !ii->bpp || !(ii->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !ii->w || !ii->h) goto no;
    uint64_t need = (uint64_t)ii->w * ii->h * ii->bpp;
    if (need > VKB_MAX_MSG - 64) goto no;
    VkSemaphore sems[PRESENT_MAX_WAIT]; VkPipelineStageFlags stages[PRESENT_MAX_WAIT];
    for (uint32_t i = 0; i < nw; i++) {
        ent *se = tbl_find_id(c, sid[i]);
        if (!se || se->kind != K_Semaphore || se->parent != q->parent) goto no;
        sems[i] = (VkSemaphore)(uintptr_t)se->real; stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    }
    Presenter *p = pres_get(c, dev, (uint32_t)(uintptr_t)q->user - 1, need);
    if (!p) { fail = VK_ERROR_OUT_OF_HOST_MEMORY; goto no; }
    VkDevice d = (VkDevice)(uintptr_t)dev->real;
    VkQueue queue = (VkQueue)(uintptr_t)q->real;
    VkImage image = (VkImage)(uintptr_t)im->real;
    VkCommandBufferBeginInfo bi; memset(&bi, 0, sizeof bi);
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (p_vkResetCommandBuffer(p->cb, 0) != VK_SUCCESS || p_vkBeginCommandBuffer(p->cb, &bi) != VK_SUCCESS) { fail = VK_ERROR_OUT_OF_HOST_MEMORY; goto no; }
    VkImageSubresourceRange rg = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b1; memset(&b1, 0, sizeof b1);
    b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; b1.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b1.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b1.oldLayout = (VkImageLayout)1000001002 /* PRESENT_SRC_KHR: where a program leaves a swapchain image */; b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b1.srcQueueFamilyIndex = b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b1.image = image; b1.subresourceRange = rg;
    p_vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b1);
    VkBufferImageCopy cp; memset(&cp, 0, sizeof cp);
    cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; cp.imageSubresource.layerCount = 1;
    cp.imageExtent.width = ii->w; cp.imageExtent.height = ii->h; cp.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(p->cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->buf, 1, &cp);
    VkImageMemoryBarrier b2 = b1;
    b2.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b2.dstAccessMask = 0;
    b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b2.newLayout = (VkImageLayout)1000001002;
    VkMemoryBarrier mb; memset(&mb, 0, sizeof mb);
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER; mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    p_vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 1, &mb, 0, 0, 1, &b2);
    if (p_vkEndCommandBuffer(p->cb) != VK_SUCCESS) { fail = VK_ERROR_OUT_OF_HOST_MEMORY; goto no; }
    VkSubmitInfo si; memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; si.waitSemaphoreCount = nw; si.pWaitSemaphores = nw ? sems : 0; si.pWaitDstStageMask = nw ? stages : 0;
    si.commandBufferCount = 1; si.pCommandBuffers = &p->cb;
    VkResult res = p_vkQueueSubmit(queue, 1, &si, p->fence);
    if (res == VK_SUCCESS) res = p_vkWaitForFences(d, 1, &p->fence, VK_TRUE, 10ull * 1000 * 1000 * 1000);
    if (res == VK_SUCCESS) res = p_vkResetFences(d, 1, &p->fence);
    if (res != VK_SUCCESS) { fail = res == VK_TIMEOUT ? VK_ERROR_DEVICE_LOST : res; goto no; }
    wr_u32(w, 0); wr_u32(w, ii->w); wr_u32(w, ii->h); wr_u32(w, ii->bpp);
    c->tail = p->ptr; c->tail_len = (size_t)need;
    return 0;
no:
    wr_u32(w, (uint32_t)fail);
    return 0;
}


/* VKB_OP_IMAGE_READ / VKB_OP_IMAGE_WRITE: the pixels of an image to the guest, and the guest's pixels into an image, in the layout the guest says the
 * image is in (it tracks the layouts of the AHardwareBuffer images it asks for: guest.c). Same rules as the present above: only what the host recorded
 * of the image counts for its size and format; a layout is one of a short list. */
static int io_layout_ok(uint32_t l, int may_undefined) {
    if (l == 0) return may_undefined;
    return l == VK_IMAGE_LAYOUT_GENERAL || l == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || l == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
           l == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || l == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || l == 1000001002u /* PRESENT_SRC_KHR */;
}
static int image_io(Conn *c, Rd *r, Wr *w, int write) {
    VkResult fail = VK_ERROR_INITIALIZATION_FAILED;
    uint64_t qid = rd_u64(r), iid = rd_u64(r);
    uint32_t lay0 = rd_u32(r), lay1 = lay0, gw = 0, gh = 0, gb = 0;
    if (write) { lay1 = rd_u32(r); gw = rd_u32(r); gh = rd_u32(r); gb = rd_u32(r); }
    if (r->err || !io_layout_ok(lay0, write) || !io_layout_ok(lay1, 0)) goto no;
    ent *q = tbl_find_id(c, qid), *im = tbl_find_id(c, iid);
    if (!q || q->kind != K_Queue || !q->user || !im || im->kind != K_Image || !im->user || im->parent != q->parent) goto no;
    ent *dev = tbl_find_id(c, q->parent);
    if (!dev || dev->kind != K_Device) goto no;
    ImgInfo *ii = (ImgInfo *)im->user;
    VkImageUsageFlags need_usage = write ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!ii->bound || !ii->bpp || !(ii->usage & need_usage) || !ii->w || !ii->h) goto no;
    uint64_t need = (uint64_t)ii->w * ii->h * ii->bpp;
    if (need > VKB_MAX_MSG - 64) goto no;
    if (write && (gw != ii->w || gh != ii->h || gb != ii->bpp || rd_left(r) < need)) goto no;
    Presenter *p = pres_get(c, dev, (uint32_t)(uintptr_t)q->user - 1, need);
    if (!p) { fail = VK_ERROR_OUT_OF_HOST_MEMORY; goto no; }
    VkDevice d = (VkDevice)(uintptr_t)dev->real;
    VkQueue queue = (VkQueue)(uintptr_t)q->real;
    VkImage image = (VkImage)(uintptr_t)im->real;
    if (write) { rd_bytes(r, p->ptr, (size_t)need); if (r->err) goto no; }
    VkCommandBufferBeginInfo bi; memset(&bi, 0, sizeof bi);
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (p_vkResetCommandBuffer(p->cb, 0) != VK_SUCCESS || p_vkBeginCommandBuffer(p->cb, &bi) != VK_SUCCESS) { fail = VK_ERROR_OUT_OF_HOST_MEMORY; goto no; }
    VkImageMemoryBarrier b1; memset(&b1, 0, sizeof b1);
    b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b1.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b1.dstAccessMask = write ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    b1.oldLayout = (VkImageLayout)lay0; b1.newLayout = write ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b1.srcQueueFamilyIndex = b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b1.image = image;
    b1.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b1.subresourceRange.levelCount = 1; b1.subresourceRange.layerCount = 1;
    p_vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b1);
    VkBufferImageCopy cp; memset(&cp, 0, sizeof cp);
    cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; cp.imageSubresource.layerCount = 1;
    cp.imageExtent.width = ii->w; cp.imageExtent.height = ii->h; cp.imageExtent.depth = 1;
    VkImageMemoryBarrier b2 = b1;
    if (write) p_vkCmdCopyBufferToImage(p->cb, p->buf, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    else p_vkCmdCopyImageToBuffer(p->cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->buf, 1, &cp);
    b2.srcAccessMask = write ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    b2.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b2.oldLayout = b1.newLayout; b2.newLayout = (VkImageLayout)lay1;
    VkMemoryBarrier mb; memset(&mb, 0, sizeof mb);
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER; mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    p_vkCmdPipelineBarrier(p->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, 0, 1, &b2);
    if (p_vkEndCommandBuffer(p->cb) != VK_SUCCESS) { fail = VK_ERROR_OUT_OF_HOST_MEMORY; goto no; }
    VkSubmitInfo si; memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; si.commandBufferCount = 1; si.pCommandBuffers = &p->cb;
    VkResult res = p_vkQueueSubmit(queue, 1, &si, p->fence);
    if (res == VK_SUCCESS) res = p_vkWaitForFences(d, 1, &p->fence, VK_TRUE, 10ull * 1000 * 1000 * 1000);
    if (res == VK_SUCCESS) res = p_vkResetFences(d, 1, &p->fence);
    if (res != VK_SUCCESS) { fail = res == VK_TIMEOUT ? VK_ERROR_DEVICE_LOST : res; goto no; }
    wr_u32(w, 0);
    if (!write) { wr_u32(w, ii->w); wr_u32(w, ii->h); wr_u32(w, ii->bpp); c->tail = p->ptr; c->tail_len = (size_t)need; }
    return 0;
no:
    wr_u32(w, (uint32_t)fail);
    return 0;
}

/* ---- the Vulkan of the phone ---- */
static void *g_vk;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static int g_missing = -1;
static void *get_proc(const char *n) { return g_vk ? dlsym(g_vk, n) : 0; }
static int g_noycbcr;                                   /* AEMU_VK_NOYCBCR: tests of a phone without ycbcr conversion */
static int g_noshare;                                   /* AEMU_VK_NOSHARE: tests of the copy scheme (shared memory off) */
static PFN_vkGetDeviceProcAddr p_vkGetDeviceProcAddr;
static void load_vulkan(void) {
    g_vk = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_vk) g_vk = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!g_vk) { vkh_log("no libvulkan: %s", dlerror()); g_missing = 9999; return; }
    g_missing = vkh_load(get_proc);
    p_vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)get_proc("vkGetDeviceProcAddr");
    g_noshare = getenv("AEMU_VK_NOSHARE") != 0;
    g_noycbcr = getenv("AEMU_VK_NOYCBCR") != 0;
    p_vkMapMemory = (PFN_vkMapMemory)get_proc("vkMapMemory");
    p_vkFlushMappedMemoryRanges = (PFN_vkFlushMappedMemoryRanges)get_proc("vkFlushMappedMemoryRanges");
    p_vkInvalidateMappedMemoryRanges = (PFN_vkInvalidateMappedMemoryRanges)get_proc("vkInvalidateMappedMemoryRanges");
    if (!p_vkMapMemory || !p_vkFlushMappedMemoryRanges || !p_vkInvalidateMappedMemoryRanges) g_missing++;
}


/* ---- memory shared with the guest (VKB_OP_ALLOC_SHARED) ----
 * The guest makes a memfd, maps it, and sends the fd. Here it is mapped too and the pages are imported as the device's memory
 * (VK_EXT_external_memory_host): the guest's mapping, this one and the GPU's are the same bytes, so nothing is diffed or copied. What cannot be
 * imported (the extension is missing, the memory type is not one the driver can import, an alignment) is answered "not shared" and the guest
 * allocates the usual way (the copy scheme above). Needs a 1.1 instance (VK_KHR_external_memory) and the extension on the device: the two hooks below. */
typedef VkResult (VKAPI_PTR *PFN_hostPtrProps)(VkDevice, VkExternalMemoryHandleTypeFlagBits, const void *, VkMemoryHostPointerPropertiesEXT *);
typedef void (VKAPI_PTR *PFN_getProps2)(VkPhysicalDevice, VkPhysicalDeviceProperties2 *);
typedef VkResult (VKAPI_PTR *PFN_enumDevExt)(VkPhysicalDevice, const char *, uint32_t *, VkExtensionProperties *);
#define EXT_MEMORY_HOST "VK_EXT_external_memory_host"
#define EXT_AHB "VK_ANDROID_external_memory_android_hardware_buffer"

static int loader_has_11(void) {
    PFN_vkEnumerateInstanceVersion ev = (PFN_vkEnumerateInstanceVersion)get_proc("vkEnumerateInstanceVersion");
    uint32_t v = 0;
    return ev && ev(&v) == VK_SUCCESS && v >= VK_API_VERSION_1_1;
}
/* the phone's instance is made at 1.1 when the loader can: Vulkan 1.1 holds what the host-pointer extension builds on */
static void vkh_pre_vkCreateInstance(Conn *c, const VkInstanceCreateInfo *ci, VkInstance *out) {
    (void)c; (void)out;
    if (g_noshare || !ci || !loader_has_11()) return;
    VkInstanceCreateInfo *w = (VkInstanceCreateInfo *)ci;   /* (decoded into the message's arena: ours to change) */
    if (w->pApplicationInfo) {
        VkApplicationInfo *ai = (VkApplicationInfo *)w->pApplicationInfo;
        if (ai->apiVersion < VK_API_VERSION_1_1) ai->apiVersion = VK_API_VERSION_1_1;
    } else {
        static __thread VkApplicationInfo own;
        memset(&own, 0, sizeof own);
        own.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO; own.apiVersion = VK_API_VERSION_1_1;
        w->pApplicationInfo = &own;
    }
}
/* whether the phone's device can do samplerYcbcrConversion (a Vulkan 1.1 feature; needs the instance at 1.1, see above) */
typedef void (VKAPI_PTR *PFN_getFeatures2)(VkPhysicalDevice, VkPhysicalDeviceFeatures2 *);
static int phys_has_ycbcr(VkPhysicalDevice pd) {
    if (g_noycbcr || !pd || !loader_has_11()) return 0;
    PFN_getFeatures2 gf2 = (PFN_getFeatures2)get_proc("vkGetPhysicalDeviceFeatures2");
    if (!gf2) return 0;
    VkPhysicalDeviceProperties pr; memset(&pr, 0, sizeof pr);
    p_vkGetPhysicalDeviceProperties(pd, &pr);
    if (pr.apiVersion < VK_API_VERSION_1_1) return 0;
    VkPhysicalDeviceSamplerYcbcrConversionFeatures yf; memset(&yf, 0, sizeof yf);
    yf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
    VkPhysicalDeviceFeatures2 f2; memset(&f2, 0, sizeof f2);
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2; f2.pNext = &yf;
    gf2(pd, &f2);
    return yf.samplerYcbcrConversion == VK_TRUE;
}
static unsigned g_dev_state;   /* bit 0: the loader is 1.1 or newer, bit 1: the phone's device lists VK_EXT_external_memory_host, bit 2: the host asked for it (last vkCreateDevice) */
static int dev_has_ext(VkPhysicalDevice pd, const char *name) {
    PFN_enumDevExt en = (PFN_enumDevExt)get_proc("vkEnumerateDeviceExtensionProperties");
    uint32_t n = 0;
    if (!en || en(pd, 0, &n, 0) != VK_SUCCESS || !n || n > 1024) return 0;
    VkExtensionProperties *p = (VkExtensionProperties *)calloc(n, sizeof *p);
    if (!p) return 0;
    int has = 0;
    if (en(pd, 0, &n, p) == VK_SUCCESS) for (uint32_t i = 0; i < n; i++) if (!strcmp(p[i].extensionName, name)) has = 1;
    free(p);
    return has;
}
/* the guest sends no extensions and no feature chain (see aemu_vkCreateDevice): the host adds what it offers the guest by itself, when the device has it:
 * the host-pointer import (shared memory) and the ycbcr feature */
static void vkh_pre_vkCreateDevice(Conn *c, VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, VkDevice *out) {
    (void)c; (void)out;
    static __thread const char *names[8];
    static __thread VkPhysicalDeviceSamplerYcbcrConversionFeatures yf;
    if (!pd || !ci || !loader_has_11()) return;
    VkDeviceCreateInfo *w = (VkDeviceCreateInfo *)ci;      /* (decoded into the message's arena: ours to change) */
    g_dev_state = 1;
    if (!g_noshare && !ci->enabledExtensionCount) {
        int host_ptr = !getenv("AEMU_VK_NOHOSTPTR") && dev_has_ext(pd, EXT_MEMORY_HOST);
        /* the AHardwareBuffer import (the fallback when the guest's pages cannot be imported, alloc_shared_ahb): the extension and what it lists as needed */
        unsigned nn = 0;
        int ahb_ext = !getenv("AEMU_VK_NOAHB") && dev_has_ext(pd, EXT_AHB);
        if (ahb_ext) {
            g_dev_state |= 32 | 128;
            names[nn++] = EXT_AHB;
            if (dev_has_ext(pd, "VK_EXT_queue_family_foreign")) names[nn++] = "VK_EXT_queue_family_foreign";
            if (dev_has_ext(pd, "VK_KHR_external_memory")) names[nn++] = "VK_KHR_external_memory";
            if (dev_has_ext(pd, "VK_KHR_dedicated_allocation")) names[nn++] = "VK_KHR_dedicated_allocation";
            if (dev_has_ext(pd, "VK_KHR_sampler_ycbcr_conversion")) names[nn++] = "VK_KHR_sampler_ycbcr_conversion";
            w->enabledExtensionCount = nn; w->ppEnabledExtensionNames = names;
        }
        if (host_ptr) {
            g_dev_state |= 2 | 4;
            names[nn++] = EXT_MEMORY_HOST;
            w->enabledExtensionCount = nn; w->ppEnabledExtensionNames = names;
        } else if (!ahb_ext || getenv("AEMU_VK_DMABUF_PROBE")) {
            /* no host-pointer import (Adreno): what the phone offers instead, only to find out whether memory it makes can be shared with the guest as a dma-buf (dmabuf_probe) */
            int fd = dev_has_ext(pd, "VK_KHR_external_memory_fd"), dma = dev_has_ext(pd, "VK_EXT_external_memory_dma_buf"), em = dev_has_ext(pd, "VK_KHR_external_memory");
            if (fd) g_dev_state |= 8;
            if (dma) g_dev_state |= 16;
            if (fd && dma && em) {
                names[nn++] = "VK_KHR_external_memory"; names[nn++] = "VK_KHR_external_memory_fd"; names[nn++] = "VK_EXT_external_memory_dma_buf";
                w->enabledExtensionCount = nn; w->ppEnabledExtensionNames = names; g_dev_state |= 64;
            }
        }
        static int said; if (said++ < 4) vkh_log("device: VK_EXT_external_memory_host %s by the phone's driver (state 0x%x)", (g_dev_state & 2) ? "offered" : "NOT offered", g_dev_state);
    }
    if (!ci->pNext && phys_has_ycbcr(pd)) {
        memset(&yf, 0, sizeof yf);
        yf.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES; yf.samplerYcbcrConversion = VK_TRUE;
        w->pNext = &yf;
    }
}
/* VKB_OP_PD_CAPS */
static int pd_caps_op(Conn *c, Rd *r, Wr *w) {
    uint64_t id = rd_u64(r);
    if (r->err) return -1;
    ent *e = tbl_find_id(c, id);
    if (!e || e->kind != K_PhysicalDevice) return -1;
    wr_u32(w, phys_has_ycbcr((VkPhysicalDevice)(uintptr_t)e->real) ? VKB_PDCAP_YCBCR : 0);
    return 0;
}

/* why VKB_OP_ALLOC_SHARED was answered "not shared": a code in the answer's VkResult slot, a detail in its id slot (the guest prints both: this process's own
 * log does not reach a log bundle). A guest that does not know them ignores both when it is told "not shared". */
enum { SH_OK = 0, SH_NOSHARE_ENV = 1, SH_NO_EXT = 2, SH_NO_PROPS2 = 3, SH_BAD_ALIGN = 4, SH_FD_SIZE = 5, SH_RESERVE = 6, SH_MMAP_FD = 7,
       SH_HOSTPTR_PROPS = 8, SH_TYPE_NOT_IMPORTABLE = 9, SH_ALLOC = 10, SH_MAP = 11, SH_BOOKKEEPING = 12, SH_NO_PHYS = 13, SH_NO_EXT_PROBED = 14,
       /* the AHardwareBuffer fallback (alloc_shared_ahb) */
       SH_AHB_NO_API = 15, SH_AHB_NO_EXT = 16, SH_AHB_ALLOC = 17, SH_AHB_NO_FD = 18, SH_AHB_MMAP = 19, SH_AHB_PROPS = 20, SH_AHB_TYPE = 21, SH_AHB_VKALLOC = 22,
       SH_AHB_CHECK = 23, SH_AHB_TOOBIG = 24 };
/* the memory type to import the pages as: the guest's own when the driver can import host pointers as that one, else the best host-visible type that it can
 * (coherent when the guest's was, cached and device-local as close to it as possible); 32: none */
static uint32_t pick_import_type(VkPhysicalDevice pd, uint32_t want, uint32_t mask) {
    if (want < 32 && (mask >> want & 1)) return want;
    VkPhysicalDeviceMemoryProperties mp; memset(&mp, 0, sizeof mp);
    p_vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkMemoryPropertyFlags w = want < mp.memoryTypeCount ? mp.memoryTypes[want].propertyFlags : (VkMemoryPropertyFlags)(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    uint32_t best = 32; int best_score = -1;
    for (uint32_t i = 0; i < mp.memoryTypeCount && i < 32; i++) {
        VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if (!(mask >> i & 1) || !(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
        if ((w & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) && !(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) continue;   /* the guest does not flush a type it was told is coherent */
        int sc = 0;
        if ((f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == (w & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) sc += 2;
        if ((f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == (w & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) sc += 1;
        if (sc > best_score) { best_score = sc; best = i; }
    }
    return best;
}
/* The phone's driver does not import host pointers. Can memory IT makes be shared with the guest instead: exported as a dma-buf (the guest would map the fd), the pages
 * the same ones vkMapMemory shows? Run once, on the first allocation, and only to report (the answer's detail: SH_NO_EXT_PROBED). Bits of the result: 1 the export
 * allocation worked, 2 vkGetMemoryFdKHR gave a dma-buf fd, 4 mmap of that fd worked in this process, 8 the bytes written through the mapping are the ones vkMapMemory
 * shows; bits 8..15 are g_dev_state; the high 32 bits: the first failure's VkResult (or errno). */
typedef VkResult (VKAPI_PTR *PFN_getMemFd)(VkDevice, const VkMemoryGetFdInfoKHR *, int *);
static uint64_t g_probe; static int g_probed;
static uint64_t dmabuf_probe(VkDevice dev, uint32_t type) {
    if (g_probed) return g_probe;
    g_probed = 1;
    uint64_t bits = 0, fail = 0;
    PFN_getMemFd gf = p_vkGetDeviceProcAddr ? (PFN_getMemFd)p_vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR") : 0;
    if (!(g_dev_state & 64) || !gf) goto done;
    {
        VkExportMemoryAllocateInfo ex; memset(&ex, 0, sizeof ex);
        ex.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO; ex.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkMemoryAllocateInfo ai; memset(&ai, 0, sizeof ai);
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.pNext = &ex; ai.allocationSize = 65536; ai.memoryTypeIndex = type;
        VkDeviceMemory mem = 0;
        VkResult r = p_vkAllocateMemory(dev, &ai, NULL, &mem);
        if (r != VK_SUCCESS || !mem) { fail = (uint64_t)(uint32_t)r; goto done; }
        bits |= 1;
        VkMemoryGetFdInfoKHR gi; memset(&gi, 0, sizeof gi);
        gi.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR; gi.memory = mem; gi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        int fd = -1;
        r = gf(dev, &gi, &fd);
        if (r != VK_SUCCESS || fd < 0) { fail = (uint64_t)(uint32_t)r; p_vkFreeMemory(dev, mem, NULL); goto done; }
        bits |= 2;
        void *m = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) { fail = (uint64_t)errno; }
        else {
            bits |= 4;
            void *vp = 0;
            if (p_vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &vp) == VK_SUCCESS && vp) {
                ((volatile unsigned char *)m)[0] = 0x5a; ((volatile unsigned char *)m)[65535] = 0xa5;
                if (((volatile unsigned char *)vp)[0] == 0x5a && ((volatile unsigned char *)vp)[65535] == 0xa5) bits |= 8;
            }
            munmap(m, 65536);
        }
        close(fd);
        p_vkFreeMemory(dev, mem, NULL);
    }
done:
    g_probe = bits | ((uint64_t)(g_dev_state & 0xff) << 8) | (fail << 32);
    vkh_log("dma-buf probe: 0x%llx", (unsigned long long)g_probe);
    return g_probe;
}
static int align_up_ok(uint64_t a) { return a && !(a & (a - 1)) && a <= (1u << 24); }
/* answers { u32 shared, u32 VkResult, u64 memory id }; not shared: the VkResult slot holds a SH_* code and the id slot its detail (see above).
 * A negative return: the message was not one a guest sends */
static int alloc_shared_core(Conn *c, uint64_t devid, uint32_t type, uint64_t size, int fd, uint32_t *shared_out, uint32_t *why_out, uint64_t *detail_out, uint64_t *memid_out) {
    uint32_t shared = 0, why = SH_OK; uint64_t memid = 0, detail = 0;
    ent *d = tbl_find_id(c, devid);
    if (!d || d->kind != K_Device) { close(fd); return -1; }
    ent *pde = tbl_find_id(c, d->parent);
    VkDevice dev = (VkDevice)(uintptr_t)d->real;
    PFN_hostPtrProps props = p_vkGetDeviceProcAddr ? (PFN_hostPtrProps)p_vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT") : 0;   /* (NULL: the extension is not on this device) */
    PFN_getProps2 gp2 = (PFN_getProps2)get_proc("vkGetPhysicalDeviceProperties2");
    void *span = MAP_FAILED; size_t span_len = 0;
    if (g_noshare) { why = SH_NOSHARE_ENV; }
    else if (!pde || pde->kind != K_PhysicalDevice) { why = SH_NO_PHYS; }
    else if (!props) { why = SH_NO_EXT_PROBED; detail = dmabuf_probe(dev, type); }       /* the phone's driver does not list the extension: what about dma-bufs? */
    else if (!gp2) { why = SH_NO_PROPS2; }
    else {
        VkPhysicalDevice pdr = (VkPhysicalDevice)(uintptr_t)pde->real;
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT eh; memset(&eh, 0, sizeof eh);
        eh.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 p2; memset(&p2, 0, sizeof p2);
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &eh;
        gp2(pdr, &p2);
        uint64_t al = eh.minImportedHostPointerAlignment;
        if (!align_up_ok(al)) { why = SH_BAD_ALIGN; detail = al; }
        else {
            uint64_t len = (size + al - 1) / al * al;
            struct stat st;
            if (fstat(fd, &st) == 0 && (uint64_t)st.st_size < len) if (ftruncate(fd, (off_t)len) != 0) { /* the check below refuses */ }     /* (the guest sized it to its pages) */
            if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < len) { why = SH_FD_SIZE; detail = (uint64_t)st.st_size; }
            else {
                /* the pages must start at a multiple of the alignment: reserve len + al, place the mapping inside */
                void *rsv = mmap(0, (size_t)(len + al), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (rsv == MAP_FAILED) { why = SH_RESERVE; detail = (uint64_t)errno; }
                else {
                    uintptr_t at = ((uintptr_t)rsv + al - 1) / al * al;
                    void *m = mmap((void *)at, (size_t)len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
                    if (m == MAP_FAILED) { why = SH_MMAP_FD; detail = (uint64_t)errno; munmap(rsv, (size_t)(len + al)); }
                    else {
                        span = rsv; span_len = (size_t)(len + al);
                        void *host = (void *)at;
                        VkMemoryHostPointerPropertiesEXT hp; memset(&hp, 0, sizeof hp);
                        hp.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
                        VkResult pr_ = props(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, host, &hp);
                        if (pr_ != VK_SUCCESS) { why = SH_HOSTPTR_PROPS; detail = (uint64_t)(uint32_t)pr_; }
                        else {
                            /* the driver may import these pages only as some memory types, not the one the guest asked for: use one it can */
                            uint32_t use = pick_import_type(pdr, type, hp.memoryTypeBits);
                            if (use >= 32) { why = SH_TYPE_NOT_IMPORTABLE; detail = ((uint64_t)type << 32) | hp.memoryTypeBits; }
                            else {
                                VkImportMemoryHostPointerInfoEXT imp; memset(&imp, 0, sizeof imp);
                                imp.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
                                imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; imp.pHostPointer = host;
                                VkMemoryAllocateInfo ai; memset(&ai, 0, sizeof ai);
                                ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.pNext = &imp; ai.allocationSize = len; ai.memoryTypeIndex = use;
                                VkDeviceMemory mem = 0;
                                VkResult ar = p_vkAllocateMemory(dev, &ai, NULL, &mem);
                                if (ar != VK_SUCCESS || !mem) { why = SH_ALLOC; detail = ((uint64_t)use << 32) | (uint32_t)ar; }
                                else {
                                    void *mp = 0;     /* mapped for good: vkFlush / vkInvalidateMappedMemoryRanges need that */
                                    MemInfo *mi = (MemInfo *)calloc(1, sizeof *mi);
                                    VkResult mr = mi ? p_vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &mp) : VK_ERROR_OUT_OF_HOST_MEMORY;
                                    if (mi && mr == VK_SUCCESS && mp) {
                                        mi->ptr = host; mi->size = len; mi->dev = dev; mi->mem = mem; mi->atom = 256;
                                        VkPhysicalDeviceProperties pr; p_vkGetPhysicalDeviceProperties(pdr, &pr);
                                        if (pr.limits.nonCoherentAtomSize) mi->atom = pr.limits.nonCoherentAtomSize;
                                        mi->span = span; mi->span_len = span_len;
                                        memid = VKB_ADD(c, K_DeviceMemory, (uint64_t)(uintptr_t)mem, d->id);
                                        ent *me = tbl_find_id(c, memid);
                                        if (me) {
                                            me->user = mi; shared = 1; span = MAP_FAILED;
                                            static int said_other; if (use != type && said_other++ < 4) vkh_log("shared memory: type %u imported as type %u (the driver does not import host pages as %u)", type, use, type);
                                            if (getenv("AEMU_VK_TRACE_SHARE")) vkh_log("shared memory %llu bytes, type %u", (unsigned long long)len, use);
                                        } else { why = SH_BOOKKEEPING; p_vkFreeMemory(dev, mem, NULL); free(mi); }
                                    } else { why = mi ? SH_MAP : SH_BOOKKEEPING; detail = (uint64_t)(uint32_t)mr; p_vkFreeMemory(dev, mem, NULL); free(mi); }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    if (span != MAP_FAILED) munmap(span, span_len);    /* (not shared after all, or it never got that far) */
    close(fd);
    *shared_out = shared; *why_out = why; *detail_out = detail; *memid_out = memid;
    return 0;
}

/* ---- the AHardwareBuffer fallback ----
 * When the guest's pages cannot be imported (Adreno: no VK_EXT_external_memory_host), the memory is made here instead: a real AHardwareBuffer in BLOB format
 * (a byte buffer: width = size, height 1), its dma-buf fd mapped here, the buffer imported as the device memory
 * (VK_ANDROID_external_memory_android_hardware_buffer), and a dup of the fd sent back with the answer (SCM_RIGHTS; the guest maps it: shared == 2).
 * One on-device report (Adreno 830, Android 16, an ordinary app's SELinux domain): CPU writes reach the GPU and come back intact over 2 x 64 MB with no
 * flush or invalidate, and the mapping runs at plain-memory speed, so it is cached and coherent. The libraries are looked up with dlopen (API 26) so a
 * build or a phone without them just answers "not shared". Desktop tests: AEMU_VK_AHB_FAKE=1 swaps the AHardwareBuffer for a memfd imported as host pages
 * (what the answer, the descriptor and the guest do is the same). AEMU_VK_AHB=1 goes straight to this path, AEMU_VK_NOAHB=1 never. */
typedef struct { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; } AhbDesc;      /* AHardwareBuffer_Desc */
typedef struct { int version, numFds, numInts; int data[1]; } NativeHandle;                                                  /* native_handle_t */
typedef struct { VkStructureType sType; const void *pNext; void *buffer; } ImportAhbInfo;                                  /* VkImportAndroidHardwareBufferInfoANDROID */
typedef struct { VkStructureType sType; void *pNext; VkDeviceSize allocationSize; uint32_t memoryTypeBits; } AhbProps;       /* VkAndroidHardwareBufferPropertiesANDROID */
typedef VkResult (VKAPI_PTR *PFN_ahbProps)(VkDevice, const void *, AhbProps *);
#define STYPE_IMPORT_AHB 1000129003
#define STYPE_AHB_PROPS 1000129001
#define AHB_FORMAT_BLOB 0x21u
#define AHB_USAGE_BLOB (0x3ull | 0x30ull | (1ull << 24))      /* CPU read often, CPU write often, GPU data buffer */
static int (*p_ahb_allocate)(const AhbDesc *, void **);
static void (*p_ahb_release)(void *);
static const NativeHandle *(*p_ahb_handle)(const void *);
static pthread_once_t g_ahb_once = PTHREAD_ONCE_INIT;
static void ahb_load(void) {
    void *h = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) return;
    p_ahb_allocate = (int (*)(const AhbDesc *, void **))dlsym(h, "AHardwareBuffer_allocate");
    p_ahb_release = (void (*)(void *))dlsym(h, "AHardwareBuffer_release");
    p_ahb_handle = (const NativeHandle *(*)(const void *))dlsym(h, "AHardwareBuffer_getNativeHandle");
    if (!p_ahb_allocate || !p_ahb_release || !p_ahb_handle) p_ahb_allocate = 0;
}
static int ahb_fake(void) { return getenv("AEMU_VK_AHB_FAKE") != 0; }
static void ahb_release_buf(void *ahb) { pthread_once(&g_ahb_once, ahb_load); if (ahb && p_ahb_release) p_ahb_release(ahb); }
static uint64_t fd_size(int fd) { off_t e = lseek(fd, 0, SEEK_END); return e < 0 ? 0 : (uint64_t)e; }

/* 0 and *fd_out (a descriptor for the guest) when shared, else a SH_* code and a detail */
static int make_memfd_host(size_t len);
static uint32_t alloc_shared_ahb(Conn *c, uint64_t devid, uint32_t type, uint64_t size, int *fd_out, uint64_t *memid_out, uint64_t *detail_out) {
    *fd_out = -1; *detail_out = 0;
    if (ahb_fake()) {                                    /* desktop stand-in: a memfd the host imports the way the guest's pages are imported */
        size_t len = ((size_t)size + 4095) & ~(size_t)4095;
        int mf = make_memfd_host(len);
        if (mf < 0) { *detail_out = (uint64_t)errno; return SH_AHB_ALLOC; }
        int dupfd = fcntl(mf, F_DUPFD_CLOEXEC, 0);
        uint32_t sh = 0, why = 0; uint64_t det = 0, id = 0;
        if (dupfd < 0 || alloc_shared_core(c, devid, type, size, dupfd, &sh, &why, &det, &id) < 0 || !sh) { close(mf); *detail_out = det; return why ? why : SH_AHB_ALLOC; }
        *fd_out = mf; *memid_out = id;
        if (getenv("AEMU_VK_TRACE_SHARE")) vkh_log("ahb shared memory (stand-in) %llu bytes", (unsigned long long)size);
        return SH_OK;
    }
    pthread_once(&g_ahb_once, ahb_load);
    if (!p_ahb_allocate) return SH_AHB_NO_API;
    if (size == 0 || size > 0xfffff000ull) { *detail_out = size; return SH_AHB_TOOBIG; }
    ent *d = tbl_find_id(c, devid);
    if (!d || d->kind != K_Device) return SH_NO_PHYS;
    ent *pde = tbl_find_id(c, d->parent);
    if (!pde || pde->kind != K_PhysicalDevice) return SH_NO_PHYS;
    VkDevice dev = (VkDevice)(uintptr_t)d->real;
    VkPhysicalDevice pdr = (VkPhysicalDevice)(uintptr_t)pde->real;
    PFN_ahbProps get_props = p_vkGetDeviceProcAddr ? (PFN_ahbProps)p_vkGetDeviceProcAddr(dev, "vkGetAndroidHardwareBufferPropertiesANDROID") : 0;
    if (!get_props) { *detail_out = g_dev_state; return SH_AHB_NO_EXT; }          /* (the device was made without the extension) */
    size_t len = ((size_t)size + 4095) & ~(size_t)4095;
    AhbDesc desc; memset(&desc, 0, sizeof desc);
    desc.width = (uint32_t)size; desc.height = 1; desc.layers = 1; desc.format = AHB_FORMAT_BLOB; desc.usage = AHB_USAGE_BLOB;
    void *ahb = 0;
    int ar = p_ahb_allocate(&desc, &ahb);
    if (ar != 0 || !ahb) { *detail_out = (uint64_t)(uint32_t)ar; return SH_AHB_ALLOC; }
    /* the buffer's dma-buf: the first descriptor of its handle that is big enough (data[0] is the buffer, a later one can be a metadata fd) */
    const NativeHandle *nh = p_ahb_handle(ahb);
    int bfd = -1;
    for (int i = 0; nh && i < nh->numFds && i < 8; i++) if (nh->data[i] >= 0 && fd_size(nh->data[i]) >= len) { bfd = nh->data[i]; break; }
    if (bfd < 0) { ahb_release_buf(ahb); *detail_out = nh ? (uint64_t)nh->numFds : 0; return SH_AHB_NO_FD; }
    void *map = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, bfd, 0);
    if (map == MAP_FAILED) { *detail_out = (uint64_t)errno; ahb_release_buf(ahb); return SH_AHB_MMAP; }
    uint32_t code = SH_OK;
    AhbProps ap; memset(&ap, 0, sizeof ap); ap.sType = (VkStructureType)STYPE_AHB_PROPS;
    VkResult pr = get_props(dev, ahb, &ap);
    VkDeviceMemory mem = 0; MemInfo *mi = 0; int outfd = -1;
    if (pr != VK_SUCCESS) { code = SH_AHB_PROPS; *detail_out = (uint64_t)(uint32_t)pr; }
    else {
        uint32_t use = pick_import_type(pdr, type, ap.memoryTypeBits);
        if (use >= 32) { code = SH_AHB_TYPE; *detail_out = ((uint64_t)type << 32) | ap.memoryTypeBits; }
        else {
            ImportAhbInfo imp; memset(&imp, 0, sizeof imp); imp.sType = (VkStructureType)STYPE_IMPORT_AHB; imp.buffer = ahb;
            VkMemoryAllocateInfo ai; memset(&ai, 0, sizeof ai);
            ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.pNext = &imp; ai.allocationSize = ap.allocationSize; ai.memoryTypeIndex = use;
            VkResult vr = p_vkAllocateMemory(dev, &ai, NULL, &mem);
            if (vr != VK_SUCCESS || !mem) { code = SH_AHB_VKALLOC; *detail_out = ((uint64_t)use << 32) | (uint32_t)vr; mem = 0; }
            else {
                void *mp = 0;
                mi = (MemInfo *)calloc(1, sizeof *mi);
                VkResult mr = mi ? p_vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &mp) : VK_ERROR_OUT_OF_HOST_MEMORY;
                VkPhysicalDeviceMemoryProperties mprops; memset(&mprops, 0, sizeof mprops);
                p_vkGetPhysicalDeviceMemoryProperties(pdr, &mprops);
                if (!mi || mr != VK_SUCCESS || !mp) { code = mi ? SH_MAP : SH_BOOKKEEPING; *detail_out = (uint64_t)(uint32_t)mr; }
                else if ((mprops.memoryTypes[use].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) &&
                         ({ volatile uint8_t *a = (volatile uint8_t *)map, *b = (volatile uint8_t *)mp; a[0] = 0x5a; a[len - 1] = 0xa5;
                            int same = b[0] == 0x5a && b[len - 1] == 0xa5; a[0] = 0; a[len - 1] = 0; !same; })) {
                    /* a descriptor that is not the buffer's pages (a wrong fd from the handle) would map memory the GPU does not use: never hand it out */
                    code = SH_AHB_CHECK;
                } else {
                    outfd = fcntl(bfd, F_DUPFD_CLOEXEC, 0);
                    if (outfd < 0) { code = SH_AHB_NO_FD; *detail_out = (uint64_t)errno; }
                    else {
                        mi->ptr = map; mi->size = ap.allocationSize; mi->dev = dev; mi->mem = mem; mi->atom = 256;
                        VkPhysicalDeviceProperties pp; p_vkGetPhysicalDeviceProperties(pdr, &pp);
                        if (pp.limits.nonCoherentAtomSize) mi->atom = pp.limits.nonCoherentAtomSize;
                        mi->span = map; mi->span_len = len; mi->ahb = ahb;
                        uint64_t id = VKB_ADD(c, K_DeviceMemory, (uint64_t)(uintptr_t)mem, d->id);
                        ent *me = tbl_find_id(c, id);
                        if (!me) { code = SH_BOOKKEEPING; close(outfd); outfd = -1; }
                        else {
                            me->user = mi; *memid_out = id; *fd_out = outfd;
                            static int said_ahb; if (said_ahb++ < 4) vkh_log("shared memory: AHardwareBuffer BLOB, %llu bytes, type %u imported as type %u", (unsigned long long)size, type, use);
                            if (getenv("AEMU_VK_TRACE_SHARE")) vkh_log("ahb shared memory %llu bytes, type %u", (unsigned long long)len, use);
                            return SH_OK;                    /* (the buffer, the mapping and the memory now belong to the entry) */
                        }
                    }
                }
            }
        }
    }
    if (mem) p_vkFreeMemory(dev, mem, NULL);
    free(mi);
    munmap(map, len);
    ahb_release_buf(ahb);
    return code;
}
#if !defined(SYS_memfd_create) && defined(__aarch64__)
#define SYS_memfd_create 279
#elif !defined(SYS_memfd_create) && defined(__x86_64__)
#define SYS_memfd_create 319
#endif
static int make_memfd_host(size_t len) {
#if defined(SYS_memfd_create)
    int fd = (int)syscall(SYS_memfd_create, "aemu-vk-fake-ahb", 1u);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)len) < 0) { close(fd); return -1; }
    return fd;
#else
    (void)len; errno = ENOSYS; return -1;
#endif
}

/* VKB_OP_ALLOC_SHARED: u64 device id, u32 memory type, u64 size, [u32 flags: bit 0 the guest can take a descriptor back], and ONE FD (the guest's memfd).
 * answers { u32 shared, u32 VkResult, u64 memory id }: shared 1 = the guest's pages are imported; 2 = the host made the memory and the answer carries ITS descriptor
 * (the guest maps that one instead of its memfd); 0 = not shared (the VkResult slot holds a SH_* code, the id slot its detail). */
static int alloc_shared(Conn *c, Rd *r, Wr *w, int fd) {
    uint64_t devid = rd_u64(r), size = 0; uint32_t type = rd_u32(r);
    size = rd_u64(r);
    if (r->err || fd < 0 || !size || size > (1ull << 32)) { if (fd >= 0) close(fd); return -1; }
    uint32_t gflags = rd_left(r) >= 4 ? rd_u32(r) : 0;                /* (a guest from before the fallback sends none) */
    uint32_t shared = 0, why = SH_OK; uint64_t memid = 0, detail = 0;
    int force_ahb = getenv("AEMU_VK_AHB") != 0 && (gflags & 1);
    if (force_ahb) { close(fd); fd = -1; }
    else if (alloc_shared_core(c, devid, type, size, fd, &shared, &why, &detail, &memid) < 0) return -1;     /* (closes fd) */
    if (!shared && !g_noshare && (gflags & 1) && !getenv("AEMU_VK_NOAHB")) {
        uint32_t first = why; uint64_t first_detail = detail; int afd = -1; uint64_t amem = 0, adet = 0;
        ent *d = tbl_find_id(c, devid);
        uint32_t ac = (d && d->kind == K_Device) ? alloc_shared_ahb(c, devid, type, size, &afd, &amem, &adet) : SH_NO_PHYS;
        if (ac == SH_OK) { shared = 2; memid = amem; c->sendfd = afd; }
        else {
            static int said_a; if (said_a++ < 8) vkh_log("AHardwareBuffer fallback refused: reason %u detail 0x%llx (after the host-pointer import said %u / 0x%llx; type %u, %llu bytes)", ac, (unsigned long long)adet, first, (unsigned long long)first_detail, type, (unsigned long long)size);
            why = ac; detail = adet;
        }
    }
    if (!shared) {
        static int said_why; if (said_why++ < 8) vkh_log("shared memory refused: reason %u detail 0x%llx (type %u, %llu bytes)", why, (unsigned long long)detail, type, (unsigned long long)size);
    }
    wr_u32(w, shared); wr_u32(w, shared ? (uint32_t)VK_SUCCESS : why); wr_u64(w, shared ? memid : detail);
    return 0;
}
/* VKB_OP_MEM_SYNC: a flush or an invalidate of shared memory that is not coherent */
static int mem_sync(Conn *c, Rd *r, Wr *w, int *answers) {
    uint64_t id = rd_u64(r), off = rd_u64(r), size = rd_u64(r); uint32_t inv = rd_u32(r);
    if (r->err) return -1;
    MemInfo *m = mem_info(c, id);
    if (!m || !m->span || off > m->size) return -1;
    if (size > m->size - off) size = m->size - off;
    VkMappedMemoryRange rg; mem_range(m, off, size, &rg);
    if (inv) { p_vkInvalidateMappedMemoryRanges(m->dev, 1, &rg); wr_u32(w, 1); *answers = 1; }
    else p_vkFlushMappedMemoryRanges(m->dev, 1, &rg);
    return 0;
}

/* ---- one connection ---- */
static int read_full(int fd, void *b, size_t n) {
    uint8_t *p = (uint8_t *)b;
    while (n) {
        ssize_t k = read(fd, p, n);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        if (k == 0) return -1;
        p += k; n -= (size_t)k;
    }
    return 0;
}
/* the first read of a message (its 8-byte header): VKB_OP_ALLOC_SHARED comes with a file descriptor attached to it */
static int read_hdr(int fd, void *b, size_t n, int *got_fd) {
    uint8_t *p = (uint8_t *)b;
    while (n) {
        struct iovec iov = { p, n };
        union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
        struct msghdr m; memset(&m, 0, sizeof m);
        m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = u.buf; m.msg_controllen = sizeof u.buf;
        ssize_t k = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        if (k == 0) return -1;
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&m); cm; cm = CMSG_NXTHDR(&m, cm))
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS && cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
                int f; memcpy(&f, CMSG_DATA(cm), sizeof f);
                if (*got_fd >= 0) close(*got_fd);
                *got_fd = f;
            }
        p += k; n -= (size_t)k;
    }
    return 0;
}
static int write_full(int fd, const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *)b;
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        p += k; n -= (size_t)k;
    }
    return 0;
}

/* a reply with a descriptor (SCM_RIGHTS) attached to its first bytes */
static int write_fd_first(int fd, const void *b, size_t n, int sendfd) {
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    struct iovec iov = { (void *)b, n };
    struct msghdr m; memset(&m, 0, sizeof m); memset(&u, 0, sizeof u);
    m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = u.buf; m.msg_controllen = sizeof u.buf;
    struct cmsghdr *cm = CMSG_FIRSTHDR(&m);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &sendfd, sizeof(int));
    ssize_t k;
    do k = sendmsg(fd, &m, MSG_NOSIGNAL); while (k < 0 && errno == EINTR);
    if (k < 0) return -1;
    return (size_t)k < n ? write_full(fd, (const uint8_t *)b + k, n - (size_t)k) : 0;
}

/* a reply in two parts (head, then a block of tail_len bytes padded to 4 like wr_bytes does): one writev, no copy of the block */
static int write_full2(int fd, const void *a, size_t an, const void *b, size_t bn) {
    static const uint8_t zero[4] = {0};
    size_t pad = (4 - (bn & 3)) & 3;
    const void *base[3] = { a, b, zero }; size_t len[3] = { an, bn, pad };
    for (int i = 0; i < 3; ) {
        if (!len[i]) { i++; continue; }
        struct iovec iov[3]; int n = 0;
        for (int j = i; j < 3; j++) if (len[j]) { iov[n].iov_base = (void *)base[j]; iov[n].iov_len = len[j]; n++; }
        ssize_t k = writev(fd, iov, n);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        size_t left = (size_t)k;
        while (i < 3 && left) {
            if (left >= len[i]) { left -= len[i]; len[i] = 0; i++; }
            else { base[i] = (const uint8_t *)base[i] + left; len[i] -= left; left = 0; }
        }
    }
    return 0;
}

/* a guest that is gone leaves devices and instances behind: wait for them and destroy them (what hangs from them the driver frees) */
static void conn_cleanup(Conn *c) {
    for (unsigned b = 0; b < BUCKETS; b++)
        for (ent *e = c->by_id[b]; e; e = e->next_id)
            if (e->kind == K_Device) { p_vkDeviceWaitIdle((VkDevice)(uintptr_t)e->real); pres_destroy(e); p_vkDestroyDevice((VkDevice)(uintptr_t)e->real, 0); }
    for (unsigned b = 0; b < BUCKETS; b++)
        for (ent *e = c->by_id[b]; e; e = e->next_id)
            if (e->kind == K_Instance) p_vkDestroyInstance((VkInstance)(uintptr_t)e->real, 0);
    for (unsigned b = 0; b < BUCKETS; b++) {
        ent *e = c->by_id[b];
        while (e) { ent *n = e->next_id; ent_free(c, e); e = n; }
        c->by_id[b] = 0;
    }
}

static void *serve(void *arg) {
    Conn *c = (Conn *)calloc(1, sizeof(*c));
    c->fd = (int)(intptr_t)arg; c->sendfd = -1;
    pthread_once(&g_once, load_vulkan);
    Wr rep = {0};
    uint8_t *in = 0; size_t in_cap = 0;
    int hello = 0;
    for (;;) {
        uint32_t hd[2];
        int rfd = -1;                                     /* a descriptor that came with this message */
        if (read_hdr(c->fd, hd, 8, &rfd) < 0) { if (rfd >= 0) close(rfd); break; }
        uint32_t op = hd[0], n = hd[1];
        if (n > VKB_MAX_MSG) { vkh_log("message of %u bytes refused", n); if (rfd >= 0) close(rfd); break; }
        if (n > in_cap) { free(in); in = (uint8_t *)malloc(in_cap = n); if (!in) { if (rfd >= 0) close(rfd); break; } }
        if (n && read_full(c->fd, in, n) < 0) { if (rfd >= 0) close(rfd); break; }
        Rd r; rd_init(&r, in, n); r.ctx = c;
        rep.len = 0; rep.err = 0; c->tail = 0; c->tail_len = 0;
        wr_u32(&rep, 0);                                  /* the length, patched below */
        int answers = 0, bad = 0;
        if (op == VKB_OP_HELLO) {
            uint32_t proto = rd_u32(&r), hash = rd_u32(&r);
            uint32_t ok = proto == AEMU_VK_PROTOCOL && hash == VKB_COMMAND_HASH && g_missing == 0;
            if (!ok) vkh_log("hello refused: protocol %u hash %08x (ours %u %08x), %d entry points missing", proto, hash, AEMU_VK_PROTOCOL, VKB_COMMAND_HASH, g_missing);
            wr_u32(&rep, ok ? AEMU_VK_PROTOCOL : 0); if (ok) wr_u32(&rep, g_noshare ? 0 : (VKB_CAP_SHARED | VKB_CAP_SHARED_FD)); answers = 1; hello = ok;
        } else if (!hello) {
            bad = 1;
        } else if (op == VKB_OP_PING) {
            wr_u32(&rep, 1); answers = 1;
        } else if (op == VKB_OP_ALLOC_SHARED) {
            bad = alloc_shared(c, &r, &rep, rfd) < 0; rfd = -1; answers = 1;
        } else if (op == VKB_OP_PD_CAPS) {
            bad = pd_caps_op(c, &r, &rep) < 0; answers = 1;
        } else if (op == VKB_OP_MEM_SYNC) {
            bad = mem_sync(c, &r, &rep, &answers) < 0;
        } else if (op == VKB_OP_MEM_WRITE) {
            bad = mem_write(c, &r) < 0;
        } else if (op == VKB_OP_MEM_READ) {
            bad = mem_read(c, &r, &rep) < 0; answers = 1;
        } else if (op == VKB_OP_PRESENT) {
            bad = present(c, &r, &rep) < 0; answers = 1;
        } else if (op == VKB_OP_IMAGE_READ || op == VKB_OP_IMAGE_WRITE) {
            bad = image_io(c, &r, &rep, op == VKB_OP_IMAGE_WRITE) < 0; answers = 1;
        } else if (!vkh_dispatch(c, op, &r, &rep, &answers)) {
            vkh_log("unknown opcode %u", op); bad = 1;
        }
        rd_free(&r);
        if (rfd >= 0) close(rfd);                         /* (a descriptor nobody asked for) */
        if (bad || rep.err) break;
        if (answers) {
            size_t tl = c->tail ? c->tail_len : 0;
            uint32_t len = (uint32_t)(rep.len - 4 + tl + ((4 - (tl & 3)) & 3));
            memcpy(rep.p, &len, 4);
            int wr_bad = c->sendfd >= 0 ? write_fd_first(c->fd, rep.p, rep.len, c->sendfd) < 0
                                        : (tl ? write_full2(c->fd, rep.p, rep.len, c->tail, tl) : write_full(c->fd, rep.p, rep.len)) < 0;
            if (c->sendfd >= 0) { close(c->sendfd); c->sendfd = -1; }
            if (wr_bad) break;
        }
        if (c->sendfd >= 0) { close(c->sendfd); c->sendfd = -1; }
    }
    if (c->sendfd >= 0) close(c->sendfd);
    close(c->fd);
    conn_cleanup(c);
    free(c); free(in); free(rep.p);
    return 0;
}

static int g_listen = -1;
static void *acceptor(void *arg) {
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept4(ls, 0, 0, SOCK_CLOEXEC);
        if (fd < 0) { if (errno == EINTR) continue; break; }
        int big = 1 << 20;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
        pthread_t t; pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &a, serve, (void *)(intptr_t)fd) != 0) close(fd);
        pthread_attr_destroy(&a);
    }
    return 0;
}

/* NULL when it listens, else why not */
const char *vkhost_start(const char *path) {
    static char err[200];
    pthread_once(&g_once, load_vulkan);
    if (g_missing) {
        if (g_vk) snprintf(err, sizeof err, "the phone's Vulkan lacks %d entry points", g_missing); else snprintf(err, sizeof err, "no Vulkan on this phone");
        return err;
    }
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
    if (g_listen >= 0) { shutdown(g_listen, SHUT_RDWR); close(g_listen); g_listen = -1; }
    unlink(a.sun_path);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    pthread_t t;
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(ls, 32) < 0 || pthread_create(&t, 0, acceptor, (void *)(intptr_t)ls) != 0) {
        snprintf(err, sizeof err, "%s", strerror(errno));
        if (ls >= 0) close(ls);
        return err;
    }
    pthread_detach(t);
    g_listen = ls;
    return 0;
}
void vkhost_stop(void) {
    if (g_listen >= 0) { shutdown(g_listen, SHUT_RDWR); close(g_listen); g_listen = -1; }
}

#ifdef __ANDROID__
/* VkHost.start(socket): "ok" or why not */
JNIEXPORT jstring JNICALL Java_app_aemu_core_VkHost_nativeStart(JNIEnv *env, jclass cls, jstring jpath) {
    (void)cls;
    const char *path = (*env)->GetStringUTFChars(env, jpath, 0);
    const char *e = vkhost_start(path);
    (*env)->ReleaseStringUTFChars(env, jpath, path);
    return (*env)->NewStringUTF(env, e ? e : "ok");
}
JNIEXPORT void JNICALL Java_app_aemu_core_VkHost_nativeStop(JNIEnv *env, jclass cls) { (void)env; (void)cls; vkhost_stop(); }
/* VkHost.identity(vendorId, deviceId, driverVersion, deviceType, name): what the guest is told the GPU is (name "" = the phone's own) */
JNIEXPORT void JNICALL Java_app_aemu_core_VkHost_nativeIdentity(JNIEnv *env, jclass cls, jint vendor, jint device, jint driver, jint type, jstring jname) {
    (void)cls;
    const char *name = jname ? (*env)->GetStringUTFChars(env, jname, 0) : 0;
    vkhost_identity((uint32_t)vendor, (uint32_t)device, (uint32_t)driver, (uint32_t)type, name);
    if (name) (*env)->ReleaseStringUTFChars(env, jname, name);
}
#endif
