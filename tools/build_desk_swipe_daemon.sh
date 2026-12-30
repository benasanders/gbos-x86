#!/bin/sh
# Builds the compact musl-static 4-finger touchpad desk-switching daemon (usb/installer/bin/desk_swipe_daemon).
set -eu
cd "$(dirname "$0")/.."
ROOT=$(pwd)
mkdir -p "$ROOT/usb/installer/bin"
if command -v docker >/dev/null 2>&1; then
  docker run --rm --platform linux/amd64 \
    -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
    -v "$ROOT/tools/desk_swipe_daemon.c":/src/desk_swipe_daemon.c:ro \
    -v "$ROOT/usb/installer/bin":/out \
    alpine:latest sh -ec '
      apk add --no-cache -q build-base linux-headers >/dev/null
      gcc -Os -s -Wall -Wextra -static -fno-ident -ffile-prefix-map=/src=. \
        -o /out/desk_swipe_daemon /src/desk_swipe_daemon.c -lm
      chmod 0755 /out/desk_swipe_daemon
      chown "$HOST_UID:$HOST_GID" /out/desk_swipe_daemon
    '
else
  CC=${CC:-musl-gcc}
  command -v "$CC" >/dev/null 2>&1 || CC=gcc
  "$CC" -Os -s -Wall -Wextra -static -fno-ident -o "$ROOT/usb/installer/bin/desk_swipe_daemon" "$ROOT/tools/desk_swipe_daemon.c" -lm
  chmod 0755 "$ROOT/usb/installer/bin/desk_swipe_daemon"
fi
ls -la "$ROOT/usb/installer/bin/desk_swipe_daemon"
