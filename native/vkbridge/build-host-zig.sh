#!/bin/sh
# The host side of the Vulkan bridge, libaemuvk.so (host.c), without the NDK: zig cc (LLVM), aarch64-linux-musl, the same idea as
# ../glbridge/build-host-zig.sh: the libc imports resolve against stand-in libc.so / libdl.so that carry the LIBC version tag bionic's
# linker expects (they are not shipped), errno is bionic's __errno(), liblog is an empty stand-in that only puts its name into
# DT_NEEDED. The phone's own libvulkan.so is opened at run time (dlopen), so there is nothing to link it against.
# Needs the Khronos Vulkan headers (apt: libvulkan-dev) and jni.h (../glbridge/tests/desktop).
#   sh build-host-zig.sh [output]     (default: ../../app/src/main/jniLibs/arm64-v8a/libaemuvk.so)
set -eu
ZIG=${ZIG:-python3 -m ziglang}
cd "$(dirname "$0")"
OUT=${1:-../../app/src/main/jniLibs/arm64-v8a/libaemuvk.so}
KHR=${KHR_INC:-/usr/include}
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/inc/android" "$W/khr"
for d in vulkan vk_video; do [ -d "$KHR/$d" ] && ln -s "$KHR/$d" "$W/khr/$d"; done
cat > "$W/inc/android/log.h" <<'EOT'
#pragma once
#define ANDROID_LOG_DEBUG 3
#define ANDROID_LOG_INFO 4
int __android_log_print(int prio, const char *tag, const char *fmt, ...);
EOT
LIBC="fcntl lseek sendmsg syscall __cxa_finalize __cxa_atexit accept4 bind calloc close free listen malloc mmap munmap ftruncate recvmsg fstat getenv memcmp strcmp memcpy memset pthread_attr_destroy pthread_attr_init pthread_attr_setdetachstate pthread_create pthread_detach pthread_mutex_lock pthread_mutex_unlock pthread_once read realloc setsockopt shutdown snprintf socket strerror strncpy unlink vsnprintf write writev"
{ echo "#define S(n) void n(void) {}"; for s in $LIBC; do echo "S($s)"; done; echo 'int *__errno(void) { return 0; }'; } > "$W/libc.c"
{ printf 'LIBC { global:'; for s in $LIBC; do printf ' %s;' "$s"; done; echo ' __errno; };'; } > "$W/libc.map"
echo 'void dlopen(void) {} void dlsym(void) {} void dlerror(void) {}' > "$W/dl.c"
echo 'LIBC { global: dlopen; dlsym; dlerror; };' > "$W/dl.map"
echo 'int __android_log_print(int p, const char *t, const char *f, ...) { return 0; }' > "$W/log.c"
echo 'extern int *__errno(void); int *__errno_location(void) { return __errno(); }' > "$W/errno.c"
T="--target=aarch64-linux-musl -fPIC -shared -nostdlib"
$ZIG cc $T -Os -fno-builtin -Wl,--version-script,"$W/libc.map" -Wl,-soname,libc.so -o "$W/libc_stub.so" "$W/libc.c"
$ZIG cc $T -Os -fno-builtin -Wl,--version-script,"$W/dl.map" -Wl,-soname,libdl.so -o "$W/libdl_stub.so" "$W/dl.c"
$ZIG cc $T -Os -fno-builtin -Wl,-soname,liblog.so -o "$W/liblog_stub.so" "$W/log.c"
$ZIG cc --target=aarch64-linux-musl -D__ANDROID__ -fPIC -shared -O2 -fvisibility=hidden -mno-outline-atomics \
  -I "$W/inc" -I ../glbridge/tests/desktop -I "$W/khr" -I . \
  -Wall -Wno-unused-function -fno-stack-protector -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables \
  -Wl,-z,lazy -Wl,-z,norelro -Wl,-z,max-page-size=16384 -Wl,--build-id=none -Wl,--hash-style=both -Wl,--no-undefined -Wl,-s -Wl,-soname,libaemuvk.so \
  -L"$W" -o "$W/out.so" host.c "$W/errno.c" \
  -Wl,--no-as-needed -lc_stub -ldl_stub -llog_stub
cp "$W/out.so" "$OUT"; ls -l "$OUT"
