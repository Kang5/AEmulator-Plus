#!/bin/sh
# Builds the AIDL radio HAL (arm64, no NDK needed): sh build-service-zig.sh [output]
set -e
ZIG=${ZIG:-zig}
command -v "$ZIG" >/dev/null 2>&1 || ZIG="python3 -m ziglang"
cd "$(dirname "$0")"
OUT=${1:-../../app/src/main/assets/engines/radio-hal/vendor#bin#hw#android.hardware.radio-service.aemu}
mkdir -p "$(dirname "$OUT")"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
TARGET="-target aarch64-linux-android"
# stub shared objects: only symbol names/sonames, the real libraries resolve on the device
LIBC_FUNCS="memcpy memset strlen strncmp open close read poll socket connect usleep _exit __libc_init"
for f in $LIBC_FUNCS; do echo "void $f(void) { for (;;) {} }"; done > "$T/libc_stub.c"
echo "void __android_log_print(void) {}" > "$T/liblog_stub.c"
NDK_FUNCS="AIBinder_Class_define AIBinder_new AIBinder_markVintfStability AIBinder_getUserData AIBinder_associateClass AIBinder_prepareTransaction AIBinder_transact AIBinder_decStrong AIBinder_DeathRecipient_new AIBinder_linkToDeath AServiceManager_addService ABinderProcess_setupPolling ABinderProcess_handlePolledCommands AParcel_delete AParcel_setDataPosition AParcel_getDataPosition AParcel_writeInt32 AParcel_writeInt64 AParcel_writeFloat AParcel_writeDouble AParcel_writeString AParcel_writeByteArray AParcel_writeStatusHeader AParcel_readInt32 AParcel_readString AParcel_readStrongBinder AStatus_newOk AStatus_delete"
for f in $NDK_FUNCS; do echo "void $f(void) { for (;;) {} }"; done > "$T/libbinder_ndk_stub.c"
for n in c log binder_ndk; do
  $ZIG cc $TARGET -w -fno-builtin -fno-sanitize=undefined -nostdlib -shared -fPIC -Wl,-soname,lib$n.so -Wl,--build-id=none \
      -o "$T/lib$n.so" "$T/lib${n}_stub.c"
done
$ZIG cc $TARGET -O2 -fPIE -fno-sanitize=undefined -ffreestanding -nostdlib -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables \
  -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -pie -Wl,--dynamic-linker=/system/bin/linker64 -Wl,--build-id=none \
  -Wl,--hash-style=both -Wl,-z,now -Wl,-z,relro -Wl,-z,max-page-size=16384 -Wl,--gc-sections -Wl,-e,_start -Wl,-s \
  -o "$OUT" radio_aidl_service.c "$T/libbinder_ndk.so" "$T/liblog.so" "$T/libc.so"
echo "built $OUT ($(wc -c < "$OUT") bytes)"
