# 把远程 Vulkan 游戏显示在 Windows 客体窗口

启用回显后，游戏仍在 Windows 客体提交 Vulkan 命令，Linux 渲染器在宿主 GPU 上执行。渲染器在原生 Wayland 呈现前读取应用指明的交换链图像，并把完成的像素写入客体主 IVSHMEM BAR。Windows ICD 将像素显示在创建该 surface 的原始 HWND 客户区。这个模式仍须运行 Weston，宿主窗口和 Windows 客体窗口均可见。

## 启动

1. 在仓库根目录运行 `python3 scripts/remoting/prepare.py temp/remoting-src`。该命令下载并校验固定的上游源码，按 [补丁顺序](../patches/vulkan_remote/series) 应用所有变更，目标目录须尚未创建。也可传入 `--archive /path/to/remoting.tar.gz` 使用相同校验和的离线归档。从生成的目录按原 CMake 流程分别编译 Linux 的 `vulkan_remoting_server` 和 Windows x64 的 `vulkan_remoting_icd`。
2. 为客体准备合适容量的主 BAR。已有 8 MiB 主 BAR 可显示 640×480 和 800×600。1080p 使用 32 MiB。创建新测试 VM 配置时，在宿主私有目录执行 `python3 guest/desktop-present/create-primary-bar.py /path/to/private/primary.bin --mib 32`，把 QEMU 主 `memory-backend-file` 的 `mem-path` 指向该文件、`size` 设为 `32M`、`share` 设为 `on`。可用参数是 `-object memory-backend-file,id=primary,mem-path=/path/to/private/primary.bin,size=32M,share=on -device ivshmem-plain,memdev=primary`。现有测试机已有主设备时，编辑其对应的内存后端。用于直接映射的第二个 DMA-BUF BAR 沿用既有配置。
3. 在 Linux 渲染器环境中将 `VK_REMOTING_IVSHMEM_FILE` 指向主 BAR 的同一文件，启动原有 Weston 和渲染器。Windows 中沿用已安装的 IVSHMEM 驱动。将新版 ICD、其原有 JSON 清单、[run-transport.cmd](../guest/ivshmem-readback/run-transport.cmd) 和 [run-desktop.cmd](../guest/desktop-present/run-desktop.cmd) 放在同一目录，保留清单中引用的 DLL 文件名。按测试网络设置 `VK_REMOTING_HOST` 和 `VK_REMOTING_PORT`，使用 `run-desktop.cmd game.exe [arguments]` 启动游戏。
4. 两种呈现方式按进程选取。客体设置 `VK_REMOTING_DESKTOP_PRESENT=1` 选择回显。删除该环境变量后，使用原有 `run-transport.cmd` 选择宿主呈现。启用回显需要新渲染器和可独占的主 BAR。请求失败时 ICD 会报告初始化错误。

不同 Windows surface 按交换链 ID 查找原始 HWND。每个 surface 在 HWND 上登记独立的窗口属性，绘制和状态查询均核验该标记，可识别同一进程重用的 HWND。真实键鼠事件由 Windows 发给游戏，回显模式关闭宿主到该窗口的事件转发。客体窗口改变大小时，能力查询读取客户区尺寸，随后可收到 `VK_SUBOPTIMAL_KHR` 以便重建交换链。最小化期间跳过 GDI 绘制。可在 Windows 进程环境中设置 `VK_REMOTING_DESKTOP_STATS=1` 记录实际完成的 GDI 绘制序号和尺寸，性能正式轮次应记录是否开启此日志。

## 帧传输与资源

