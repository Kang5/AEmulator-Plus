#!/bin/sh
# The guest driver (guest.c: Android's Vulkan HAL module, vulkan.default.so) without the NDK: zig cc (LLVM), the same idea as
# ../glbridge/build64-zig.sh: the imports resolve against stand-in libc / liblog that carry the LIBC version tag the guest's
# bionic expects (they are not shipped), errno is bionic's __errno(). The driver has no thread-local variables.
#   sh build-guest-zig.sh [arm64|x86_64|arm32|x86|all]       (default all)
# Output: ../../app/src/main/assets/engines/vulkan/arm64/system#lib64#hw#vulkan.default.so
#         ../../app/src/main/assets/engines/vulkan/x86_64/system#lib64#hw#vulkan.default.so
#         ../../app/src/main/assets/engines/vulkan/arm32/system#lib#hw#vulkan.default.so   (added 2026-12-03: armeabi-v7a, Thumb-2, softfp, VFPv3-D16)
#         ../../app/src/main/assets/engines/vulkan/x86/system#lib#hw#vulkan.default.so     (added 2026-12-03: i686, SSSE3)
#   The two 32-bit drivers are for guests of Android 8.0 and newer only (see VulkanBridge.kt); the Vulkan loader of a 32-bit process finds them in vendor/lib/hw.
# (a directory of its own: the bridge is installed into a guest tree only when the VM asks for it, see app/.../core/VulkanBridge.kt)
set -eu
ZIG=${ZIG:-python3 -m ziglang}
cd "$(dirname "$0")"
KHR=${KHR_INC:-/usr/include}
A=../../app/src/main/assets/engines/vulkan
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/inc/android" "$W/khr"
for d in vulkan vk_video; do [ -d "$KHR/$d" ] && ln -s "$KHR/$d" "$W/khr/$d"; done
cat > "$W/inc/android/log.h" <<'EOT'
#pragma once
#define ANDROID_LOG_DEBUG 3
#define ANDROID_LOG_INFO 4
int __android_log_print(int prio, const char *tag, const char *fmt, ...);
EOT
LIBC="recvmsg dup __cxa_finalize __cxa_atexit calloc close connect free getpid malloc memcpy memset mmap munmap ftruncate sendmsg syscall poll pthread_mutex_init pthread_mutex_lock pthread_mutex_unlock pthread_mutexattr_init pthread_mutexattr_settype pthread_once read realloc send setsockopt clock_gettime socket strcmp strlen __system_property_get"
echo 'void dlopen(void) {} void dlsym(void) {}' > "$W/dl.c"
echo 'LIBC { global: dlopen; dlsym; };' > "$W/dl.map"
echo 'int __android_log_print(int p, const char *t, const char *f, ...) { return 0; }' > "$W/log.c"
echo 'extern int *__errno(void); int *__errno_location(void) { return __errno(); }' > "$W/errno.c"
# clang turns memcmp()==0 into bcmp(), and the libc of newer guests (seen on Android 17) does not export bcmp: dlopen then fails with
# 'cannot locate symbol bcmp' and the loader finds no Vulkan. Our own, hidden; volatile so that it is not turned back into a bcmp call.
cat > "$W/bcmp.c" <<'EOT'
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* 64 bytes per step, no early exit inside a step (so the compiler uses vector loads); the tail is volatile so that no loop here is turned into a bcmp call again. */
__attribute__((visibility("hidden"), no_builtin("bcmp"), no_builtin("memcmp"))) int bcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
    while (n >= 64) {
        uint64_t x[8], y[8], d = 0;
        memcpy(x, p, 64); memcpy(y, q, 64);
        for (int i = 0; i < 8; i++) d |= x[i] ^ y[i];
        if (d) return 1;
        p += 64; q += 64; n -= 64;
    }
    const volatile unsigned char *vp = p, *vq = q;
    for (size_t i = 0; i < n; i++) if (vp[i] != vq[i]) return 1;
    return 0;
}
EOT
build() {   # <zig target> <cpu flags> <output> [32]    (32: the libc of a 32-bit guest, see the AEMU_BIONIC32 block in guest.c)
  L=$LIBC
  # (a 32-bit bionic's plain mmap / ftruncate take a 32-bit off_t; guest.c calls the 64-bit-offset ones there)
  [ "${4:-}" = 32 ] && L="$(echo " $LIBC " | sed -e 's/ mmap / mmap64 /' -e 's/ ftruncate / ftruncate64 /') memmove"
  { echo "#define S(n) void n(void) {}"; for s in $L; do echo "S($s)"; done; echo 'int *__errno(void) { return 0; }'; } > "$W/libc.c"
  { printf 'LIBC { global:'; for s in $L; do printf ' %s;' "$s"; done; echo ' __errno; };'; } > "$W/libc.map"
  T="--target=$1 -fPIC -shared -nostdlib"
  $ZIG cc $T -Os -fno-builtin -Wl,--version-script,"$W/libc.map" -Wl,-soname,libc.so -o "$W/libc_stub.so" "$W/libc.c"
  $ZIG cc $T -Os -fno-builtin -Wl,--version-script,"$W/dl.map" -Wl,-soname,libdl.so -o "$W/libdl_stub.so" "$W/dl.c"
  $ZIG cc $T -Os -fno-builtin -Wl,-soname,liblog.so -o "$W/liblog_stub.so" "$W/log.c"
  $ZIG cc --target=$1 $2 -D__ANDROID__ -fPIC -shared -O2 -fvisibility=hidden \
    -I "$W/inc" -I "$W/khr" -I . -Wall -Wno-unused-function -fno-stack-protector -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables \
    -Wl,-z,lazy -Wl,-z,norelro -Wl,-z,max-page-size=16384 -Wl,--build-id=none -Wl,--hash-style=both -Wl,--no-undefined -Wl,-s -Wl,-soname,vulkan.default.so \
    -L"$W" -o "$W/out.so" guest.c "$W/errno.c" "$W/bcmp.c" -lc_stub -ldl_stub -llog_stub
  mkdir -p "$(dirname "$3")"; cp "$W/out.so" "$3"; ls -l "$3"
}
WHAT=${1:-all}
[ "$WHAT" = all ] || [ "$WHAT" = arm64 ]  && build aarch64-linux-musl "-mno-outline-atomics" "$A/arm64/system#lib64#hw#vulkan.default.so"
[ "$WHAT" = all ] || [ "$WHAT" = x86_64 ] && build x86_64-linux-musl "" "$A/x86_64/system#lib64#hw#vulkan.default.so"
# 32-bit guests (Android 8.0+). softfp: floats go in core registers, as in armeabi-v7a (the driver has entry points with float arguments, so the ABI matters);
# no NEON (zig/LLVM 22 cannot select some 64-bit NEON operations for the soft-float calling convention, and the baseline armeabi-v7a is VFPv3-D16).
# x86: -mstackrealign as the NDK's x86 builds have it, SSSE3 as the x86 ABI of Android guarantees, 64-bit atomics by cmpxchg8b (i686).
[ "$WHAT" = all ] || [ "$WHAT" = arm32 ] && build thumb-linux-musleabi "-mcpu=cortex_a8 -mfpu=vfpv3-d16 -mfloat-abi=softfp" "$A/arm32/system#lib#hw#vulkan.default.so" 32
[ "$WHAT" = all ] || [ "$WHAT" = x86 ]   && build x86-linux-musl "-mcpu=pentium4 -mssse3 -mfpmath=sse -mstackrealign" "$A/x86/system#lib#hw#vulkan.default.so" 32
true
