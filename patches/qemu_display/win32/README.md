# Windows 本机控制台共享内存

## 启用与回退

在本机双击 `vm/windows-net/Workbench.cmd`，选择「Windows 11 LTSC - NAT」。原入口和兼容入口 `Workbench-Shared.cmd` 都打开 `out/QEMU-Workbench` 下的同一个程序，使用同一份默认虚拟机库。启动器、配套运行时和虚拟磁盘均为本机部署文件，不随 Git 分发。

1. 在虚拟机停止时，打开「设置 → 常规与硬件」。勾选「优先通过共享内存接收画面」并保存。LTSC 已默认勾选，其他两台虚拟机保留原配置。
2. 在「QEMU 与固件」中确认 QEMU 目录指向 `out/QEMU-Workbench/runtime`。切换到不支持 EVQ1 的 QEMU 时仍可使用 Raw。

## D3D11、H.264 和双向剪贴板

**本地显示**　在「设置 → 常规与硬件」勾选共享内存和 D3D11。控制台首帧后应标明「D3D11 共享纹理」。正常关机后取消 D3D11 选项可改用共享内存，再取消「优先通过共享内存接收画面」可切回 Raw。

**录制**　在控制台点「录制 H.264」，选择新的 MP4 或 .h264 文件，再点「停止录制」。视频不含音频。更换虚拟机、控制台断开或尺寸改变会结束本段录制。切换同一虚拟机的标签页不会停止录制。

**双向文本剪贴板**

1. 确认「设置 → 常规与硬件」中的 NAT 和「挂载双向文本剪贴板工具盘」已勾选，保存后启动。
2. 登录来宾 Windows，在「此电脑」打开 EVQTOOLS 光盘，运行 Clipboard.exe 并保持运行，可以最小化。工具无需安装，每次登录后需重新运行。
3. 在工作台控制台勾选「双向剪贴板」。在一端按 Ctrl+C，再到另一端按 Ctrl+V。仅同步新复制的非空纯文本，上限 16 KiB（UTF-8），不传文件、图片或富文本格式。
4. 取消勾选、离开控制台、切换虚拟机或关闭来宾工具均可停止同步。开启期间双方新复制的文本会覆盖另一端的剪贴板，包括可能含有隐私的内容。请仅在信任的来宾中启用。

## 实现和限制

- EVQ2 的 RFB 更新头和矩形头共 16 字节，另发 16 字节随机纹理 ID。QEMU 按连接创建 B8G8R8A8 共享纹理，首次上传整屏，之后通过 UpdateSubresource 上传变化矩形。键控互斥锁的 0 和 1 分别交给生产者和消费者。Qt 在同一适配器上只读打开纹理，复制至私有纹理，释放互斥锁，再通过 DXGI 显示。分辨率变化会重建纹理，协商或读写失败时尝试 EVQ1 或 Raw。重新连接可以重试。
- 录制使用 PATH 中的 FFmpeg 和 AMD h264_amf，不自动改用软件编码。按约 30 Hz 采样，编码器积压时跳过样本。画面改变时读回 GPU 纹理，经 BGRA 管道和 NV12 转换进入编码器。当前没有对外发布视频流。
- 剪贴板走 QEMU 用户模式网络的虚拟地址 10.0.2.100:48621，经 guestfwd 交给宿主 127.0.0.1 的临时端口。宿主校验连接另一端的 QEMU PID 后关闭监听。无需公网。工作台不记录文本。程序只应从工作台挂载的光盘在对应来宾中运行。

## 为什么仍能看到 TCP

原 Windows 配置启动标准 VGA，Qt 只请求 RFB Raw 像素。Ubuntu 上的图形资源共享和视频编码不会随来宾系统盘迁移。Windows 需要配套的 QEMU 发布器与 Qt 读端，两端通过 RFB 协商。旧配置默认关闭，开关对应 `windowsSharedConsole`。

