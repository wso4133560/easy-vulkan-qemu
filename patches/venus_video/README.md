# Venus Vulkan Video 运行库

本目录配套 [D3D11 AV1 入口](../../video/guest/venus/README.md)。只更新 UMD 或只替换客体 Vulkan ICD，都不足以打通完整的解码链路。宿主 virglrenderer 与客体 ICD 必须采用匹配的视频协议和 AV1 标准结构。补丁保留原有命令编号，补充视频命令、能力、队列信息和参数生命周期管理。宿主不使用传统 virgl 视频后端。

## 固定来源

[manifest.json](manifest.json) 记录上游仓库、提交和补丁应用后的逐文件 SHA-256。Linux 和宿主以社区 Vulkan Video 分支为基础。Windows 从 UTM Mesa 开始，单独移植 WDDM 与视频改动。Triton 用户态驱动的源码和补丁独立维护。

| 源码目录 | 作用 | 补丁 |
|---|---|---|
| `src/virgl` | 宿主 Venus 解码命令转发和渲染进程计数 | `virgl-av1.patch` |
| `src/wmesa` | Windows x64 Venus ICD | `wddm-venus-video.patch` |
| `src/mesa` | 可选的 Linux 客体 ICD 和 vtest | `mesa-av1.patch` |
| `src/proto` | 可选的 venus-protocol 开发源和测试 | `proto-av1.patch` |

所需协议头已包含在两端补丁中。`--all` 额外准备 Linux ICD 和协议开发源。上游源码及修改仍遵循各自的许可条款。此处不包含 SDK、WDK、签名材料或系统驱动。

## 准备和编译

在仓库根目录执行。测试使用 Ubuntu、Python 3、Git、GNU patch、GCC/G++ 12、Meson 1.11.1、Ninja、Mako 以及上游需要的 Vulkan、EGL、libdrm 等开发包。Windows 交叉编译还需要 x86_64 MinGW-w64 的 POSIX C/C++ 编译器和 binutils、DirectX-Headers v1.618.1，以及[按步骤暂存的头文件](../../video/guest/venus/README.md)。构建目录建议采用不含空格的路径。

```bash
p=patches/venus_video
work="$PWD/temp/video-d3d11/runtime"
python3 "$p/prepare.py" "$work" --fetch --all
python3 "$p/prepare.py" "$work" --verify --all
CC=gcc-12 CXX=g++-12 bash "$p/build.sh" "$work" host
CC=gcc-12 CXX=g++-12 bash "$p/build.sh" "$work" windows \
  "$PWD/temp/video-d3d11/headers" "$DIRECTX_HEADERS"
CC=gcc-12 CXX=g++-12 bash "$p/build.sh" "$work" linux
```

已有离线源码时，在单独的工作目录按表格放置干净副本，首次把 `--fetch` 改成 `--apply`。它会先对全部目标执行试打补丁，再就地应用并校验改动文件。不要在个人开发检出目录上执行 `--apply`。`--verify` 仅检查清单中的文件。既有构建参数变动时使用新的构建目录。

主要产物为 `build-vr/server/virgl_render_server`、`build-vr/src/libvirglrenderer.so`、`windows/vulkan_virtio.dll`，以及可选的 `build-m/src/virtio/vulkan/libvulkan_virtio.so`。可通过 `JOBS` 指定编译并发度。脚本不会在宿主执行系统安装。QEMU 需要加载此构建的 libvirglrenderer，`RENDER_SERVER_EXEC_PATH` 应指向匹配的渲染进程。宿主 Vulkan 加载器要选中支持 AV1 的 NVIDIA ICD。

## Linux vtest 对照

在独立终端启动仅供本次测试的本地 vtest 服务，令客户端和服务端使用同一个独立套接字。下例中 `NVIDIA_ICD` 为宿主 NVIDIA 的 ICD 清单，`FIXTURES` 为已有的回放数据根目录。运行结束后只关闭本次启动的进程。

```bash
(
  set -eu
  export RENDER_SERVER_EXEC_PATH="$work/build-vr/server/virgl_render_server"
  export VTEST_SOCKET_NAME="$work/vtest-$$"
  VK_DRIVER_FILES="$NVIDIA_ICD" VK_ICD_FILENAMES="$NVIDIA_ICD" \
    "$work/build-vr/vtest/virgl_test_server" --no-virgl --venus \
    --socket-path "$VTEST_SOCKET_NAME" >"$work/vtest-$$.log" 2>&1 &
  server=$!
  trap 'kill "$server" 2>/dev/null || true; wait "$server" 2>/dev/null || true' EXIT
  for i in {1..150}; do test ! -S "$VTEST_SOCKET_NAME" || break; sleep 0.02; done
  test -S "$VTEST_SOCKET_NAME"
  export VN_DEBUG=vtest,no_nvidia_drm_spoof
  export VK_DRIVER_FILES="$work/build-m/src/virtio/vulkan/virtio_devenv_icd.x86_64.json"
  export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
  python3 video/tests/venus_fixtures.py \
    temp/video-d3d11/core/guest/venus/evq-venus-replay --mode venus \
    "$FIXTURES"/{640x360,854x480,1280x720,1920x1080}
)
```

此对照可以验证协议和逐帧输出，未经过 Windows 的 D3D11、VideoProcessor、浏览器和桌面合成。宿主 `VIDEO-EVIDENCE` 计数只在最初若干次和 2 的幂次打印。已观察的最大值是下界，不能当作输出帧数。

## Host burst experiment

在宿主渲染进程启动前设置 `EVQ_VKR_BURST=1` 才启用。变量应传入真正加载此版本 virglrenderer 的进程，包含独立的 virgl_render_server。默认未设置，其他值沿用原策略。每个命令环在线程启动时读取一次。仅在连续提交后的短窗口额外调用 thrd_yield，保留原有空闲通知、同步、超时和错误检查。每一毫秒的计时段最多两个额外窗口，每次上限 80 微秒或 256 次。窗口从上次处理命令结束算起，预算不跨过空闲状态。可能增加宿主 CPU 时间，启用前应比较同工作负载下的等待、丢帧和 CPU 开销。撤销变量并重启本次渲染进程即可恢复。

在源码校验通过后，执行 `python3 patches/venus_video/test_burst.py "$work"` 验证生产补丁中的策略函数和边界。仍须真实构建并跑端到端回归。
