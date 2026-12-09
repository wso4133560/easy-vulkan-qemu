#!/bin/bash
set -eu
src=$(cd "$(dirname "$0")" && pwd)
out=${1:?pass output directory}
mkdir -p "$out/include"
cd "$out"
ln -sfn /usr/include/vulkan include/vulkan
ln -sfn /usr/include/vk_video include/vk_video
{ echo 'LIBRARY vulkan-1.dll'; echo EXPORTS; grep -oE '\bvk[A-Z][A-Za-z0-9_]*\(' "$src/probe.c" | tr -d '(' | sort -u; } > vulkan.def
x86_64-w64-mingw32-dlltool -d vulkan.def -l libvulkan-1.a
x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -Werror -Wno-missing-braces -static -Iinclude "$src/probe.c" -L. -lvulkan-1 -lgdi32 -luser32 -lwinmm -lm -o probe.exe
x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -Werror -Wno-missing-braces -DBENCH_FAST -static -Iinclude "$src/probe.c" -L. -lvulkan-1 -lgdi32 -luser32 -lwinmm -lm -o probe-fast.exe
cc -O2 -std=c11 -Wall -Wextra -Werror "$src/host-observe.c" -lX11 -lXtst -o host-observe
x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -Werror -static "$src/display-mode.c" -luser32 -o display-mode.exe
