/* Host test of radio_aidl_service.c: a fake libbinder_ndk records every transaction the service sends, so the framing of
 * every response and indication can be checked against the AIDL (tests/verify.py).  Build and run: sh tests/run.sh */
#define AEMU_HOST_TEST 1
#include <stdio.h>
#include <stdint.h>
#include "../radio_aidl_service.c"

struct AParcel { u8 *d; size_t len, cap, pos; };
struct AIBinder_Class { const char *desc; };
struct AIBinder { const struct AIBinder_Class *cls; void *user; int remote; };
struct AStatus { int x; };
static FILE *g_out;
static int g_added;

static AParcel *np(void) { AParcel *p = calloc(1, sizeof *p); p->cap = 4096; p->d = calloc(1, p->cap); return p; }
static void need(AParcel *p, size_t n) { while (p->pos + n > p->cap) { p->cap *= 2; p->d = realloc(p->d, p->cap); } }
static void put(AParcel *p, const void *s, size_t n) { need(p, n); memcpy(p->d + p->pos, s, n); p->pos += n; if (p->pos > p->len) p->len = p->pos; }
static int get(const AParcel *cp, void *s, size_t n) { AParcel *p = (AParcel *)cp; if (p->pos + n > p->len) return -1; memcpy(s, p->d + p->pos, n); p->pos += n; return 0; }
static void pad(AParcel *p) { while (p->pos & 3) { u8 z = 0; put(p, &z, 1); } }

AIBinder_Class *AIBinder_Class_define(const char *d, void *(*c)(void *), void (*x)(void *), i32 (*t)(AIBinder *, u32, const AParcel *, AParcel *)) { AIBinder_Class *k = calloc(1, sizeof *k); k->desc = d; return k; }
AIBinder *AIBinder_new(const AIBinder_Class *c, void *a) { AIBinder *b = calloc(1, sizeof *b); b->cls = c; b->user = on_create(a); return b; }
void AIBinder_markVintfStability(AIBinder *b) {}
void *AIBinder_getUserData(AIBinder *b) { return b->user; }
_Bool AIBinder_associateClass(AIBinder *b, const AIBinder_Class *c) { if (b->cls && strcmp(b->cls->desc, c->desc)) return 0; b->cls = c; return 1; }
i32 AIBinder_prepareTransaction(AIBinder *b, AParcel **in) {
    AParcel *p = np(); i32 v = (i32)0x80000000; put(p, &v, 4); v = -1; put(p, &v, 4); v = 0x53595354; put(p, &v, 4);
    const char *d = b->cls->desc; i32 n = (i32)strlen(d); put(p, &n, 4);
    for (i32 i = 0; i < n; i++) { uint16_t c = (u8)d[i]; put(p, &c, 2); }
    uint16_t z = 0; put(p, &z, 2); pad(p); *in = p; return 0;
}
i32 AIBinder_transact(AIBinder *b, u32 code, AParcel **in, AParcel **out, u32 flags) {
    fprintf(g_out, "%s %u %u ", b->cls->desc, code, flags);
    for (size_t i = 0; i < (*in)->len; i++) fprintf(g_out, "%02x", (*in)->d[i]);
    fprintf(g_out, "\n"); *out = NULL; return 0;
}
void AIBinder_decStrong(AIBinder *b) {}
AIBinder_DeathRecipient *AIBinder_DeathRecipient_new(void (*f)(void *)) { return (AIBinder_DeathRecipient *)1; }
i32 AIBinder_linkToDeath(AIBinder *b, AIBinder_DeathRecipient *r, void *c) { return 0; }
i32 AServiceManager_addService(AIBinder *b, const char *n) { fprintf(g_out, "#add %s\n", n); g_added++; return 0; }
i32 ABinderProcess_setupPolling(int *fd) { return 0; }
i32 ABinderProcess_handlePolledCommands(void) { return 0; }
void AParcel_delete(AParcel *p) { if (p) { free(p->d); free(p); } }
i32 AParcel_setDataPosition(const AParcel *p, i32 pos) { ((AParcel *)p)->pos = (size_t)pos; return 0; }
i32 AParcel_getDataPosition(const AParcel *p) { return (i32)p->pos; }
i32 AParcel_writeInt32(AParcel *p, i32 v) { put(p, &v, 4); return 0; }
i32 AParcel_writeInt64(AParcel *p, i64 v) { put(p, &v, 8); return 0; }
i32 AParcel_writeFloat(AParcel *p, float v) { put(p, &v, 4); return 0; }
i32 AParcel_writeDouble(AParcel *p, double v) { put(p, &v, 8); return 0; }
i32 AParcel_writeString(AParcel *p, const char *s, i32 n) {
    put(p, &n, 4); if (n < 0) return 0;
    for (i32 i = 0; i < n; i++) { uint16_t c = (u8)s[i]; put(p, &c, 2); }
    uint16_t z = 0; put(p, &z, 2); pad(p); return 0;
}
i32 AParcel_writeByteArray(AParcel *p, const signed char *d, i32 n) { put(p, &n, 4); if (n > 0) { put(p, d, (size_t)n); pad(p); } return 0; }
i32 AParcel_writeStatusHeader(AParcel *p, const AStatus *s) { i32 z = 0; put(p, &z, 4); return 0; }
i32 AParcel_readInt32(const AParcel *p, i32 *v) { return get(p, v, 4); }
i32 AParcel_readString(const AParcel *p, void *sd, _Bool (*al)(void *, i32, char **)) {
    i32 n; if (get(p, &n, 4)) return -1;
    char *buf = NULL; if (!al(sd, n < 0 ? -1 : n + 1, &buf)) return -1;
    if (n < 0) return 0;
    for (i32 i = 0; i < n; i++) { uint16_t c; get(p, &c, 2); buf[i] = (char)c; }
    buf[n] = 0; uint16_t z; get(p, &z, 2); ((AParcel *)p)->pos = (((AParcel *)p)->pos + 3) & ~(size_t)3; return 0;
}
static AIBinder *g_next[2];
i32 AParcel_readStrongBinder(const AParcel *p, AIBinder **b) { static int k; *b = g_next[k++ & 1]; return 0; }
AStatus *AStatus_newOk(void) { return calloc(1, sizeof(AStatus)); }
void AStatus_delete(AStatus *s) { free(s); }

