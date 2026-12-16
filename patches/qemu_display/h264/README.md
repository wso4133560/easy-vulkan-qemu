# RFB H.264 桌面编码

这是 Linux x86-64 下的可选发送端。Windows 仍然通过原有 WDDM 与 Venus 渲染，浏览器使用工作台自带的 noVNC 和 WebCodecs。启用后，支持 [RFB 编码 50](https://www.iana.org/assignments/rfb) 的客户端可以请求 H.264。按需刷新与编码选择是两个独立选项，默认都关闭。

## 构建与验证

先按[原补丁说明](../README.md)准备未改写的 QEMU 11.1.4 及其原始 Linux 构建目录。在单独目录解压 [nv-codec-headers n12.2.72.0](https://github.com/FFmpeg/nv-codec-headers/releases/tag/n12.2.72.0)，将 `headers` 指向含有 `ffnvcodec/` 的 include 目录。无需向操作系统安装新库。以下命令在原 QEMU 的编译环境中运行。

```sh
mkdir -p temp
stage=$(mktemp -d "$PWD/temp/avc.XXXXXXXX")
python3 patches/qemu_display/prepare.py "$src" "$stage/ui" --h264
python3 video/tools/desktop/modules.py "$src" "$build" "$stage/runtime" \
  --vnc-release --vnc-overlay "$stage/ui" --nvcodec-include "$headers"
python3 patches/qemu_display/h264/smoke_h264.py \
  "$stage/runtime/qemu-system-x86_64" --firmware "$src/pc-bios"
```

准备步骤先核对原始源文件与按需刷新补丁，再应用 H.264 补丁。增量构建仅替换 VNC 编译单元并加入独立的编码器目标文件。所需新状态在连接结构和显示结构的尾部。保留现有工作线程与会话结构布局。其他版本、交叉工具链或布局变动需要单独验证，禁止复用不同构建的目标文件。

运行时需能通过驱动加载 `libcuda.so.1`、`libnvidia-encode.so.1` 及其驱动依赖和 CUDA 设备 0。在容器中也需让这些设备及库对启动进程可见。本次 565.57.01 环境还需要同版本的 `libnvcuvid.so.1`。无编码器的独立环境下，可给上述检查添加 `--no-encoder` 验证回退。非 KVM 检查可另加 `--accel tcg`。测试使用暂停的无盘虚拟机与私有套接字，检查两种协商顺序、强制刷新、切换编码、空闲请求、并行普通客户端及 Tight 回退的矩形头。

有可用的本机 C 编译器、FFmpeg 和 NVIDIA 驱动时，可额外运行 `python3 patches/qemu_display/h264/check_pixels.py "$headers"`。脚本在临时目录中编码三组移动色块，依次测试 1024×768、1280×720 和 1024×768。每组解码 16 帧，再从第 9 帧独立解码后半段，核对帧号、颜色和刷新点。FFmpeg 需提供 `trace_headers`，以校验每个参数集的 `max_num_reorder_frames=0`。

建议再为上述命令加上 `--browser-page "$stage/check.html"`，将生成的自包含 HTML 文件复制到查看端，用实际浏览器打开。它使用默认 WebCodecs 解码器，每提交一帧就等它输出，不调用 `flush()`，检查 48 帧的尺寸、时间戳和移动标记。若首帧一直不返回，远程控制台可能在等待画面的同时停止处理下一次更新。仅用离线整段解码无法排除此类卡顿。

可选的[连续更新](../README.md#连续更新)与编码协商独立。需要两种功能时，在上面的 `prepare.py` 命令中同时使用 `--h264 --flow`，并在启动参数中另外启用 `evq-flow=on`。单独使用 `--h264` 仍生成原五文件构建。

## 启动和回退

- 在 Qt 虚拟机设置的“QEMU 与固件”中勾选“优先使用 H.264 硬件编码”，配置字段为 `vncH264`。先执行运行环境检查，再重新启动虚拟机。Web 详情页显示配置意图。实际发送取决于客户端与硬件。
- 使用仓库提供的 [Linux 包装器](../../../docs/vgpu3d-backend.md)时，可在启动工作台前设置 `export VGPU3D_QEMU_SYSTEM="$stage/runtime/qemu-system-x86_64"`，沿用已配置的虚拟机目录与宿主库。包装器按进程选择二进制文件，环境检查与正式启动需使用同一环境。取消选择时执行 `unset VGPU3D_QEMU_SYSTEM` 并关闭旧运行时不支持的功能。
- 使用 `scripts/vgpu3d/workbench-vgpu3d.py` 时传入 `--vnc-h264`，可叠加 `--vnc-refresh`。直接使用补丁运行时时，示例为 `-vnc unix:/path/vnc.sock,evq-refresh=on,evq-h264=on`。不要向旧版 QEMU 传这些参数。
- 浏览器应在可以使用 WebCodecs 的环境中访问。局域网可沿用工作台的 HTTPS 入口。协商时遵守客户端顺序。编码失败后，该连接回到客户端支持的 Tight 或 Raw，重新连接才重试硬件。关闭控制台后，查看 QEMU 日志中的 `EVQ-NVENC H264 frames=`、累计字节与尺寸。日志计数包含桌面变化，不能代替源视频的显示帧率。
- 如出现色差、小字变糊、显存压力、延迟或兼容性问题，关机后取消 H.264 选项，保留需要的按需刷新设置。脚本模式省略 `--vnc-h264`，直接启动则去掉 `evq-h264=on`。

## 边界

编码器保留增量请求和 QEMU 输出节流。一次有效更新编码整个桌面的稳定副本，使用单切片 H.264、4:2:0、无 B 帧和无前瞻。桌面必须为 24 位颜色、偶数宽高，范围为 160×96 至 4096×2160，硬件支持范围还可能更窄。NVENC 在 VNC 工作线程运行，等待期间释放显示锁。路径包含桌面快照和编码输入复制，图像有损。静态办公界面和高分辨率负载需分别评估。
