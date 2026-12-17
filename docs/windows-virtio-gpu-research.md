# Windows 宿主下的 VirtIO GPU、vgpu3d 和 AMD Vulkan

2026-12-17 · Windows 宿主 · WHPX · Radeon 780M · QEMU 11.1.50（本机 3377670ee9 衍生构建）

## 结论

**Windows 11 独立测试机已用单个 VirtIO GPU 驱动主屏，并在宿主 Radeon 780M 上编码完整的 1024×768 桌面。** 第十节给出截图对照和复测方法。第九节保留双显卡和应用窗口测试。日常 Workbench 运行时保持原配置。

## 一、用已部署的 QEMU 查询设备

[小型 Multiboot 来宾](../scripts/vgpu3d/windows-capset/probe.c) 从 PCI 配置空间找到 `1af4:1050`，使用 VirtIO 现代接口完成特性协商，建立控制队列，发送 GET_CAPSET_INFO 和 GET_CAPSET。对公布的 Vulkan 能力进一步执行 CTX_CREATE 和 CTX_DESTROY。下表是来宾收到的结果。

| 设备 | PCI 类别 | 可见共享窗口 | 能力集 | 上下文 |
| --- | --- | ---: | --- | --- |
| virtio-vga | 0300 | 无 | 0 个 | 未请求 |
| 标准 VGA + virtio-gpu-rutabaga-pci | 0380 | 512 MiB | 仅 3，版本 0，112 字节 | 创建和销毁成功 |
| virtio-vga-rutabaga，显式启用 blob | 0300 | 4 GiB | 仅 3，版本 0，112 字节 | 创建和销毁成功 |

两种 rutabaga 配置均设置 `gfxstream-vulkan=on,wsi=surfaceless`。两者的低 32 位特性为 `0x3000001b`，包含 3D、RESOURCE_BLOB 和 CONTEXT_INIT。共享窗口是 PCI 可见地址范围，不代表已经分配的物理显存。QEMU 日志明确选择了 AMD Radeon 780M。单纯配置更大的窗口没有改变协议。

另用微软中文 Windows 11 安装 ISO 启动独立 WinPE，未挂系统盘。双显卡时，按硬件 ID 查找得到 `PCI\VEN_1AF4&DEV_1050&SUBSYS_11001AF4&REV_01`，兼容 ID 含 `CC_038000`，名称为「视频控制器」，问题代码 28。仅枚举 Display 类没有查到它。这个结果说明 WinPE 已发现 PCI 设备，尚无匹配驱动生效。单显卡 4 GiB 配置只确认了 QEMU PCI 枚举和安装界面输出，未取得该模式的 WinPE PnP 结果。

## 二、为什么不能直接安装 Ubuntu 方案的驱动