```text
Windows 来宾 → 标准 VGA → QEMU 显示表面 → VNC 脏矩形检测
                                           ├─ D3D11 共享纹理 → Qt 私有纹理 → DXGI 显示
                                           ├─ Win32 共享映射 → Qt QImage → 绘制
                                           └─ 回环 RFB/TCP ⇄ Qt 更新请求、通知、键鼠、尺寸
工作台 ⇄ 回环 QMP/TCP ⇄ QEMU 电源控制和端口发现
来宾网卡 ⇄ NAT ⇄ 外网
```

共享范围是同一 Windows 会话内的 QEMU 与 Qt。来宾到 QEMU 的显示设备和差分检测没有变化。EVQ1 共享传输仍需 QEMU 写入和 Qt 读出两次 CPU 像素复制。QMP、RFB 和来宾联网相互独立。

## EVQ1 传输协议

- Qt 在 SetEncodings 中优先请求私有编码 EVQ1（`0x45565131`），同时允许 Raw。仅在像素格式匹配时使用 EVQ1。每条共享连接按需创建独立的 `Local\EVQ1-<32 位小写十六进制 ID>` 映射，容量 33 MiB，连接结束后释放。
- 映射按小端存储。前两个 uint32 分别为序号和矩形数。每个矩形含四个 uint16，依次为 x、y、宽、高，随后是紧密排列的 BGRX 像素，每像素 4 字节。QEMU 写入期间序号为奇数，发布时递增为偶数。
- 每批共享更新走一次 RFB 帧缓冲更新响应，4 字节消息头、12 字节矩形头和 24 字节通知。通知含 16 字节 ID、4 字节序号和 4 字节有效长度，整数用网络字节序。Qt 只读映射，校验长度、矩形范围以及读前读后序号，完成复制后才请求下一次更新。
- 旧服务端只返回 Raw。无法创建映射或更新超过容量时，配套 QEMU 可对该批使用 Raw。Qt 遇到失效映射、序号冲突或数据越界时停用该连接的共享读取，重新请求完整 Raw 帧。

## 构建

在仓库根目录运行。构建脚本复用本机外部 QEMU 11.1.50（基于 `3377670ee9`，工作树有本地修改）的 UCRT64 Ninja 构建、编译数据库和目标文件。需先完成原 QEMU 构建，保证其与源码一致。脚本核对三个 VNC 文件的 SHA-256，仅在新目录暂存并重新编译两个单元，再链接独立程序。输出目录必须尚不存在。没有改写外部源树、原运行时或仓库子模块。

```powershell
$python = (Get-Command python.exe).Source
$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;$env:Path"
& $python patches/qemu_display/win32/build.py D:/code/qemu D:/code/qemu/build-windows-rutabaga temp/qemu-shm-new
cmake -S . -B temp/check-build -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build temp/check-build --parallel 4
cmake --build temp/check-build --target workbench-clipboard
# 所选 Python 需已安装 pycdlib。将工具盘放入配套 QEMU 目录。
& $python guest/clipboard/make_iso.py temp/check-build/Clipboard.exe temp/qemu-shm-new/EVQTOOLS.iso
ctest --test-dir temp/check-build --output-on-failure
```

从 `temp/check-build` 启动新版工作台，将虚拟机的 QEMU 目录设为新输出目录，固件目录设为 `D:/code/qemu/pc-bios`，勾选共享选项。已有部署的 QEMU 目录为 `out/QEMU-Workbench/runtime`。

## 复测与实测结果

独立测试只挂载中文 Windows 11 LTSC 安装 ISO，不挂系统盘，不启用网卡。用一个 PowerShell 窗口运行以下命令，按需调整路径。若出现从光盘引导提示，在测试控制台按键确认。

```powershell
& .\out\QEMU-Workbench\runtime\qemu-system-x86_64.exe -name EVQ-SHM-TEST -machine q35 -accel whpx -cpu host -m 2304 -smp 2 -vga std -display none -device qemu-xhci -device usb-tablet -L D:/code/qemu/pc-bios -nic none -cdrom vm/windows-net/Win11-LTSC-zh-cn.iso -boot order=d -vnc 127.0.0.1:74 -monitor stdio
```