static AIBinder *remote(const char *d) { AIBinder *b = calloc(1, sizeof *b); AIBinder_Class *c = calloc(1, sizeof *c); c->desc = d; b->cls = c; b->remote = 1; return b; }
static AParcel *request(i32 serial) { AParcel *p = np(); AParcel_writeInt32(p, serial); return p; }
static void call(int ifc, u32 code, AParcel *in) { in->pos = 0; AParcel *out = np(); fprintf(g_out, "#req %s %u\n", RIFACE[ifc].name, code); on_transact(g_rq[ifc], code, in, out); AParcel_delete(in); AParcel_delete(out); }
static void iccio(int ifc, u32 code, i32 cmd, i32 file, const char *path, i32 p1, i32 p2, i32 p3) {
    AParcel *p = request(77); AParcel_writeInt32(p, 1); AParcel_writeInt32(p, 0); AParcel_writeInt32(p, cmd); AParcel_writeInt32(p, file);
    AParcel_writeString(p, path, (i32)strlen(path)); AParcel_writeInt32(p, p1); AParcel_writeInt32(p, p2); AParcel_writeInt32(p, p3);
    AParcel_writeString(p, "", 0); AParcel_writeString(p, "", 0); AParcel_writeString(p, "", 0); call(ifc, code, p);
}

static u32 code_of(int ifc, const char *name) {
    for (unsigned i = 0; i < RIFACE[ifc].nrq; i++) if (streq(RIFACE[ifc].rq[i].name, name)) return i + 1;
    return 0;
}
int main(int argc, char **argv) {
    g_out = fopen(argv[1], "w");
    g_conf_path = argv[2];
    svc_init();
    for (int i = 0; i < NIFACE; i++) svc_register(i);
    for (int sc = 0; sc < 2; sc++) {          /* 0: SIM present, network up on LTE; 1: no SIM, network down on GSM */
        fprintf(g_out, "#scenario %d\n", sc);
        g_conf_path = argv[2 + sc];
        memset(g_dc, 0, sizeof g_dc); g_call = -1;
        for (int i = 0; i < NIFACE; i++) {
            g_next[0] = remote(RIFACE[i].rsp_desc); g_next[1] = remote(RIFACE[i].ind_desc);
            AParcel *p = np(); call(i, code_of(i, "setResponseFunctions"), p);
        }
        for (int i = 0; i < NIFACE; i++) {
            for (unsigned c = 1; c <= RIFACE[i].nrq; c++) {
                const char *n = RIFACE[i].rq[c - 1].name;
                if (streq(n, "setResponseFunctions") || streq(n, "responseAcknowledgement")) continue;
                if (streq(n, "iccIoForApp")) {
                    iccio(i, c, 0xc0, 0x2fe2, "3F00", 0, 0, 15);
                    iccio(i, c, 0xb0, 0x2fe2, "3F00", 0, 0, 10);
                    iccio(i, c, 0xc0, 0x1234, "3F00", 0, 0, 15);
                    continue;
                }
                AParcel *p = request(1000 + (i32)c);
                if (streq(n, "dial") || streq(n, "emergencyDial")) { AParcel_writeInt32(p, 1); AParcel_writeInt32(p, 0); AParcel_writeString(p, "+15551234", 9); }
                else if (streq(n, "deactivateDataCall")) AParcel_writeInt32(p, 1);
                else if (streq(n, "setRadioPower")) { AParcel_writeInt32(p, 1); AParcel_writeInt32(p, 0); AParcel_writeInt32(p, 0); }
                else if (streq(n, "setAllowedNetworkTypesBitmap")) AParcel_writeInt32(p, 1 << 14);
                call(i, c, p);
                if (streq(n, "setupDataCall")) { call(i, c, request(2000)); }
                if (streq(n, "dial")) { call(i, code_of(i, "getCurrentCalls"), request(3001)); call(i, code_of(i, "hangup"), request(3002)); }
            }
        }
        fprintf(g_out, "#host\n");
        char l[64];
        strcpy(l, "ring +4915112345"); cs_line(l);
        call(IF_VOICE, code_of(IF_VOICE, "getCurrentCalls"), request(4001));
        call(IF_VOICE, code_of(IF_VOICE, "acceptCall"), request(4002));
        strcpy(l, "sms 0791947106004000040C9194710603018000"); cs_line(l);
        strcpy(l, "cb 0102030405"); cs_line(l);
        call(IF_VOICE, code_of(IF_VOICE, "hangup"), request(4003));
        for (int k = 0; k < 2; k++) {           /* version / hash meta transactions */
            AParcel *out = np(); AParcel *in = np();
            on_transact(g_rq[IF_MODEM], k ? 0x00fffffe : 0x00ffffff, in, out);
            fprintf(g_out, "#meta %d ", k); for (size_t j = 0; j < out->len; j++) fprintf(g_out, "%02x", out->d[j]); fprintf(g_out, "\n");
        }
    }
    fclose(g_out);
    return 0;
}