[项目锁定版本](../guest/vgpu3d/release.json)为 1.0.26340.12530。[该版 vgpu3d 说明](https://raw.githubusercontent.com/fastchain/vgpu3d/24abf2cee71fa129d88e71e4e6283c3de156db88/README.md)展示了 Mesa Venus ICD、viogpu3d.sys、VirtIO GPU 和宿主渲染服务之间的关系。[Mesa Venus 文档](https://docs.mesa3d.org/drivers/venus.html)说明 Vulkan 命令序列化、宿主扩展和共享内存依赖。[QEMU 设备文档](https://www.qemu.org/docs/master/system/devices/virtio/virtio-gpu.html)区分了 2D、virglrenderer 和 rutabaga 后端。

本机外部 QEMU 源码中，`include/standard-headers/linux/virtio_gpu.h` 定义 gfxstream Vulkan 为 3，Venus 为 4。`hw/display/virtio-gpu-rutabaga.c` 将能力查询及上下文创建交给 rutabaga。`hw/display/virtio-gpu-virgl.c` 在开启 Venus 时请求 VENUS 与 RENDER_SERVER 标志，能力长度非零才公布 4。

- 部署中的 QEMU 没有 `virtio-vga-gl`。当前 [启动器](../src/vm_profile.cpp) 的 Venus 选项针对 Linux KVM，Windows 的 Vulkan 选项添加 rutabaga 设备。
- 另测本机 MSYS2 virglrenderer 1.1.1，与部署中的 rutabaga 路径相互独立。关闭普通 VirGL 并请求 Venus 时，初始化返回 0，但能力 4 的长度为 0。加上 RENDER_SERVER 后初始化返回 -1，报告未启用渲染服务。仅重新链接现有 DLL 无法满足需求。
- Windows AMD 驱动枚举出 Vulkan 1.4.359、VK_EXT_external_memory_host 及 Win32 外部内存、信号量和栅栏扩展。未枚举出 Linux 路径依赖的 external_memory_fd、dma_buf 和 DRM 格式修饰符。Win32 句柄需要专门实现资源共享和同步。
- Linux 已验证的环境见 [vgpu3d 后端](vgpu3d-backend.md)。这里没有测试 vgpu3d 安装后的设备状态或 WDDM 降级行为。不能从代码 28 推断驱动安装后会返回哪个错误码。

## 三、WHPX 下的独立 Vulkan 图形实验

```text
专用来宾写入序号和颜色种子 → VirtIO GPU BAR4 控制页
    → QEMU 内测试回调 → AMD Vulkan 图形队列
    → 512×512 RGBA8_UINT 颜色附件，按种子清除四个象限
    → vkCmdCopyImageToBuffer → 导入的 BAR4 像素页
    → 屏障、栅栏、完成序号 → 来宾逐像素验证
```

[实验构建](../scripts/vgpu3d/windows-capset/build_bar.py) 仅在临时目录暂存一份 PCI 设备源文件，重新编译并链接测试程序。[专用回调](../scripts/vgpu3d/windows-capset/bar-test.inc) 在 BAR4 开头保留 2 MiB。前 1 MiB 用于控制，后 1 MiB 由 [Vulkan 测试渲染器](../scripts/vgpu3d/windows-capset/bar-render.c) 通过 [VK_EXT_external_memory_host](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportMemoryHostPointerInfoEXT.html) 导入，要求 HOST_VISIBLE、HOST_COHERENT，实测对齐要求 4096 字节。GPU 仍执行一次图像到缓冲区的复制。测试代码不在宿主 CPU 上搬运图像。

**实验限制**　这是私有固定功能请求，使用自定义控制页，绕过通用 Vulkan 命令解码和标准 blob 映射。此前创建的 gfxstream 上下文在该阶段已经销毁。没有调用来宾 vkQueueSubmit，也没有运行 Windows DWM、DirectX、三角形着色器或 vgpu3d。专用程序占用部分 BAR 空间，按单设备、单进程生命周期编写，只能配套无盘探针使用，不能替换日常运行时。

| 项目 | 第一次 | 独立重新构建复测 |
| --- | ---: | ---: |
| 测试进程 PID | 28556 | 23556 |
| 验证帧数 | 4096 | 4096 |
| 验证像素数 | 1,073,741,824 | 1,073,741,824 |
| 逐像素差异 | 0 | 0 |
| 32 位滚动校验值 | 0x31e49dc5 | 0x31e49dc5 |
| Windows 3D 引擎四次采样，% | 9.10 / 8.91 / 9.02 / 9.06 | 9.08 / 9.02 / 9.11 / 8.85 |

这些是进程级活动证据，不能推算应用 FPS 或性能提升。独立的宿主 [Vulkan 计算探针](../guest/vulkan-probe/vk-readback.c) 另通过 262,144 个结果的回读验证。

## 四、复测

仓库根目录执行。需要已部署的运行时、固件、WHPX、Windows Python、UCRT64 的 clang 和 lld（或 Rust stable 的 rust-lld）。完整图形实验另需同一外部 QEMU 的现成 UCRT64 Ninja 构建、Vulkan 开发文件和 AMD 驱动。脚本无网络、无来宾磁盘，输出到新的 `temp/win-vgpu-*` 目录。

```powershell
$python = (Get-Command python.exe).Source
$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;$env:Path"
& $python -B scripts/vgpu3d/windows-capset/run.py
& $python -B scripts/vgpu3d/windows-capset/run.py --bar-build D:/code/qemu/build-windows-rutabaga
```

查看 result.json、各来宾的 txt、QEMU 的 err 和 gpu.csv。默认 4096 帧时按测试进程 PID 采样，采样不可用时检查 gpu_sampling_ok。原版运行时和临时实验程序的哈希分开记录。可用 `--frames 12` 快速验证像素，此时不采集 GPU 计数器。另可独立探测本机 virglrenderer。

```powershell
gcc scripts/vgpu3d/windows-capset/virgl-check.c -o temp/virgl-check.exe -lvirglrenderer
./temp/virgl-check.exe
./temp/virgl-check.exe server
```

退出码 2 表示初始化失败，3 表示 Venus 能力为空。WinPE 手工复测时使用上述双显卡和普通 QEMU，启动安装 ISO，在 Shift+F10 命令提示符执行 `pnputil /enum-devices /deviceid "PCI\VEN_1AF4&DEV_1050" /deviceids`。不要将实验程序用于 WinPE。

## 五、Windows 独立进程间的 Venus 命令验证

本节的两个进程都运行在 Windows 宿主。第三节和本节分别测试共享页与协议。第六节把编码器移入来宾，把解码器集成进临时 QEMU。

```text
evq-venus-client.exe                            evq-venus-renderer.exe
Mesa vn_call / vn_async → Venus 请求 → 匿名管道 → vn_dispatch_command
                                                  ↓ 解析虚拟对象 ID、替换嵌套句柄
                                              vulkan-1.dll → AMD Radeon 780M
Mesa 解码器             ← Venus 回复 ← 匿名管道 ← virglrenderer 生成的回复编码器
```

### 已验证的范围

- [客户端](../scripts/vgpu3d/windows-venus/client.c) 采用 [Mesa 26.1.6](https://deb.debian.org/debian/pool/main/m/mesa/mesa_26.1.6-1.dsc) 自带的 Venus 协议生成代码（70991d4c）。它不链接 Vulkan 加载器，根据返回的设备属性选择 780M，再查询队列族、内存属性和缓冲区要求。请求的核心 API 版本为 Vulkan 1.1。
- [渲染进程](../scripts/vgpu3d/windows-venus/renderer.c) 采用 [virglrenderer 1.3.0](https://deb.debian.org/debian/pool/main/v/virglrenderer/virglrenderer_1.3.0-1.dsc) 的 Venus 生成代码（9fa07f3c）。两端的 wire format 均为 1。使用上游解码、分派、句柄替换和回复编码函数。项目代码提供流适配、有限对象表、原生 Vulkan 回调及回读验证。只注册了本测试用到的命令。
- [管道适配](../scripts/vgpu3d/windows-venus/vn_ring.h) 逐条发送 Venus 负载。每条请求和回复各有一个本地小端 32 位长度前缀。异步命令返回空包作为本地确认。此处没有实现 VirtIO ring、blob、capset 协商或跨虚拟机内存映射。
- 该测试只接收配套客户端的可信输入，使用单实例、单设备、固定大小对象表。资源销毁后不复用 ID，退出时释放进程。不能直接接到不受信任的来宾或用作常驻渲染服务。

### 实测结果

客户端经 Venus 枚举到 `AMD Radeon 780M Graphics`，PCI ID 为 `1002:15bf`，报告 Vulkan 1.4.359。逻辑设备 ID 为 40，队列 ID 为 41，队列族为 0，队列索引为 0，队列标志为 `0x0f`。两个 ID 是本次会话的协议标识，原生句柄只保留在渲染进程中。

| 项目 | 单次提交 | 7 秒连续提交 |
| --- | ---: | ---: |
| 客户端 PID | 2732 | 20060 |
| 渲染进程 PID | 15172 | 20864 |
| Venus 请求数 | 28 | 80,797 |
| vkQueueSubmit 成功次数 | 1 | 26,924 |
| vkWaitForFences 成功次数 | 1 | 26,924 |
| vkCmdFillBuffer 填充值 | 0xbed51234 | 0xa73c519d |
| 结束时匹配的 32 位值 | 2,097,152 / 2,097,152 | 2,097,152 / 2,097,152 |
| Windows 3D 引擎采样（%） | 未采集 | 79.13 / 79.72 / 77.97 / 78.22 |

两个进程每轮重新创建。每次 [vkQueueSubmit](https://docs.vulkan.org/refpages/latest/refpages/source/vkQueueSubmit.html) 提交一个主命令缓冲区，内含 8 MiB 的填充操作和 TRANSFER_WRITE → HOST_READ 内存屏障。连续测试重复提交同一个录制好的缓冲区，每次等待栅栏成功后才复位栅栏并再次提交。每轮末尾，渲染进程用 vkMapMemory 映射 HOST_VISIBLE、HOST_COHERENT 内存并逐字检查一次。没有逐次回读，也没有测试显示帧率、三角形绘制或 DWM。

Windows GPU Engine 计数器按渲染进程 PID 过滤。此处没有 QEMU 进程参与。要确认虚拟机端到端硬件加速，仍需在真实来宾里复现操作，并同时采集 QEMU 及其独立渲染进程的计数器。

### 复测与核查

在仓库根目录执行，使用 Windows x64、Python 3.11 或更新版本、MSYS2 UCRT64 GCC、binutils、Vulkan 开发文件、AMD 驱动及系统 curl。首次运行下载两个源码包，按 SHA-256 校验后只提取所需头文件。缓存位于 `temp/venus/`。可用 `--ucrt` 指定工具链路径。

```powershell
python -B scripts/vgpu3d/windows-venus/run.py --quick
python -B scripts/vgpu3d/windows-venus/run.py
```

[复测脚本](../scripts/vgpu3d/windows-venus/run.py) 每次新建 `temp/venus/run-*`。查看 `result.json`、两个导入表、`single/` 和 `repeat/` 里的两端日志及 `wire.bin`。连续测试另存 `repeat/gpu.csv`。若计数器不可用，脚本会提示未观察到 GPU 活动，不能仅凭协议通过就报告引擎占用。二进制记录按请求长度、请求、回复长度、回复循环排列，所有长度均以字节计。脚本另行解析设备选择、填充值、队列、命令缓冲区、栅栏及返回值。已用单次记录的副本验证，篡改队列、命令缓冲区、栅栏、提交返回值或截断文件都会导致校验失败。

## 六、无盘虚拟机通过 VirtIO GPU 提交 Venus 命令

### 已验证的链路

```text
WHPX / q35 / 无盘 32 位 Multiboot 来宾
  来宾 C 程序 → Mesa 生成的 Venus 编码器 → BAR4 中的共享 ring
  VirtIO GPU controlq → SUBMIT_3D → vkNotifyRingMESA
                                      ↓
临时 QEMU 进程内的 Windows 后端
  读取 ring → virglrenderer 生成的解码器 → Vulkan 对象映射
  → AMD 780M 图形队列 → vkCmdFillBuffer → 内存屏障 → 栅栏
                                      ↓
  共享资源 1 返回 Venus 回复，资源 2 暴露 GPU 写入的 8 MiB 数据
  来宾读取并逐字校验 → 释放资源 → 销毁上下文
```

1. [来宾程序](../scripts/vgpu3d/windows-venus-vm/guest.c) 直接在 WHPX 虚拟 CPU 上运行。它复用前两阶段的 PCI 和 Mesa 客户端代码，协商 VirtIO 现代接口、3D、BLOB、CONTEXT_INIT，查询 160 字节的 Venus Capset 4，创建上下文 1。编码器使用探针分配的低位对象 ID。
2. [控制队列处理](../scripts/vgpu3d/windows-venus-vm/transport.inc) 支持两个固定的 HOST3D 可映射资源。来宾依次执行 CREATE_BLOB、CTX_ATTACH_RESOURCE、MAP_BLOB。在 BAR4 偏移 0 放置 128 KiB 控制资源，在偏移 2 MiB 放置 8 MiB 输出资源。结束时执行 UNMAP、DETACH、UNREF、CTX_DESTROY。控制命令按序核对 VirtIO fence ID。
3. [Venus 消费端](../scripts/vgpu3d/windows-venus-vm/vm-renderer.c) 通过 SUBMIT_3D 解码 vkCreateRingMESA、vkNotifyRingMESA 和 vkDestroyRingMESA。来宾把 Vulkan 命令写入 16 KiB 循环缓冲区，使用 vkSetReplyCommandStreamMESA 和 vkSeekReplyCommandStreamMESA 选择回复区域。后端在通知时同步消费命令并发布 head。来宾通过回复选择 PCI 1002:15bf 的 AMD 780M、队列族 0、索引 0。
4. [Windows 内存适配](../scripts/vgpu3d/windows-venus-vm/external.inc) 将来宾 VkImportMemoryResourceInfoMESA 指向的资源 2 转换为 VkImportMemoryHostPointerInfoEXT。缓冲区内存类型取 Vulkan 缓冲区与导入页面支持类型的交集。来宾从中选择可见且一致的类型。实测类型为 1。GPU 直接向映射页写入，回复流与结果缓冲区分离。
5. 来宾读取 TSC 生成本轮填充值，先用按位取反的值覆盖所有输出页。命令缓冲区包含 8 MiB 填充和 TRANSFER_WRITE → HOST_READ 屏障。每次非空提交都等待 Vulkan 栅栏，复用前先复位。每轮结束后，来宾通过 BAR4、宿主通过 vkMapMemory 各校验一次全部 2,097,152 个 32 位值。

### 实测与对照

最终构建沿用 virtio-gpu-rutabaga-pci 的 PCI 设备和队列框架。测试进程启用专用分支，跳过 rutabaga 和 gfxstream 初始化，直接在 QEMU 进程内分派 Venus。没有另起渲染进程或使用第五节的匿名管道。

| 指标 | 单次 | 连续测试 |
| --- | ---: | ---: |
| QEMU PID | 22504 | 2584 |
| 来宾生成的填充值 | 0x16a5a283 | 0x16ce9fff |
| Vulkan 提交与成功等待次数 | 1 | 33,312 |
| Venus 工作命令数，剔除传输控制 | 28 | 99,961 |
| 带 fence 的 VirtIO 控制请求数 | 43 | 99,976 |
| ring 字节数 | 1,864 | 7,730,016 |
| ring 回绕次数 | 0 | 471 |
| 来宾和宿主最终校验差异 | 0 | 0 |
| QEMU 3D 引擎四次采样（%） | 未采集 | 59.00 / 56.84 / 57.07 / 57.42 |

连续测试按来宾 RTC 秒变化计时，约 15 秒，跨过一次 16 位 VirtIO 队列索引回绕。四个 GPU Engine 样本仅代表采样时刻的该进程活动。提交重复使用同一个命令缓冲区，以上数字不可换算成桌面或游戏 FPS。两轮都记录到 WHPX 的中断向量 0 警告。探针轮询 used ring 并检查返回的 fence，不依赖中断，未验证中断驱动方式。

另以同一份单次测试 guest.elf 启动正式运行时，使用原 gfxstream-vulkan=on 配置。PID 11392 的来宾只查到 Capset 3、112 字节，在创建上下文前以 invalid Venus capset 退出。正式运行时的 SHA-256 在实验前后相同。第五节独立进程单次验证、第一节三种设备查询和第三节 12 帧快速回归均通过。

### 复测

在前两阶段的开发环境中，从仓库根目录执行。默认需要 D:/code/qemu/build-windows-rutabaga 的匹配构建产物、上级目录的 pc-bios、UCRT64 GCC 和 clang、lld 或 rust-lld、Windows Python 3.11 以上版本及本项目运行时。脚本对外部 QEMU 源文件和上游归档执行 SHA-256 校验，仅在 temp 下暂存修改过的编译单元、重新链接、编译来宾并启动无盘无网的测试机。

```powershell
python -B scripts/vgpu3d/windows-venus-vm/run.py --quick
python -B scripts/vgpu3d/windows-venus-vm/run.py
```

[脚本](../scripts/vgpu3d/windows-venus-vm/run.py) 将每轮结果放在新的 `temp/venus/vm-*` 目录。查看 `result.json`、`single/` 和 `repeat/` 的 `guest.txt`、`host.log`、`wire.bin` 及 `repeat/gpu.csv`。wire.bin 仅保存解码前的 Vulkan 工作命令和生成的回复，格式及独立校验方式见第五节。连续测试的正值样本保存在 gpu_active_samples。正式运行时对照是单独进行的实验，随证据包保存在 control 目录。

**限制**　该版本只支持可信的配套来宾、一个上下文和一个同步 ring。资源逻辑释放后，宿主页保留至测试进程退出。没有通用资源分配器、异步多队列、完整协议能力、设备复位或异常恢复。只用于上述无盘实验，不能替换日常运行时。尚未经过 Windows 11 来宾、WDDM、DWM 或 DirectX。

## 七、Windows 11 来宾实测

### 测试环境

准备过程中只在隔离的 Windows 11 副本中启用测试签名、暂存驱动、安装 Vulkan 运行库并关闭休眠。设备管理器记录为 `PCI\VEN_1AF4&DEV_1050`，服务 VioGpu3D，版本 1.0.26340.12530，ConfigManagerErrorCode 为 0。[驱动版本和校验值](../guest/vgpu3d/release.json)与[安装脚本](../guest/vgpu3d/Driver.ps1)保留在仓库。标准 VGA 同时存在，用于登录和显示桌面。测试机关闭网络，设置 4 个 vCPU、4 GiB 内存、4 GiB hostmem 窗口。

测试基盘 `vm/windows-venus-test/wddm-standalone.qcow2` 经离线转换，qemu-img compare 与准备盘一致，没有 backing file。每次测试创建新的 qcow2 写入层。早期 test、driver、gpu3 和 gpu4 写入层依赖原盘，原盘再次写入后不能继续使用这些旧层。gpu6 因实验进程崩溃作废。测试基盘保留 EVQWddmReport 启动诊断任务及 C:\EVQLab 下的程序。该任务在系统会话运行，这一轮 vkCreateInstance 返回 -9。以下成功数据全部来自登录后的用户会话。

### 命令和数据路径

[vk-readback.c](../guest/vulkan-probe/vk-readback.c) → 来宾 vulkan-1.dll → DriverStore 中的 virtio_icd.json 和 vulkan_virtio.dll → D3DKMT 和 VioGpu3D → VirtIO GPU Capset 4、SUBMIT_3D、共享命令环 → [实验后端](../scripts/vgpu3d/windows-wddm/dispatch.c) → 宿主 Vulkan 加载器和 AMD 驱动。宿主通过 VK_EXT_external_memory_host 导入 QEMU 内存，按设备内存对象 ID 关联 blob，来宾映射同一块内存并校验计算结果。控制台画面仍走标准 VGA，本实验没有测试帧编码。

适配依据为 [vgpu3d 的 WDDM 补丁](https://github.com/fastchain/vgpu3d/blob/24abf2cee71fa129d88e71e4e6283c3de156db88/patches/triton-mesa-vgpu-m1.patch)及 [Neptune 的物理设备处理](https://github.com/osy/virtio-win-mesa/blob/neptune/src/virtio/vulkan/vn_physical_device.c)。该分支要求渲染器提供 VK_KHR_external_memory_fd 才保留设备。测试后端仅在宿主有 VK_EXT_external_memory_host 时向 Venus 提供这个兼容标记，创建设备时转换成宿主扩展。实现限于测试用的可映射缓冲区，没有通用的 POSIX FD、dma-buf、跨进程图像共享或完整外部内存语义。仅允许可信测试来宾。

### 已核验的结果

来宾枚举到 `Virtio-GPU Venus (AMD Radeon 780M Graphics)`，PCI 1002:15bf，API 1.2.0。三轮都在同一实验 QEMU 进程 PID 2324 下执行，vkCreateDevice 返回 0，随后取得队列。每次提交执行 4,096 组、每组 64 个线程、每线程 256 轮整数运算。每轮结束后由来宾 CPU 独立计算最后一次提交的预期值，逐项检查 262,144 个 32 位字。

| Venus 上下文 | 秒 | 来宾 dispatch 次数 | 宿主完成提交数 | 最后一次 seed | 校验差异 |
|---|---:|---:|---:|---|---:|
| 569 | 1.012 | 185 | 185 | 750d6039 | 0 |
| 739 | 16.000 | 4,921 | 4,921 | 750d72b9 | 0 |
| 1067 | 16.006 | 5,012 | 5,012 | 750d7314 | 0 |

前两轮没有取得有效的同步 GPU 样本。第三轮在宿主本地时间 23:03:44 至 23:03:52 采到 PID 2324 的 Compute 0 利用率 57.60%、60.00%、43.00%、39.08%、52.30%、70.89%、45.83%、38.50%、42.85%。同进程启动期采样为 0。上述数据不能换算为桌面帧率。三次校验和相同，因为 seed 仅改变索引低 18 位的异或排列，程序还逐字比较了对应位置的结果。

### 复测

本机需要上节的外部 QEMU 构建、UCRT64、Python 和 pycdlib，以及已经准备好的独立测试基盘。以下命令在仓库根目录运行。第二条启动带 SDL 窗口的隔离测试机。登录后在来宾运行 `E:\probe.cmd`，完成后从 Windows 正常关机。控制台打印本轮 temp 目录。脚本不保存或输入账号密码。

```powershell
python -B scripts/vgpu3d/windows-wddm/run.py --prepare-only
python -B scripts/vgpu3d/windows-wddm/run.py
python -B scripts/vgpu3d/windows-wddm/verify.py temp/venus/windows-wddm-evidence 3
```

第三条检查本次已保存的证据。复测时改成新输出目录和从 1 开始的用户测试序号。脚本检查来宾、宿主和 PID 采样的匹配情况。实测用无窗口 QMP 控制台、只读 ISO、串口日志和单独的九次采样。整理后的 SDL 入口已验证构建与介质生成，默认每次采四个样本。

### 第七阶段的边界

* [D3D11 探针](../scripts/vgpu3d/windows-wddm/d3d-check.c) 显式指定 DXGI 的 1af4:1050 适配器。两次 D3D11CreateDevice 都返回 0x80004005。DXVK v3.1.1-7-gf3b90b84 日志明确跳过了不支持 Vulkan 1.3 的设备。未证实 DWM 硬件合成。后续需先验证外部信号量导入和 synchronization2，再检查共享图像、呈现与 DWM。
* 受控后端只实现所测指令子集，使用同步 vkQueueWaitIdle，固定资源表和内存上限，解码与驱动在 QEMU 进程内运行。缺少完整对象生命周期、并发队列、跨进程隔离、迁移和异常恢复。实验中曾因推送常量缺少解码存储导致 AMD 驱动模块内进程退出，修复后通过上述三轮。不能替换正式运行时或用于不受信任的程序。

## 八、Vulkan 1.3 同步与 D3D11 离屏绘制

### 从版本限制到可执行的命令

[Neptune 的物理设备处理](https://github.com/osy/virtio-win-mesa/blob/neptune/src/virtio/vulkan/vn_physical_device.c) 在启用 WSI 时检查外部信号量导入能力。缺少这项能力时会禁用 synchronization2，并把版本上限降至 1.2。来宾完成外部等待后，可通过 vkImportSemaphoreResourceMESA 传入资源 ID 0，表示已完成的二进制信号。宿主用一次空提交发出信号，并在其后的一次等待中消费它。

[同步实现](../scripts/vgpu3d/windows-wddm/sync.inc) 支持二进制信号量、时间线计数器、vkCmdPipelineBarrier2 和 vkQueueSubmit2。只有宿主设备达到 Vulkan 1.3 且查询到 synchronization2 时才向测试客户端提供所需的 Venus 同步导入标记。资源 ID 非零、重复信号和当前无法满足的队列等待都会被拒绝。独立的 AMD 宿主测试对资源 0 做了两次导入和消费，并检查了拒绝路径。来宾测试另外验证了两个 vkQueueSubmit2 和时间线到达 17，读回 262,144 个值 0x780d1337。来宾没有直接导入任意操作系统句柄。

为避免 Windows 后台图形进程进入不完整的实验渲染路径，宿主按 VkApplicationInfo 的应用名只向 evq-sync2、d3d.exe、d3d 和已有的 Ubuntu gfxstream compute and readback 探针提供新同步路径。这仅用于实验分流，应用名不能作为安全边界。没有对系统全局设置版本覆盖。来宾报告 API 1.3.0，仅验证了下列命令子集，未做 Vulkan 一致性认证。

### 真实 D3D11 路径

来宾 [d3d-check.c](../scripts/vgpu3d/windows-wddm/d3d-check.c) → DXGI 选择 1af4:1050 非软件适配器 → D3D11CreateDevice → DXVK → 来宾 Vulkan ICD → D3DKMT 和 VioGpu3D → VirtIO GPU → QEMU 内的 Venus 解码器 → 宿主 Vulkan 和 780M。新后端覆盖了本次需要的图形管线、描述符、动态状态、图像、图形内存分配、绘制和回读操作。

* **纹理清除对照**。PID 26728 在 16.016 秒内完成 199 次交替清除、复制和回读，每次对 256 × 256 个 RGBA8 像素进行完整比较。该版本的首次着色器测试在 vkCmdBindDescriptorSets2 停止。随后补上 KHR 入口和动态状态命令。
* **最终绘制**。PID 10032 在 DXGI 适配器 1 上成功创建设备，功能级别 11.0。来宾编译 Shader Model 5.0 顶点和像素着色器，用全屏三角形生成黄、绿、红、黑四个区域，每次绘制前交替清除底色。每轮复制到暂存纹理，按实际 RowPitch 逐像素比较。任意一次不匹配都会终止并返回非零。

| 同一次开机，PID 10032 | 宿主上下文 | 结果 |
|---|---:|---|
| D3D11 绘制 | 721 | 16.031 秒内 172 次，11,272,192 个像素全部匹配 |
| Vulkan 同步 | 935 | 两次 vkQueueSubmit2，时间线 17，1 MiB 回读通过 |
| Vulkan 计算 | 1065 | 16.001 秒内 5,940 次提交，最后一次的 262,144 个字全部匹配 |

宿主上下文 721 记录 vkCmdBeginRendering、vkCmdDraw、vkCmdCopyImageToBuffer2 各 172 条，包含初始化及同步操作共完成 177 次提交。绘制期间 GPU Engine 3D 的九个样本范围为 0.263%～0.939%，计算期间 Compute 0 的九个样本范围为 42.42%～72.69%。两者是不同工作负载。绘制耗时包含来宾 CPU 检查、同步回读和实验日志开销，不能当作显示帧率。当前桌面仍使用标准 VGA。系统服务会话自动测试在 vkCreateInstance 返回 -9，成功结果来自登录后的用户会话。

### 本机复测

使用第七节的独立基盘和环境。在仓库根目录执行以下命令。第一条构建测试介质并运行宿主信号量测试，预期先输出三次 LAB reject，再输出 PASS。第二条会创建全新的写入层，启动无网 SDL 实验窗口。

```powershell
python -B scripts/vgpu3d/windows-wddm/run.py --prepare-only --test-import
python -B scripts/vgpu3d/windows-wddm/run.py
```

在测试桌面依次运行 `E:\sync.cmd`、`E:\probe.cmd` 和 `E:\d3d.cmd --draw-repeat`，每项结束后再运行下一项。完成后正常关机。使用全新一次开机、每项只执行一次的目录核验。单独执行 `E:\d3d.cmd --repeat` 只做交替清除测试，请在另一次开机中运行。下列命令核验本次已保存的日志，可替换为启动脚本打印的目录。

```powershell
python -B scripts/vgpu3d/windows-wddm/verify.py temp/venus/windows-d3d11-evidence --graphics
```

本阶段使用无窗口 QMP 控制台、只读介质、串口和单独的九次采样。外部内存与窗口呈现的后续结果见第九节。

## 九、DXGI 窗口、DWM 和 AMD 硬件编码

2026-12-17 在无网独立写入层 `avc3.qcow2` 上实测，QEMU PID 为 30872。开机、登录、两项测试及正常关机期间只有一个 DWM Venus 上下文。测试程序显式选择 `1af4:1050`，功能级别为 11.0。

| 验证项 | 实测结果 |
| --- | --- |
| 窗口 | 上下文 89 录制 80 次绘制，完成 87 次队列提交。DXGI 双缓冲交换链 80 次 Present 均成功 |
| 合成 | dwm.exe 上下文 7 在 780M 创建设备，执行索引绘制，导入交换链资源 114、115，全程完成 1,195 次提交。4 张 QMP 截图均可见四色窗口和移动蓝条 |
| 跨进程共享 | 上下文 97 导出 131，上下文 105 导入同一资源。两个不同来宾 PID 各校验 65,536 个 BGRA 像素，均为 0 错误 |
| 编码 | 80 帧 256×256 BGRA 图像经 D3D11、AMF NV12 和 AVC 输出。解码后逐帧检查 4 条水平扫描线，蓝条每帧前进 4 像素，16 帧一个周期，共 5 个周期 |
| 宿主计数器 | 与编码日志匹配同一 PID、同一 GPU LUID。9 次采样的 3D、Video Codec 均有活动，峰值分别为 0.949% 和 0.422%。计数器覆盖进程内全部工作 |

### 图像路径与限制

来宾 [scene.c](../scripts/vgpu3d/windows-wddm/scene.c) → DXVK → vgpu3d WDDM → VirtIO GPU → Venus → 宿主 Vulkan → Radeon 780M。绘制完成后有两条路径。

* 窗口经 DXGI 交换链共享给来宾 DWM。宿主 [sharing.inc](../scripts/vgpu3d/windows-wddm/sharing.inc) 用 VirtIO 资源 ID 和上下文挂接关系管理 Win32 外部内存，NT 句柄留在宿主。仅支持已验证的单一修饰符和同一驱动的最优布局图像。渲染器按逻辑设备区分对象，描述符池复位时清除所属集合。命令环遇到尚未到达的控制队列序号时暂停后续命令。
* 编码在应用的动态渲染结束时分支。[media.inc](../scripts/vgpu3d/windows-wddm/media.inc) 将匹配的图像通过 GPU 复制到四张 D3D11 共享纹理之一。对应命令缓冲提交完成后，[media.cpp](../scripts/vgpu3d/windows-wddm/media.cpp) 在同一 GPU 上复制到 AMF 输入表面、转换为 NV12 并编码。此分支没有用 CPU 回读原始帧。来宾显示路径仍可有独立回读，编码分支也有 GPU 复制和同步等待。

初版仅凭 Present 成功会漏掉白窗。单张纹理的版本在连续录制两个绘制命令后才提交时，蓝条序列缺失第 14 帧。改为四张纹理后连续两轮均生成 80 帧。仍有 DXVK 共享 D3DKMT 元数据及显示器匹配警告。开机 SYSTEM 会话中的旧 Vulkan 探针仍返回 -9，交互用户测试另行执行。尚未覆盖任意应用、全桌面采集、动态分辨率、长期运行或异步多队列。MP4 按 10 fps 封装，8 秒为播放时长，不能代表实时性能。

### 复测与证据

沿用第七节的独立基盘。构建脚本按 `amf.sha256` 检查 [AMD AMF v1.4.36](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/tree/v1.4.36) 头文件，缺失时下载。需本机 AMD 驱动提供 amfrt64.dll，复核需要 FFmpeg，带截图复核另需 Pillow。所有写入均留在独立 overlay 或临时目录。仅用于可信配套来宾。

```powershell
python -B scripts/vgpu3d/windows-wddm/run.py --present --prepare-only --test-import
python -B scripts/vgpu3d/windows-wddm/run.py --present
```

在测试桌面依次运行 `E:\scene.cmd window` 和 `E:\scene.cmd share`，各运行一次，等前一项退出后再运行下一项。采集固定到首个 scene.exe 设备。正常关机后将下方目录替换成启动器打印的目录即可复测。此次实测使用 QMP 无窗口控制和单独采样。SDL 入口已验证构建，自动流程未单独跑完。复测脚本不会自动截取桌面，缺少截图时报告截图数为 0，只核对命令、资源、视频和 GPU 数据。

```powershell
python -B scripts/vgpu3d/windows-wddm/verify-present.py temp/venus/windows-present-evidence
```

本机证据包为 `temp/venus/windows-present-evidence.zip`，包含原始 H.264、无重编码封装的 MP4、截图、串口、宿主日志、GPU 采样与核验结果。核验脚本在四份负例中分别拒绝了错配的资源 ID、错误的来宾像素、其他进程的计数器及截断的码流。

## 十、单个 VirtIO GPU 主屏与 DWM 桌面采集

2026-12-17 在 Windows WHPX 上使用实验 QEMU、独立写入层 `desk5.qcow2` 和无网 Windows 11 来宾完成验证。设备枚举只有一个活动显示器，主屏为 `PCI\VEN_1AF4&DEV_1050`，原点 (0, 0)，分辨率 1024×768。原有虚拟机、系统驱动和工作台运行时保持不变。

### 为什么改用单显卡

双显卡启动时，标准 VGA 主屏原点为 (0, 0)，VirtIO GPU 扩展屏原点为 (1024, 0)。首次采集到的扩展屏只有背景和任务栏，主屏截图中的命令行及测试窗口都不在录像中。桌面模式因此改用 `-vga none -device virtio-vga,hostmem=4G,xres=1024,yres=768`。

单卡启动时修正了两处问题。Venus 间接命令流需要沿用当前命令环的回复编码器，控制队列不能写回这条回复流。来宾驱动挂接 64 MiB 帧缓冲区时还需要提交 16,384 条页记录。按每条 16 字节、每页 4 KiB 计算，仅页表就需要 64 个描述符，此外还有请求和响应。原 64 项控制队列下没有收到该资源的挂接命令，主屏全黑。仅在桌面实验模式启动时将控制队列改为 256 项，日志随即出现资源 3 的 16,384 个挂接项，登录画面和桌面恢复。构建只修改临时目录中的 QEMU 源码副本。

### 帧路径和采集时段

1. 来宾应用通过 DXVK、vgpu3d WDDM 和 VirtIO GPU 提交 Venus 命令。DWM 在宿主 780M 上合成应用交换链、任务栏及桌面。
2. [桌面采集逻辑](../scripts/vgpu3d/windows-wddm/media.inc)在 DWM 的 `vkCmdCopyImageToBuffer2` 位置识别单层 BGRA8 源图像。即使来宾只更新局部区域，也额外在 GPU 上复制整张 1024×768 纹理，经 D3D11 共享纹理、AMF 转换器和 AVC 编码器输出 H.264。来宾原有的显示读回继续用于主屏，QMP 截图只用于核对画面。
3. [采集控制](../scripts/vgpu3d/windows-wddm/desktop.py)收到串口的 `SCENE_PROBE window` 后创建独立标记，收到 `SCENE_RESULT=` 或超过 120 秒时撤销标记。测试窗口开始绘制后保存 QMP 截图并按 QEMU PID 采样。此轮登录前没有生成码流，随后运行跨进程共享测试时视频帧数也没有继续增长。

### 同次开机结果

| 项目 | 观察值 |
| --- | --- |
| DWM | QEMU PID 11092，DWM 上下文 7，导入资源 160、161，完成 2,923 次提交，正常退出 |
| 桌面视频 | 179 个可解码的 H.264 帧，全部为 1024×768。观察到 180 次候选复制，其中 172 次为局部更新。采集标记关闭时未提交给编码器的复制不写入视频 |
| 内容 | 应用 80 次 Present 成功。录像中有 88 帧含完整图案，覆盖蓝条的 16 个位置。DWM 会因其他桌面更新再次合成同一窗口 |
| 截图对照 | 18 张原始 QMP 截图中，16 张含完整图案，全部与附近的解码帧匹配。允许前后 3 帧误差。分区核对顶部、任务栏、应用窗口和下部背景，最大区域平均绝对误差为 1.869，通道范围 0–255 |
| GPU | PID 与 LUID 一致，9 次采样中 3D 及 Video Codec 均大于零。两者峰值分别约 1.28% 和 1.00%，统计覆盖整个 QEMU 进程 |
| 回归 | 独立双显卡窗口测试 PID 18588 通过原有 80 帧校验和 4 张截图核对，父子进程各校验 65,536 像素，无错误 |

### 本机复测

沿用第九节依赖，核验还需 NumPy、Pillow、FFmpeg 和 ffprobe。在仓库根目录运行。

```powershell
python -B scripts/vgpu3d/windows-wddm/run.py --desktop --prepare-only --test-import
python -B scripts/vgpu3d/windows-wddm/run.py --desktop
```

在实验机交互桌面运行一次 `E:\scene.cmd window`，等宿主打印采集关闭提示后正常关机。用启动器打印的目录替换下方证据目录即可核验。此次实测使用相同渲染器和采集控制器，通过无窗口 QMP 测试连接完成。另测了启动脚本的构建、标准输入输出 QMP 握手和截图，未单独完成 SDL 人工交互全流程。

```powershell
python -B scripts/vgpu3d/windows-wddm/verify-desktop.py temp/venus/windows-dwm-evidence
python -B scripts/vgpu3d/windows-wddm/verify-present.py temp/venus/windows-dwm-evidence/window-regression
```

本机证据包为 `temp/venus/windows-dwm-evidence.zip`。验证器可拒绝主屏不符、交换链资源错配、采样 PID 不符、截断码流和不匹配的屏幕截图。MP4 以 10 fps 封装后为 17.9 秒，仅作回放，实际采集时间和播放时长不同。

**限制**　早期开机时的直接 blob 扫描输出请求仍有无效资源警告，最终由已挂接的二维帧缓冲区提供控制台。DXVK 仍报告共享句柄元数据警告，SYSTEM 启动探针仍返回 -9。实验采用同步队列等待、固定尺寸、单屏和一次性采集，尚未验证多屏、动态分辨率、持续实时传输或日常工作台切换。

## 十一、Workbench 实时桌面

在本机打开 `out/QEMU-Workbench-Venus/Start-Venus.cmd`，选择 **Windows 11 - VirtIO GPU / Venus (Lab)** 后启动。实验配置库是 `vm/windows-venus-test/workbench-venus.json`，独立写入层为同目录的 `workbench-venus.qcow2`，首次启动自动创建。保留只读基础镜像 `wddm-standalone.qcow2`。此实验机使用测试签名驱动，默认隔离网络，仅用于可信来宾。关机后可从「常规与硬件」启用 NAT 或关闭 D3D11 共享纹理。原有 Workbench 和 Windows 联网机配置保持独立。

### 数据路径

1. `windowsVenus` 独立选择 Windows WHPX、`evq-wddm-lab.exe` 和唯一的 `virtio-vga,hostmem=4G,xres=1024,yres=768`。驱动需要 256 项控制队列。Linux Venus 仍走 KVM 和 DRM。只有开启纹理的实验会话才向子进程传入随机会话标识及 `evq-media.dll` 路径，启动时清除继承的实验录制变量。
2. 开机和回退画面走本机 RFB Raw。来宾 DWM 经 vgpu3d WDDM、VirtIO GPU、Venus 在宿主 Radeon 780M 上执行。宿主在 DWM 的图像回读命令处额外复制完整桌面到 Vulkan 导入的 D3D11 KMT 纹理，提交完成后由 D3D11 复制到带 keyed mutex 的命名 NT 共享纹理。来宾原有的二维显示回读仍然存在。
3. 每个会话的 8 字节共享内存保存纹理代号和最新帧号。Qt 轮询并通过互斥锁取得纹理，复制到本地 GPU 纹理，通过 DXGI 交换链显示。正常显示路径无需 Qt 读回像素。显示端落后时允许覆盖未取走的帧。预览不创建 H.264 文件，手动录制沿用原 Workbench 录制器。
4. 纹理接管后，原来的 RFB 请求可收完最后一个响应，随后停止请求像素。键盘和鼠标仍使用本机 VNC。连续两秒没有新纹理或纹理打开失败时回退到完整 RFB 画面，新帧到来后可再次接管。静止锁屏也可能触发回退。固定单屏 1024×768，尚未验证多显示器、动态尺寸、通用应用兼容性和长时间负载。

### 构建和复测

在本机仓库根目录执行。沿用前文的 QEMU 构建、固定版本依赖和独立镜像。将 `$renderer` 设为本轮构建输出目录。打包脚本更新实验程序文件，保留已有配置库与磁盘。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;$env:Path"
cmake --build temp/check-build
python -B scripts/vgpu3d/windows-wddm/run.py --desktop --prepare-only --test-import
$renderer = 'temp/wddm-ewi4ihp9'
& scripts/vgpu3d/windows-wddm/prepare-workbench.ps1 -RendererBuild $renderer
ctest --test-dir temp/check-build --output-on-failure
$env:EVQ_TEST_VENUS_LIBRARY = (Resolve-Path vm/windows-venus-test/workbench-venus.json).Path
$env:TEMP = $env:TMP = (Resolve-Path temp).Path
& temp/check-build/qemu-vm-console-tests.exe bootWindowsVenusDesktop -o temp/boot-venus.txt,txt
```

`bootWindowsVenusDesktop` 从隔离配置启动临时写入层，监测开机、DWM、QMP 暂停、回退、恢复和正常关机，无需登录。`desktopStopsRawRequests` 使用真实 D3D11 测试纹理和受控 RFB 服务检查取图请求、键盘、超时与恢复。动态比对测试 `compareWindowsVenusDesktop` 需要专用实验进程，分别向测试程序传入 `EVQ_TEST_VIEW_ID` 和 `EVQ_TEST_VIEW_PORT`，值为实验进程的 `EVQ_LAB_VIEW` 和本地 VNC TCP 端口。在已登录的实验桌面执行 `E:\scene.cmd window`，使运动窗口覆盖采样时段。该比对会额外连接一个 RFB 客户端并做像素读回。

### 实测记录

2026-12-17 的证据保存在 `temp/venus/windows-workbench-evidence/`。两轮动态对照使用单独的 QMP 实验启动流程和真实 Qt 控制台。完整启动回归另外使用 Workbench 的 VmSession 和 VmConsole。

| 检查 | 结果 |
| --- | --- |
| 来宾主屏与绘制 | 唯一主屏为 1AF4:1050，1024×768。两轮各完成 80 次 DXGI Present，退出码均为 0 |
| QEMU PID 3924 | DWM 上下文 7 在 AMD Radeon 780M 上完成 3240 次提交，两个 scene.exe 上下文各完成 87 次提交，均为 failed=0。共享纹理发布日志达到 1500 帧 |
| Qt 与独立 RFB 对照 | 两轮各约 15 秒，分别观察到 54、73 次画面变化，70、64 次采样全屏逐像素相同。两次重连均成功。异步采样计数不代表帧率或丢帧率 |
| 同期 Windows GPU Engine | PID 3924 两段 9 秒采样的 3D 峰值为 5.60%、3.22%。Workbench 启动回归 PID 30920 的 3D 峰值为 5.01% |
| 启动回归 | 先收到 RFB，再收到 DWM，暂停后回退，恢复后重新收到 DWM，正常关机。第一次在静止锁屏上等待新帧超时，改为在开机动画连续出帧时暂停后通过 |
| 自动化测试 | 9 组 CTest 通过，含配置、界面、RFB 请求抑制及超时恢复测试。实机测试另行显式运行 |

后续优先测量连续负载下的帧间隔与延迟，再处理同步队列等待和桌面尺寸变更。DXVK 共享句柄元数据警告和 SYSTEM 探针返回 -9 仍可复现。

## 十二、D3D11 纹理录制与分辨率切换

### 操作和实现

使用第十一节的部署流程，重新构建渲染器与 Qt，打包时将 `$renderer` 替换为本轮目录。本机这轮为 `temp/wddm-5k2_6o2z`。关闭实验版程序后再更新程序文件。启动入口和实验配置库沿用第十一节，正常预览不会生成录像。

- **录制**　点击「录制 H.264」后，Qt 把本地 D3D11 帧复制到编码进程创建的独立 NT 共享纹理。编码器使用另一把 keyed mutex，界面以零超时尝试写入。独立的 `evq-amf.exe` 用 D3D11 和 AMD AMF 完成 BGRA → NV12 → AVC，FFmpeg 只接收压缩数据并执行 `-c:v copy`。按 30 fps 输出，静止或更新不足时复用上一帧。尺寸需为偶数，当前上限为 3840×2160，实测仅覆盖下表两种分辨率。禁用纹理或没有配套编码程序时仍可走原有 FFmpeg 录制路径。直接编码期间如控制台回到 RFB，录制器可上传已有的 CPU 画面。完整虚拟显示链路仍保留来宾二维回读。
- **切换分辨率**　QEMU 把实际主屏尺寸用于筛选 DWM 输出。尺寸变更时等已记录的命令和 GPU 读取完成，重新导入 KMT 纹理。发布端关闭旧映射前写入零，Qt 据此重新打开映射。显示和鼠标坐标以当前纹理尺寸为准，RFB 解析仍使用服务器协商尺寸。录制期间改变分辨率会正常保存旧片段并停止。
- **提交与同步**　DWM 中包含桌面复制且没有来宾围栏的 `vkQueueSubmit2` 可使用宿主独立围栏。每次最多保留一个待完成提交。空闲时轮询，遇到下一条命令、资源操作或 VirtIO 围栏应答时保证完成顺序。其他提交仍可使用同步路径。D3D11 端每个 KMT 槽独立查询读取是否完成，忙时跳过，避免阻塞等待空槽。

### 2026-12-17 实机结果

| 检查 | 结果 |
| --- | --- |
| 实验来宾 | QEMU PID 26968，Radeon 780M。DWM 完成 5055 次提交，4 次窗口测试各完成 80 次 Present，返回值均为 0 |
| 围栏 | 共 2481 次，684 次检查时已完成，1797 次仍需等待。没有用这组计数推导帧率或延迟增益 |
| 最终打包程序录制 | 编码 PID 23084，64 次 GPU 纹理更新，0 次 RFB 上传。9.97 秒 MP4 全部 299 帧可解码，测试窗口移动边缘覆盖 16 个位置。输出帧包含重复帧 |
| 同期 GPU Engine | QEMU 的 3D 峰值为 2.891%，编码进程的 Video Codec 峰值为 2.933% |
| 切换与回归 | 来宾 1024×768 → 800×600 → 1024×768，Qt 识别并恢复。切换时保存的旧尺寸片段 156 帧。另一次 15 秒桌面对照观察到 77 次变化，60 次采样与 RFB 全图相同，重连通过 |

首轮尺寸变更时 Qt 未收到新画面。修复旧通知映射和 RFB 尺寸依赖后复测通过。其他跨越静止阶段的录制曾出现 RFB 上传，零上传只适用于表中动态测试区间。DXVK 共享句柄警告和非交互 SYSTEM 探针的 -9 仍在，多屏、任意分辨率及长时间负载未验证。

### 复测和证据

在专用测试连接上设置上一节的 `EVQ_TEST_VIEW_ID`、`EVQ_TEST_VIEW_PORT`。运行 `E:\scene.cmd window` 时，令动态阶段覆盖录制区间。分辨率测试运行后，在同一实验来宾中执行 `E:\resize.exe`，它仅针对 VirtIO 主屏临时切换到另一个可用模式，随后恢复。录制文件名需尚未存在。

```powershell
$env:EVQ_TEST_GPU_PORT = $env:EVQ_TEST_VIEW_PORT
$env:EVQ_TEST_AMF_FILE = "$PWD/temp/desktop.mp4"
$env:EVQ_TEST_AMF_MS = "10100"
& temp/check-build/qemu-vm-console-tests.exe recordLiveAmf -o temp/record.txt,txt
$env:EVQ_TEST_RESIZE_MP4 = "$PWD/temp/prior-size.mp4"
& temp/check-build/qemu-vm-console-tests.exe resizeWindowsVenusDesktop -o temp/resize.txt,txt
python -B scripts/vgpu3d/windows-wddm/verify-amf.py temp/venus/windows-venus-amf
```

最后一行核验本次存档的录像、测试输出、来宾绘制结果、渲染日志和同期两个 PID 的 GPU 采样。存档在 `temp/venus/windows-venus-amf.zip`。复测新录制时需同时更新目录内的 `desktop.mp4`、`record.txt`、`renderer.log`、`guest.log` 和 `gpu.csv`。

## 十三、多提交队列与桌面延迟

2026-12-17 在同一台 Radeon 780M 宿主上对照。两组分别使用独立写入层、WHPX、4 核、4096 MiB 内存和单个 1024×768 VirtIO 主屏。先跑旧版三轮，再跑新版三轮。旧版测试镜像沿用上一节的渲染器，光盘换成包含同一 `scene.cmd pace` 工作负载的版本。对应的 QEMU PID 为 17596 和 25664。每轮都有同一时段该进程的非零 3D 引擎数据。

| 指标 | 单围栏与定时轮询 | 多提交与事件通知 |
| --- | --- | --- |
| 来宾每秒 Present 次数，三轮 | 10.12、10.28、10.00 | 59.98、59.86、59.84 |
| Qt 每秒观测到的不同图案，三轮 | 8.17、7.36、8.07 | 53.43、56.84、56.92 |
| 图案变化间隔中位数 / P95 | 108.24 / 281.69 ms | 15.76 / 34.41 ms |
| 按键至对应纹理中位数 / P95 | 113.16 / 141.43 ms | 31.65 / 46.63 ms |

每轮来宾在 256×256 的 DXGI 窗口内画 360 帧，目标上限 60 Hz。Qt 采样完整桌面，校验四象限颜色和移动边缘，只统计可区分的图案变化。运动结束后，Qt 经原控制台依次发送 24 次 F8，来宾每次切换边缘位置，Qt 读到预期像素后才发下一次。每组 72 次响应使用同一宿主单调时钟，包含键鼠转发、来宾调度、渲染、传输及测试读回开销。计时终点是 Qt 读到纹理，物理屏幕扫描输出未测。图案重复或采样错过的画面不计入变化频率。

### 实现及边界

- DWM 同一设备和队列上、无来宾围栏的 `vkQueueSubmit2` 使用最多四个独立宿主围栏。按提交顺序回收，队满时只等最旧一项。纹理槽还需要通过 D3D11 读取完成检查。资源操作、跨队列、来宾围栏以及不能确认可重叠的命令保留同步。
- 780M 原生测试以宿主时间线信号量控制四项同时在途，三轮共 12 项按序完成。实机日志记录到最多三个在途提交，其中最多两帧包含桌面复制。统计范围包含非复制提交，不能直接对照上一节的等待总次数。本轮三段桌面合计仍有 5743 次显式等待。
- 发布计数后用 Windows 自动重置事件唤醒 Qt，定时器保留兼容和超时检查。重连静止桌面时，若当前代已发布过画面且前一个读者已归还互斥锁，可持锁读取最后完整帧。传统 EVQ2 继续只接受键 1。
- 实时预览缩减了热路径上逐条 Venus 指令的标准错误日志。对照测量采用重定向到日志文件的独立 QEMU 和实际 Qt 控制台。队列、日志和唤醒方式同时变化，没有分别测量各自的收益。结果限于此合成工作负载，不能据此推断其他程序或全屏游戏能达到 60 fps。

### 复测

按第十一节构建并使用 `--test-import` 检查原生围栏队列。本轮构建目录为 `temp/wddm-ca_vigqz`。在专用实验连接上设置 `EVQ_TEST_VIEW_ID` 和 `EVQ_TEST_VIEW_PORT`。来宾执行 `E:\scene.cmd pace`，同时在宿主运行下方第一条命令，保持来宾测试窗口获得焦点。每轮更换输出名并按 QEMU PID 采集 GPU Engine。测试程序在专用连接上自动发送 F8，不需要手动按键。

```powershell
& temp/check-build/qemu-vm-console-tests.exe measureWindowsVenusPacing -o temp/run1.txt,txt
python -B scripts/vgpu3d/windows-wddm/verify-pacing.py temp/venus/windows-venus-pacing
python -B scripts/vgpu3d/windows-wddm/verify-amf.py temp/venus/windows-venus-pacing/amf
```

后两条命令验证本机证据目录。每组的 `renderer.log` 和 `guest.log` 是渲染与串口日志节选，`run1` 到 `run3` 分别保留 Qt 时间戳文本和相应的 GPU Engine CSV。首次重连测试因静止画面等待超时，修正后重跑通过，15 秒观测到 97 次画面变化和 83 次独立 RFB 逐像素匹配。分辨率往返、录制切段、启动、暂停回退、恢复、关机均通过。AMF 录制单独复测，242 帧完整解码，覆盖 16 个边缘位置，77 次纹理更新，0 次 RFB 上传。
