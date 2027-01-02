#!/bin/sh
# Build musl-static x86_64 patch_hwc3_brightness into usb/installer/bin/patch_hwc3_brightness.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/usb/installer/bin/patch_hwc3_brightness"
mkdir -p "$(dirname "$OUT")"

docker run --rm \
  -e HOST_UID="$(id -u)" \
  -e HOST_GID="$(id -g)" \
  -v "$ROOT/tools:/src:ro" \
  -v "$(dirname "$OUT"):/out" \
  alpine:latest sh -ec '
    apk add --no-cache gcc musl-dev >/dev/null
    gcc -O2 -static -s -Wall -Wextra /src/patch_hwc3_brightness.c -o /out/patch_hwc3_brightness
    chmod 0755 /out/patch_hwc3_brightness
  '
ls -lh "$OUT"