- 主 BAR 前 4 MiB 和其后 64 KiB 保留给原有控制、读回、命令环与回复邮箱。剩余空间均分给两个 64 字节对齐的槽。32 MiB 时每槽 14,647,296 字节，扣除帧头后可用 14,647,232 字节。1920×1080 需 8,294,400 字节，2560×1440 需 14,745,600 字节，后者应配置 64 MiB。双方按实际映射长度协商，映射上限 128 MiB。
- 帧头含 64 位单调序号、交换链 ID、宽高、字节行距和 Vulkan 格式。渲染器原子取得空闲或待消费槽，写入后以 release 语义发布。Windows 用 CAS 取得读取所有权，遇到同一交换链的两个就绪帧时选择序号较大的，绘制和 `GdiFlush` 后释放槽。正在读取的槽不可覆盖。槽占满或同一交换链暂存复制未完成时可跳过中间帧。一个批次呈现超过两个交换链时，每批轮换优先捕获的窗口。
- GPU 提交消费应用的 present 等待信号量，将来源图像从 `PRESENT_SRC_KHR` 转为 `TRANSFER_SRC_OPTIMAL`，紧密复制到 host-visible 暂存缓冲，然后恢复呈现布局。每个交换链图像拥有用于原生 present 的二进制信号量。复制 fence 在独立线程上等待。非一致内存先执行 invalidate，成功的原生呈现才允许向 BAR 发布。复制提交与原生 present 均在对应 Vulkan 队列的工作线程中执行，控制线程可继续接收其他线程的主机信号和独立队列的操作。允许不同呈现队列族访问的是内部暂存缓冲，渲染器保留应用请求的交换链共享方式和队列族索引。
- Windows 使用顶向下的 32 位 DIB，行距为宽度乘 4，客户区按实时尺寸绘制。支持单层、非保护、恒等变换、不透明 SDR 交换链，颜色空间为 `SRGB_NONLINEAR_KHR`。可直接绘制 BGRA8，RGBA8 交换红蓝通道，A2R10G10B10 和 A2B10G10R10 把每个 10 位通道四舍五入到 8 位。宿主 surface 需支持 `TRANSFER_SRC`。不兼容的格式、容量或 surface 配置在创建交换链时返回错误。
- 主 BAR 沿用连接级独占租约，同一 VM 的两个独立 ICD 实例无法同时占用它。主线程集中管理 native 对象和 wire ID。活动交换链持有一个可复用暂存缓冲和一个发布线程。退役交换链的呈现信号量可能仍被 WSI 引用。成功的设备空闲操作按请求开始时的退役序号回收已完成批次，期间新增的批次保留至下一次设备空闲或设备销毁。

## 可复核验证

使用 Linux 测试 ICD 装配通过实际 Vulkan 远程协议连接正式渲染器，使用 Mesa llvmpipe 和独立 headless Weston，分别验证 640×480 和 1920×1080。每轮运行三个交换链，同批提交三个不同纯色图像并逐帧改变颜色，对收到的每一像素进行比对。每轮核对 20 帧，三个交换链分别为 7、7 和 6 帧，含呈现队列被未来主机信号阻塞的一帧。另一个客户端线程在约 150 ms 后调用 `vkSignalSemaphore`，呈现、实际像素发布和其后的操作均完成。

测试软件驱动仅提供一个原生队列。测试用第二队列桩补充同一 VkDevice 上的独立队列，它接受等待真实 timeline 值的空提交。在该队列等待期间，真实 lavapipe 渲染队列连续四个批次发布正确图像。两轮销毁交换链后执行实际的异步 `vkDeviceWaitIdle`，每轮日志均记录回收 12 个内部信号量。该回归使用软件渲染器和测试队列桩，客体桌面可见性、硬件帧率和输入至显示时延以实际 Windows VM 桌面探针为准。

可在测试宿主重放。将参数依次替换为已打补丁的 Vulkan remoting 源码、已编译渲染器的 Ninja 构建目录、临时输出目录、Weston 9 安装前缀。脚本会保留本次的 `probe.log`、`server.log` 和 `weston.log`。需要 Linux x86-64、Mesa lavapipe、Vulkan 和 Wayland 开发库、CMake、Ninja、C++17 编译器和 Python 3。

```sh
python3 guest/desktop-present/regression/run-wire-regression.py \
  temp/desktop-present-r3/src-v5 temp/desktop-present-r3/build-v5 \
  temp/desktop-present-r3/regression \
  --weston-prefix temp/transport-z2AOhzWa/quakeperf-adUOZ5LG/weston-pkgs/root/usr
```

`desktop_slots` 单元测试检查 8 和 32 MiB 布局、溢出输入、两种 10 位格式、RGBA/BGRA 颜色顺序，以及生产和消费线程竞争 100,000 次发布时的像素完整性。可用 `ctest --test-dir build -R desktop_slots --output-on-failure` 重放。
