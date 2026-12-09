#!/usr/bin/env bash
# Usage: build.sh /path/to/vgpu3d /empty/output /path/to/SDK/um /path/to/Vulkan-Headers/include
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
up=$(realpath "${1:?pinned vgpu3d checkout required}")
out=$(realpath -m "${2:?empty suite output required}")
sdk=$(realpath "${3:?directory containing DirectML.h required}")
vkh=$(realpath "${4:?Vulkan include directory required}")
rev=24abf2cee71fa129d88e71e4e6283c3de156db88
[[ $(git -C "$up" rev-parse HEAD) == "$rev" ]] || { echo "vgpu3d revision mismatch" >&2; exit 1; }
git -C "$up" diff --quiet HEAD -- src/umd || { echo "modified upstream tests" >&2; exit 1; }
mkdir -p "$out"
[[ -z $(ls -A "$out") ]] || { echo "output must be empty" >&2; exit 1; }
includes=$(mktemp -d)
trap 'rm -r "$includes"' EXIT
cp "$sdk/DirectML.h" "$includes/"
ln -s "$vkh/vulkan" "$includes/vulkan"
[[ ! -d $vkh/vk_video ]] || ln -s "$vkh/vk_video" "$includes/vk_video"
src="$up/src/umd"
for arch in x86_64 i686; do
    cc="$arch-w64-mingw32-gcc-posix"
    build() {
        local name=$1 source=$2
        shift 2
        "$cc" -O2 -msse2 -static -Wl,--no-insert-timestamp -o "$out/${name}_$arch.exe" "$source" "$@"
    }
    build d3d9 "$src/d3d9test/d3d9test.c" -ld3d9 -lgdi32
    build d3d10 "$here/d3d10test.c" -ld3d10 -ldxgi -luuid
    build d3d11 "$src/d3d11test/d3d11test.c" -ld3d11 -ldxgi -ld3dcompiler -luuid
    build d3d12 "$src/d3d12test/d3d12test.c" -ld3d12 -ldxgi -lgdi32 -luuid
    build gl "$src/gltest/gltest.c" -lopengl32 -lgdi32
    build vk "$src/vkcompute/vkcompute.c" -I"$includes"
    build caps "$here/caps.c" -ld3d12 -ldxgi -luuid
    dxr_headers=()
    if [[ -n ${DXR_INCLUDE:-} ]]; then dxr_headers=(-I"$DXR_INCLUDE"); fi
    build dxr "$src/dxrtest/dxrtest.c" "${dxr_headers[@]}" -ld3d12 -luuid
    # Generate an import library containing exactly the loader functions used by this probe.
    # --kill-at preserves 32-bit stdcall references while importing undecorated DLL exports.
    "$cc" -O2 -I"$includes" -c "$src/rttest/rttest.c" -o "$includes/rt.o"
    { echo EXPORTS; "$arch-w64-mingw32-nm" -u "$includes/rt.o" |
        sed -nE 's/.* U _?(vk[A-Z][[:alnum:]_]*(@[[:digit:]]+)?)$/\1/p'; } > "$includes/vulkan.def"
    (cd "$includes" && "$arch-w64-mingw32-dlltool" --dllname vulkan-1.dll --kill-at --def vulkan.def --output-lib vulkan.a)
    build vkrt "$includes/rt.o" "$includes/vulkan.a"
done
x86_64-w64-mingw32-gcc-posix -O2 -static -Wl,--no-insert-timestamp "$src/cltest/cltest.c" -o "$out/cl_x86_64.exe"
x86_64-w64-mingw32-g++-posix -O2 -static -Wl,--no-insert-timestamp -I"$includes" "$src/dmltest/dmltest.cpp" -o "$out/dml_x86_64.exe" -ld3d12 -ldxgi -luuid
x86_64-w64-mingw32-gcc-posix -O2 -static -Wl,--no-insert-timestamp "$here/desktop.c" -o "$out/desktop_x86_64.exe" -lgdi32 -ldwmapi
cp "$here/run.ps1" "$out/"
(cd "$out" && sha256sum *.exe > SHA256SUMS)
echo "Built suite from vgpu3d $rev in $out"