等 WinPE 语言选择页静止后，在另一个窗口运行。省略 `--winpe-tabs` 只比较静态画面。加上该参数会校验测试机名称、检查两个共享连接的映射隔离并向测试机发送四次 Tab。结束后在第一个窗口的监视器中输入 `quit`。

```powershell
python patches/qemu_display/win32/compare.py 5974 --winpe-tabs
$env:EVQ_TEST_STATIC_VNC_PORT = '5974'
try {
    ctest --test-dir temp/check-build --output-on-failure
} finally {
    Remove-Item Env:EVQ_TEST_STATIC_VNC_PORT
}
```

1024×768、32 位像素的一轮实测如下。字节数只统计 RFB 帧缓冲更新响应，不含请求、其他控制消息及 TCP/IP 头。增量大小会随焦点位置和更新时机变化。

| 更新 | Raw 响应字节 | EVQ1 响应字节 | 映射中的像素字节 | 重建全屏 SHA-256 |
| --- | ---: | ---: | ---: | --- |
| 首屏 | 3,145,744 | 40 | 3,145,728 | 相同 |
| Tab 1 | 4,204 | 40 | 4,032 | 相同 |
| Tab 2 | 5,792 | 40 | 5,440 | 相同 |
| Tab 3 | 3,560 | 40 | 3,328 | 相同 |
| Tab 4 | 4,060 | 40 | 3,648 | 相同 |

9 组 CTest 通过，其中控制台测试 14 项通过、0 跳过，含真实 QEMU 的 Qt 绘制对比和重连。另用原 QEMU 的无盘暂停实例验证，声明 EVQ1 和 Raw 的客户端收到 640×480 Raw 首屏。独立 WHPX 实验中出现过 `failed to get xsave state: No error` 提示，未阻止上述测试，原因未确认。整合到主入口后，已在原工作台确认 LTSC 的共享内存与 NAT 均勾选。通过配置库指定的运行时再次启动无盘实例，640×480 的 Raw 与 EVQ1 首屏分别为 1,228,816 和 40 字节，哈希一致，9 组测试再次通过。未启动 LTSC 系统盘复测，也未测量帧率、延迟、CPU 或 GPU 收益。

## GPU 与剪贴板复测

Windows 11 中文 WinPE 独立实例使用标准 VGA。D3D11 读回像素与 Raw 首屏、按 Tab 后的局部变化和重连结果一致。Radeon 780M 的一次 MP4 录制为 1024×768、8.5 秒、250 帧，ffprobe 报告 h264_amf。录制期间 FFmpeg PID 21300 对应的 Video Codec 0 引擎单次采样为 6%。MP4 和裸码流均能经 FFmpeg 解码。该数据不代表播放帧率或整体 CPU/GPU 收益。

以下为可选测试。前两项使用独立的静态 EVQ2 实例，若设 EVQ_TEST_WINPE_TABS 则会向该实例发送 Tab。AMF 输出文件必须尚不存在。最后一项通过 VmSession 自行创建临时空磁盘启动 WinPE，运行真实来宾工具，在记事本粘贴并复制「Workbench 中文 123」，验证工作台收回相同文本，无需改动宿主系统剪贴板。该测试依赖本机中文镜像、WHPX、E 盘工具光盘和足够的引导等待时间。

```powershell
$env:EVQ_TEST_GPU_PORT = '5974'
$env:EVQ_TEST_AMF_FILE = "$PWD/temp/sample-amf.mp4"
& ./temp/check-build/qemu-vm-console-tests.exe compareLiveGpuConsole recordLiveAmf
$env:EVQ_TEST_RUNTIME = "$PWD/out/QEMU-Workbench/runtime"
$env:EVQ_TEST_FIRMWARE = 'D:/code/qemu/pc-bios'
$env:EVQ_TEST_WINPE_ISO = "$PWD/vm/windows-net/Win11-LTSC-zh-cn.iso"
& ./temp/check-build/qemu-vm-console-tests.exe isolatedWinPeClipboard
```
