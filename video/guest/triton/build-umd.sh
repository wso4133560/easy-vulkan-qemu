#!/usr/bin/env bash
# Cross-build just the x64 UMD and the real-texture replay harness.
set -euo pipefail
if [ "$#" != 5 ]; then
    echo 'usage: bash build-umd.sh clean-utm-mesa clean-vgpu3d winddk Vulkan-Headers/include new-output' >&2
    exit 2
fi
HERE=$(cd "$(dirname "$0")" && pwd)
VIDEO=$(cd "$HERE/../.." && pwd)
MESA=$(realpath "$1")
VGPU=$(realpath "$2")
DDK=$(realpath "$3")
VK=$(realpath "$4")
OUT=$(realpath -m "$5")
T=x86_64-w64-mingw32
CC=$T-gcc-posix
for h in "$DDK/d3d10umddi.h" "$DDK/dxva.h" "$VK/vk_video/vulkan_video_codec_av1std_decode.h"; do
    test -f "$h" || { echo "Missing header $h" >&2; exit 1; }
done
mkdir -p "$(dirname "$OUT")"
mkdir "$OUT"
cd "$OUT"
python3 "$HERE/prepare.py" "$MESA" "$VGPU" "$OUT/stage"
N="$MESA/src/virtio/neptune"
SRC="$OUT/stage/src"
UMD="$SRC/umd3d"
TR="$SRC/virtio/neptune/triton"
common=(-O2 -g -std=gnu11 -I"$DDK")
ddi=("${common[@]}" -I"$VK" -DWIN32_LEAN_AND_MEAN -DCOBJMACROS -DVGPU_DXVK_INPROC
     -include "$HERE/vgpu_mingw_ddk.h" -include stddef.h
     -I"$TR" -I"$N" -I"$SRC" -I"$MESA/src" -I"$MESA/include" -I"$MESA/src/util"
     -I"$SRC/virtio" -I"$MESA/src/virtio" -I"$UMD" -Wno-unused-function -I"$HERE"
     -I"$VIDEO/guest/venus" -I"$VIDEO/include")
if [[ ${EVQ_WINDOW_PROBE:-0} == 1 ]]; then ddi+=(-DEVQ_WINDOW_DIAGNOSTICS); fi
libs=(-Wl,--allow-multiple-definition -static -ldxguid -luuid -lgdi32 -luser32 -lole32 -ladvapi32)
objects=()
for f in tritonResource tritonDDI tritonView tritonState tritonShader tritonDxbc tritonQuery \
         tritonDxgi tritonPresent tritonKm tritonHostCaps tritonDDI12 tritonResource12 \
         tritonDescriptor12 tritonList12 tritonPipeline12 tritonPresent12 tritonQueue12 tritonDxil; do
    "$CC" "${ddi[@]}" -c "$TR/$f.c" -o "$f.o"
    objects+=("$f.o")
done
for f in vgpu_d3d12_backend vgpu_triton_backend; do
    "$CC" "${ddi[@]}" -c "$UMD/$f.c" -o "$f.o"
done
for f in vgpu_av1_video vgpu_sdk_guids; do
    "$CC" "${ddi[@]}" -c "$HERE/$f.c" -o "$f.o"
done
for f in av1 params; do
    "$CC" "${common[@]}" -I"$VK" -Wall -Wextra -Werror -c "$VIDEO/guest/venus/$f.c" -o "$f.o"
done
printf 'LIBRARY vgpu_d3d11.dll\nEXPORTS\n    OpenAdapter10_2\n    OpenAdapter12\n' >vgpu_d3d11.def
# The WDK declares identical file-scope constants in multiple translation units.
"$CC" -shared -o vgpu_d3d11-symbols.dll "${objects[@]}" vgpu_d3d12_backend.o vgpu_av1_video.o \
    av1.o params.o vgpu_triton_backend.o vgpu_sdk_guids.o vgpu_d3d11.def "${libs[@]}" -lws2_32 -lsetupapi
"$T-strip" -o vgpu_d3d11.dll vgpu_d3d11-symbols.dll
"$CC" "${ddi[@]}" -DEVQ_DDI_TEST -c "$HERE/vgpu_av1_video.c" -o test-ddi.o
"$CC" "${ddi[@]}" -c "$VIDEO/tests/venus_ddi.c" -o harness.o
"$CC" -o ddi.exe harness.o test-ddi.o av1.o params.o vgpu_sdk_guids.o -ld3d11 -ldxgi "${libs[@]}" -lsetupapi
sha256sum vgpu_d3d11.dll ddi.exe
