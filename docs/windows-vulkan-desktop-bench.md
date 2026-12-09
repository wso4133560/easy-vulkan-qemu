# Windows Vulkan 桌面回传测量

## 实测结果

Windows 回传已在 vkQuake 的原窗口显示 640×480 和 1920×1080 的真实关卡。用同一 RFB 观察器读序号时，easy 在 640×480 观察到 227/240 帧，Venus 为 240/240，输入到像素的 P95 分别为 602 和 481 ms。1080p 时，easy 收到 221/240 帧、6.94 FPS，Venus 收到 240/240 帧、4.73 FPS，其源提交也更慢。

测试使用 GeForce RTX 3080、4 vCPU、8 GiB Windows 来宾。easy 使用组合版本 release6。DLL 的 SHA-256 为 `047d6dee2f86ed2aaca88ad0da15ffb14c07741051f4e99731d9068ab5fbb1ef`，Linux renderer 为 `11a5f175edf600937849c89f929dbd7ea50df0baa4fee60633df24a3ba32be63`。easy 与 Venus 的标签探针使用相同的 Win64 可执行文件，各自的 Windows 桌面均为 1920×1080。Venus 加载该产品 WDDM 显示设备在 DriverStore 中注册的 `virtio_icd.json`。各行是一次完整运行，原始事件与每次响应保存在证据包。

### 实际游戏

vkQuake 1.32.3 的 demo1 每轮完成 969 帧。每轮的 Vulkan layer 独立保存第 101–900 次 present 间隔，证实交换链像素尺寸正确且期间成功呈现。下表 FPS 来自游戏，间隔 P95 来自应用 present。取证时有周期性截图，实际可见帧和输入延迟另用下面的帧序号实验测量。

| easy 输出 | 游戏分辨率 | 游戏 FPS | 应用 present 间隔 P95 ms | 原 HWND 十进制 |
|---|---|---:|---:|---:|
| 宿主 Weston | 640×480 | 99.6 | 13.03 | 917592 |
| Windows 回传 | 640×480 | 131.7 | 9.87 | 459218 |
| 宿主 Weston | 1920×1080 | 80.2 | 15.74 | 720932 |
| Windows 回传 | 1920×1080 | 79.5 | 16.26 | 524462 |

关闭回传时，Windows 扫描输出中的游戏客户区为黑色，Weston 显示关卡。开启回传时，QMP 截图在 Windows 原游戏窗口中显示关卡、武器和 HUD。640×480 窗口标题栏与 Windows 桌面同时可见，1080p 无边框客户区覆盖整台显示器。两种分辨率下的 HWND 检查均将客户区中心定位到游戏所报告的句柄。[640×480 Windows 窗口](../temp/desktop-meter/evidence/Windows-640x480.png) · [1920×1080 Windows 扫描输出](../temp/desktop-meter/evidence/Windows-1920x1080.png) · [宿主模式下的 Windows 窗口](../temp/desktop-meter/evidence/Windows-host-only.png) · [宿主游戏画面](../temp/desktop-meter/evidence/Weston-640x480.png)

### 逐帧录制与 fence 同步的探针

| 输出端和观察位置 | 交换链 | 源 FPS | 首见 ID | 未见 ID | 首见 FPS | 可见间隔 P95 ms | 输入响应 | 输入到像素 P95 ms | 观察间隔 P95 ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| easy 宿主 X11 | 640×480 | 8.68 | 240/240 | 0 | 8.68 | 182.8 | 12/12 | 267.6 | 1.3 |
| easy 宿主 X11 | 1920×1080 | 8.45 | 240/240 | 0 | 8.45 | 183.3 | 12/12 | 283.1 | 1.3 |
| easy Windows 屏幕 DC | 640×480 | 6.13 | 230/240 | 10 | 5.90 | 275.5 | 12/12 | 470.1 | 268.2 |
| easy Windows 屏幕 DC | 1920×1080 | 6.10 | 231/240 | 9 | 5.89 | 270.6 | 12/12 | 511.4 | 241.2 |
| Venus Windows 屏幕 DC | 640×480 | 4.45 | 228/240 | 12 | 4.23 | 363.7 | 12/12 | 572.6 | 296.6 |
| Venus Windows 屏幕 DC | 1920×1080 | 3.98 | 228/240 | 12 | 3.79 | 424.6 | 12/12 | 658.7 | 381.4 |

X11 在 640×480 和 1080p 分别短暂重现已见旧序号 84 和 40 次。表中每个 ID 只计首次出现。所有后退事件均有原始时间戳。Windows 屏幕 DC 的 GetPixel 会拉长采样间隔，尤其在 1080p 屏幕上。观察结果与采样器共同工作时的源 FPS 同列。输入只在注入时已见序号之后的帧上确认，需与源帧颜色校验一致。

