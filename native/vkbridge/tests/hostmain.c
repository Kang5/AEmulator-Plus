/* The desktop test's host: host.c as a program (no JNI), on whatever Vulkan this machine has (Mesa's lavapipe in CI). */
#include "../host.c"
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: hostmain <socket>\n"); return 2; }
    /* AEMU_VK_FAKE_ID="vendor:device:driver:type:name" (numbers in hex): the identity test */
    const char *fake = getenv("AEMU_VK_FAKE_ID");
    if (fake) {
        unsigned v = 0, dv = 0, dr = 0, t = 0; int used = 0;
        if (sscanf(fake, "%x:%x:%x:%x:%n", &v, &dv, &dr, &t, &used) >= 4 && used) vkhost_identity(v, dv, dr, t, fake + used);
        else { fprintf(stderr, "hostmain: bad AEMU_VK_FAKE_ID\n"); return 2; }
    }
    const char *e = vkhost_start(argv[1]);
    if (e) { fprintf(stderr, "hostmain: %s\n", e); return 1; }
    fprintf(stderr, "hostmain: listening on %s\n", argv[1]);
    for (;;) pause();
}
