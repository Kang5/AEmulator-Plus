#!/bin/sh
# adss_gl_exec_test.c against the real bridge host on Mesa's llvmpipe (needs: gcc libegl-dev libgles-dev libegl-mesa0 libgl1-mesa-dri)
set -eu
cd "$(dirname "$0")"
D=../../glbridge/tests/desktop
B=${TMPDIR:-/tmp}/adss-gl-exec; mkdir -p "$B"
SOCK="$B/gl.sock"; rm -f "$SOCK"
W="-Wall -Wno-unused-function -Wno-unused-variable -Wno-int-conversion"
gcc -O1 -g -D_GNU_SOURCE "-DAEMU_GL_SOCKET=\"$SOCK\"" -I$D -I$D/.. -I$D/../.. $W -include $D/hostshim.h -o "$B/hostmain" $D/hostmain.c -lEGL -lGLESv2 -lpthread
gcc -O1 -g -Wall -Wextra -Wno-unused-function "-DBR_SOCKET_PATH=\"$SOCK\"" -o "$B/adss_gl_exec_test" adss_gl_exec_test.c
LIBGL_ALWAYS_SOFTWARE=1 "$B/hostmain" "$SOCK" > "$B/host.log" 2>&1 < /dev/null &
HOST=$!
trap 'kill $HOST 2>/dev/null || true' EXIT
for i in $(seq 1 25); do [ -S "$SOCK" ] && break; sleep 0.2; done
timeout 120 "$B/adss_gl_exec_test"