### 通过同一 QEMU 控制台比较 Windows 输出

关闭 Windows GetPixel 线程，从 Linux 用同一 RFB 3.8 程序在屏幕 (32,32) 读取像素并注入 F8。观察器在 Linux 上使用同一单调时钟记录注入和收帧事件。应用在开始、中间和末帧核对 WindowFromPoint 命中原 HWND。下表给出实际观测到的控制台性能，包含 QEMU 更新调度、像素读回和 VNC 传输。

| 输出端和观察位置 | 交换链 | 源 FPS | 首见 ID | 未见 ID | 首见 FPS | 可见间隔 P95 ms | 输入响应 | 输入到像素 P95 ms | 观察间隔 P95 ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| easy QEMU RFB | 640×480 | 8.23 | 227/240 | 13 | 7.79 | 270.8 | 12/12 | 601.5 | 135.5 |
| Venus QEMU RFB | 640×480 | 7.85 | 240/240 | 0 | 7.85 | 188.8 | 12/12 | 480.9 | 52.5 |
| easy QEMU RFB | 1920×1080 | 7.38 | 221/240 | 19 | 6.94 | 274.5 | 12/12 | 591.9 | 153.2 |
| Venus QEMU RFB | 1920×1080 | 4.73 | 240/240 | 0 | 4.73 | 308.4 | 12/12 | 686.9 | 89.1 |

客户端请求 1×1 ROI。QEMU 可以返回更大的变更区域，原始 RFB 更新次数与传输像素字节数记录在 observer.log。采样间隔随来宾负载和脏区域变化。未见 ID 是主机观察器漏掉的源序号，其中可能包含来宾显示丢帧和 VNC 合并。本实验无法逐个归因。较慢的逐帧探针限制了能测试的源 FPS。

### 预录制探针对照

补充轮次预先录好每个图像索引和可能输入状态所需的清屏命令，使用一次性 acquire 信号量提交，应用目标上限为 120 FPS。两端仍使用同一份测试程序和 RFB 观察器，各跑一个 640×480 窗口。两次补充运行时，宿主另有标准 VGA 来宾执行 Windows Update。两条路径的源 FPS 均远低于 120 FPS，因此这些样本只验证了另一种提交方式下的可见结果。

| 输出端和观察位置 | 交换链 | 源 FPS | 首见 ID | 未见 ID | 首见 FPS | 可见间隔 P95 ms | 输入响应 | 输入到像素 P95 ms | 观察间隔 P95 ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| easy QEMU RFB | 640×480 | 8.84 | 225/240 | 15 | 8.28 | 255.7 | 12/12 | 572.0 | 134.5 |
| Venus QEMU RFB | 640×480 | 6.67 | 240/240 | 0 | 6.67 | 222.3 | 12/12 | 511.6 | 55.5 |

### RFB 实际传输量

| 控制台 | 交换链 | 更新数 | 原始像素字节 |
|---|---|---:|---:|
| easy | 640×480 | 609 | 317,235,584 |
| Venus | 640×480 | 1,901 | 375,945,664 |
| easy | 1920×1080 | 594 | 1,871,812,032 |
| Venus | 1920×1080 | 2,035 | 2,077,417,664 |

[下载原始证据与复测二进制](../temp/desktop-meter/evidence/desktop-evidence.zip)

同一套 ICD 和 renderer 支持宿主 Weston 输出以及 Windows 桌面回传。测试在独立 Windows 虚拟机中使用 32 MiB 主 IVSHMEM BAR 和原有的 8 MiB DMA-BUF BAR。宿主通过 QMP 从运行中的验证虚拟机生成独立、崩溃一致的 qcow2 完整备份，另建 overlay 承接测试写入。测量虚拟机使用各自的 QMP、串口、OVMF 变量、TPM 状态和共享内存文件。

