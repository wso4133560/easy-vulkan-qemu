#!/usr/bin/env bash
# Requires the staged sources from prepare.py. All outputs stay under WORK.
set -euo pipefail
if [ "$#" -lt 2 ]; then
    echo 'usage: bash build.sh WORK host|windows|linux [WINDDK DIRECTX_HEADERS]' >&2
    exit 2
fi
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(realpath "$1")
jobs=${JOBS:-4}
if [ "$2" = windows ]; then
    test "$#" -eq 4
    W=$(realpath "$3")
    DX=$(realpath "$4")
fi
cd "$WORK"
python3 "$HERE/prepare.py" --verify .
common=(--buildtype=release --wrap-mode=nodownload)
case "$2" in
    host)
        meson setup build-vr src/virgl "${common[@]}" -Dvenus=true -Dvideo=false -Dplatforms=egl
        ninja -C build-vr -j"$jobs"
        ;;
    windows)
        mkdir -p build-w/include windows
        cp "$HERE/vgpu_mingw_ddk.h" build-w/
        for i in directx dxguids; do
            test -d "$DX/include/$i"
            test -e "build-w/include/$i" || ln -s "$DX/include/$i" "build-w/include/$i"
        done
        args="-I$W -include $WORK/build-w/vgpu_mingw_ddk.h -D_assert=vgpu_mesa_assert -D_wassert=vgpu_mesa_wassert"
        meson setup build-w src/wmesa --cross-file "$HERE/mingw64.ini" "${common[@]}" \
            -Dvulkan-drivers=virtio -Dgallium-drivers= -Dplatforms=windows -Dllvm=disabled \
            -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled \
            -Dzstd=disabled -Dzlib=disabled -Dbuild-tests=false -Dvideo-codecs= \
            -Dspirv-tools=disabled -Dexpat=disabled -Dshader-cache=disabled -Dvulkan-layers= \
            -Dtools= -Ddefault_library=static -Db_ndebug=true -Dc_link_args=-static \
            -Dcpp_link_args=-static "-Dc_args=$args" "-Dcpp_args=-I$W"
        ninja -C build-w -j"$jobs" src/virtio/vulkan/vulkan_virtio.dll
        x86_64-w64-mingw32-strip -o windows/vulkan_virtio.dll build-w/src/virtio/vulkan/vulkan_virtio.dll
        ;;
    linux)
        python3 "$HERE/prepare.py" --verify --all .
        meson setup build-m src/mesa "${common[@]}" -Dvulkan-drivers=virtio -Dgallium-drivers= \
            -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false \
            -Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dzstd=disabled -Dvideo-codecs= \
            -Dbuild-tests=false -Dshared-glapi=disabled
        ninja -C build-m -j"$jobs"
        ;;
    *)
        echo 'choose host, windows, or linux' >&2
        exit 2
        ;;
esac
