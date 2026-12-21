#!/usr/bin/env bash
# Build a private executable. No system package installation or changes to QEMU.
set -euo pipefail
umask 077
if [[ $# != 3 ]]; then
    echo 'usage: build.sh FFMPEG_INCLUDE_ROOT NV_CODEC_INCLUDE_ROOT NEW_OUTPUT' >&2
    exit 2
fi
src=$(cd -- "$(dirname -- "$0")" && pwd -P)
test -f "$1/libavcodec/avcodec.h"
test -f "$1/libavutil/hwcontext_cuda.h"
test -f "$2/ffnvcodec/dynlink_loader.h"
test -f "$2/ffnvcodec/nvEncodeAPI.h"
test ! -e "$3"
test ! -L "$3"
tmp=$(mktemp -- "$(dirname -- "$3")/.cuda-relay.XXXXXXXX")
trap 'rm -f -- "$tmp"' EXIT
gcc -O2 -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror \
    -isystem "$1" -isystem "$2" -fstack-protector-strong -Wl,-z,relro,-z,now \
    -o "$tmp" "$src/cuda-relay.c" -l:libavcodec.so.60 -l:libavutil.so.58 -ldl
chmod 700 "$tmp"
ln -- "$tmp" "$3"
sha256sum -- "$3"