独立磁盘的逻辑容量为 80 GiB。为让 Windows 基本显示驱动提供完整的 1080p 模式，启动脚本向标准 VGA 提供 1920×1080 EDID，并在私有 VARS 中设置 OVMF 的首选 GOP 分辨率。离线比较确认，原来的 58 个 UEFI 变量保持相同，仅增加 PlatformConfig。首次进入系统后 Windows 仍选用 1280×800，调用 ChangeDisplaySettings 切换成功，Win32_VideoController 和 QMP screendump 均报告 1920×1080。两个 IVSHMEM 设备的即插即用状态均为 OK。[OVMF 平台设置结构](https://github.com/tianocore/edk2/blob/edk2-stable202202/OvmfPkg/PlatformDxe/PlatformConfig.h)

## 指标和图像

- 专用 Win32 Vulkan 程序在自建的顶层 HWND 上创建 surface，每次成功 present 一个 1 至 240 的唯一序号。整个画面颜色同时编码该序号、校验值和 F8 按键奇偶状态。源端仅统计成功的 Vulkan present。基础探针请求 FIFO present 模式，逐帧复用单一命令缓冲区并等待提交 fence。easy renderer 的实测日志记录了将该请求替换为 MAILBOX。vkQuake 使用自身的渲染和同步。
- 宿主路径以 X11 根窗口上 Weston 输出所占区域的一个像素为采样点。XTest 向该 Weston 窗口发 F8，按键经 renderer 和 ICD 传入原 HWND。输入和取样都使用 Linux 单调时钟。
- 回传路径在 Windows 使用屏幕 DC 的 GetPixel，并用 WindowFromPoint 校验该处所属窗口确实是创建 surface 的 HWND。SendInput 从 Windows 输入队列注入 F8，应用收到 WM_KEYDOWN 才改变下一帧的编码。注入与首次观测到对应响应都使用同一 Windows QPC 时钟。
- 不重复可见 FPS 为（可见序号数 − 1）除以首末观测间隔。未观测帧数为 240 减去通过颜色和源日志双重校验的可见序号数，包含输出端跳帧及采样可能漏掉的帧。相邻不重复可见帧的时间间隔采用最近秩 P95。输入延迟从注入开始到首次读到预期颜色，包含软件显示和采样耗时，没有测量显示器发光时间。每组最多 12 次按键，每次收到像素响应后才允许下一次。12 次全部响应时，最近秩 P95 就是最慢的那一次。
- 另外运行 vkQuake 自带的 969 帧 demo1。QMP screendump 抓取该 Windows 虚拟机的 VGA 扫描输出，X11 抓图独立记录宿主 Weston 窗口。来宾日志记录游戏进程 PID、标题、原 HWND、客户区大小、屏幕坐标，以及客户区中心所属窗口。序号探针与游戏分别运行，避免给游戏添加帧标记或采样钩子。

## 复测

测量程序在 Linux 侧需要 MinGW-w64、Vulkan 头文件、X11/XTest、Python、ImageMagick、genisoimage 和 virt-fw-vars（virt-firmware）。下列命令用于拥有既有 VM 夹具与私有 GPU renderer 的验证主机。用实际候选制品替换 DLL 和 SERVER。CASE 必须为新目录名，避免覆盖原始证据。

```bash
scripts=scripts/bench-desktop-return
state="$PWD/vm/windows-test/dm32-retest"
out="$PWD/temp/desktop-meter/runs"
bash "$scripts/build.sh" temp/desktop-meter/build
bash "$scripts/boot-copy.sh" "$state"
python3 "$scripts/qmp_client.py" "$state/control.sock" login vm/windows-test/login-password
python3 "$scripts/run_case.py" "$state" "$out" CASE desktop probe 640 480 --dll "$DLL" --server "$SERVER"
bash "$scripts/stop-copy.sh" "$state"
```

用 host 和 desktop 选择输出路径，用 probe 和 quake 选择帧序号探针及真实游戏。分辨率以客户区像素表示。运行器保存来宾原始串口、renderer 与 Weston 日志、独立采样日志、保留每个遗漏序号和每次按键响应延迟的 results.json，游戏另存两路 PNG。Venus 模式使用同一 probe.exe 与相同 GDI/QPC 采样方法，run_venus.py 按即插即用设备选取来宾注册的 VulkanDriverName，运行后恢复原介质。

基于同一 QEMU 控制台做 Windows 端对照时，使用各自的私有 QMP 和 VNC 端点。以下命令放在关机之前执行。选用其他客户区大小时，两端使用相同的宽、高。补充预录制探针对这两条命令同时加 --fast。

```bash
python3 "$scripts/run_case.py" "$state" "$out" NEW_EASY_RFB desktop probe 640 480 --dll "$DLL" --server "$SERVER" --rfb
venus=temp/vgpu3d-hxD21l/api-vm-f840Ep
python3 "$scripts/run_venus.py" "$venus" "$out" NEW_VENUS_RFB 640 480 --local-endpoints --serial p2.serial --rfb
```

本次标准探针 SHA-256 为 `666a3ec2c26c9ccccac41d323f8c25e194167a78622c1219462b39fe383f65f2`，预录制版为 `6155203df8f0fb70cca6798247e15293c1c2eea57bc4db63c6dae794baab3ce0`。
