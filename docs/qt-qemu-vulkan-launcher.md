# QEMU Workbench

在 Windows 或 Linux 上新建、导入和运行本地 QEMU 虚拟机。左侧虚拟机库可切换实例，右侧提供概览、内嵌控制台、日志和诊断。每台虚拟机有独立的 QEMU、QMP 和显示会话。控制台的 RFB 与电源操作使用本机回环连接。

Ubuntu 宿主也可运行 [Web 工作台](web-workbench.md)，在浏览器中管理电源、查看日志和使用 noVNC 控制台。

Windows 宿主可在「常规与硬件」启用 D3D11 共享纹理、共享内存和剪贴板工具盘。控制台支持 AMD AMF H.264 录制。双向文本同步需启用 NAT，在来宾的 EVQTOOLS 光盘运行 `Clipboard.exe` 后手动勾选「双向剪贴板」。旧配置默认关闭。详见[本机显示、录制和剪贴板的操作与实测](../patches/qemu_display/win32/README.md)。

Windows Venus 实验版包含 `evq-amf.exe`。使用配套运行时打开控制台，点击「录制 H.264」并选择新的 MP4 或 H.264 文件。录制按钮显示「停止录制 · D3D11 / AMF」时，独立进程负责硬件编码，仍需在 PATH 中提供 FFmpeg 封装码流。画面切换到 RFB 期间会上传收到的像素。改变来宾分辨率会保存并结束当前片段，按新尺寸继续时需重新点击录制。详见[录制与变更分辨率实测](windows-virtio-gpu-research.md#十二d3d11-纹理录制与分辨率切换)。

本机的 Windows Venus 实验版从 `out/QEMU-Workbench-Venus/Start-Venus.cmd` 启动，使用单独配置库和写入层。选择 **Windows 11 - VirtIO GPU / Venus (Lab)** 并点击 **启动**。图形设备选项在「常规与硬件」下，名称为「VirtIO GPU · Windows Venus / vgpu3d（实验）」。需要配套实验运行时和已安装 vgpu3d WDDM 的可信测试镜像。DWM 开始提交后，控制台显示「DWM 桌面 · D3D11 共享纹理 · VNC 输入」。实验机默认关闭 NAT，可在关机时勾选「启用用户模式网络（NAT）」。部署和验证详见 [Windows 图形后端研究](windows-virtio-gpu-research.md#十一workbench-实时桌面)。

## 在 Linux 上运行 Windows 3D 桌面

Windows 应用需要系统显示驱动时，在虚拟机设置中选择 **vgpu3d · Venus / Windows WDDM**。在 **Venus 与 UEFI** 页选择宿主的 DRM 渲染节点、只读 OVMF CODE 及该虚拟机专用的可写 VARS。默认启用 Venus 单卡，适用于已有 vgpu3d 驱动的 Windows 系统盘。

首次安装 Windows 或 vgpu3d 驱动时，可在 **Venus 与 UEFI → 首次安装** 中勾选 **启用标准 VGA 作为安装显示器**。该模式使用单标准 VGA、原系统盘及同一份 OVMF VARS。用工作台控制台进入 Windows，在专用测试虚拟机中确认 Secure Boot 已关闭，然后运行驱动光盘里的 `Stage.cmd` 预置驱动。如果脚本提示启用测试签名后重启，请保持安装显示选项，重启并再次运行 `Stage.cmd`，直到它确认驱动已加入 DriverStore。

在 Windows 内关机并等待工作台显示已停止。打开设置，取消勾选安装显示，保存并启动。此时图形设备切为 Venus 单卡。在 Windows 中运行光盘上的 `Install.cmd` 完成安装，按提示重启并验证 WDDM。安装显示选项会跨重启保存，切换设备需要关机后修改。

宿主 QEMU、渲染服务和 GPU 检查、驱动介质校验以及命令行启动示例见 [vgpu3d 后端](vgpu3d-backend.md)。选择游戏直显或系统桌面时可参考 [Windows 后端对照](windows-graphics-comparison.md)。

Linux 构建使用 Qt 6.4 或更新版本的 Widgets、Network 和 Test，以及 CMake 和 C++17 编译器。

```sh
cmake -S . -B temp/linux-workbench -DCMAKE_BUILD_TYPE=Release
cmake --build temp/linux-workbench --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir temp/linux-workbench --output-on-failure
cmake --install temp/linux-workbench --prefix "$PWD/temp/workbench-install"
```

## 启动已配置的 Ubuntu

运行 `out/QEMU-Workbench/qemu-vulkan-launcher.exe`，选择 **Ubuntu 26.04 · Vulkan** 并点击 **启动**。控制台显示 Ubuntu Server 的文本登录画面。SSH 登录和 Vulkan 复测命令见 [Ubuntu 验证记录](ubuntu-vulkan-validation.md)。

在新配置库中，可通过 **文件 → 导入配置文件** 选择 `vm/ubuntu-vulkan/workbench-library.json`。也可以运行以下命令，程序导入完成后退出。已有同一磁盘的配置继续使用原设置。

```powershell
.\out\QEMU-Workbench\qemu-vulkan-launcher.exe --import-library vm/ubuntu-vulkan/workbench-library.json
```

配置库默认存放在本机用户应用配置目录，窗口底部的提示可查看路径。可设置 `EASY_VULKAN_QEMU_PROFILE_STORE` 使用项目之外的自定义库文件。配置保存使用原子替换。

## Windows 构建

需要 Qt 6 Widgets、Qt 6 Network、Qt 6 Test、CMake 和 Ninja。以下使用 MSYS2 UCRT64 的 Qt 环境。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;$env:Path"
cmake -S . -B temp/workbench-build -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64
cmake --build temp/workbench-build
ctest --test-dir temp/workbench-build --output-on-failure
```

构建生成 `temp/workbench-build/qemu-vulkan-launcher.exe`。本机定制 QEMU 所需的共享 DLL 随 MSYS2 UCRT64 环境提供。

发布构建可用 `cmake --install temp/workbench-release --prefix out/QEMU-Workbench` 更新程序和 `guest/vulkan-probe/` 下的客体测试源码。使用全新发布目录时还需部署 Qt 运行库和插件。后续首次安装、磁盘恢复和硬件覆盖的验收顺序见[功能实施路线图](workbench-product-roadmap.md)。

## 本机 QEMU 运行时

本机选用 `D:/code/qemu/build-windows-rutabaga/` 中的 QEMU 11.1.50，运行时目录内包含 `qemu-system-x86_64.exe` 和 `qemu-img.exe`。本机固件目录为 `D:/code/qemu/pc-bios`。安装脚本也从 QEMU 可执行文件的同目录运行 `qemu-img.exe`。

现有 Windows 盘使用 Q35、WHPX、SeaBIOS、IDE 磁盘和标准 VGA。Ubuntu Vulkan 配置使用 VirtIO 磁盘和 rutabaga 加速设备，同时保留标准 VGA 供内嵌控制台显示。

## 管理虚拟机

- **新建或导入**　从安装 ISO 新建 qcow2，或导入已有 qcow2 作为可写盘或只读基础盘。有基础盘时，运行时写入落在对应 overlay。
- **设置**　可配置 CPU、内存、磁盘接口、安装光盘、NoCloud 光盘、网络、固件目录和 Vulkan 设备。SSH 转发仅限宿主回环。可选高级参数每行一个。
- **启动和电源**　QMP 可用后，工具栏提供暂停、恢复、重置和正常关机。重置及强制停止有独立确认。
- **控制台和日志**　点击客户机画面可发送键鼠操作。日志包括启动参数、进程退出码及 QMP 状态，可筛选、复制和导出。
- **复制或移除**　复制设置会分配独立的磁盘路径。移除仅移除库中的记录，镜像由用户管理。

## 执行证据和复测

1. 选择虚拟机，进入 **诊断 → 检查运行环境**。关机状态下也可以核对磁盘配置、两个 QEMU 工具的版本、所选 CPU 加速器和 Vulkan 设备支持。每个检查项给出结果和处理提示。
2. 启动已配置的 **Ubuntu 26.04 · Vulkan**，回到 **诊断 → 验证 Vulkan**。工作台通过本机 SSH 转发运行约六秒的计算着色器，并在调度开始后采集同一 QEMU PID 的 Windows GPU Engine。客户机逐项回读通过，且在至少两个采样时刻测到该 PID 的 Compute 引擎活动，界面才会显示硬件执行已验证。两侧结果可独立查看。暂停或关闭正在验证的虚拟机会中断本次验证。
3. 点击 **导出诊断报告**，保存当前虚拟机的 JSON。报告包含检查结果、QEMU PID、客体设备、回读数量、校验和，以及带 UTC 时间和完整引擎实例名的采样。每个百分数对应一个引擎实例。切换虚拟机后可以回来查看之前的结果，退出工作台前请导出需要保留的报告。

已有 Ubuntu 配置可使用虚拟磁盘或基础镜像旁的 `.ssh/guest_ed25519` 和 `.ssh/known_hosts`。其他来宾可在虚拟机设置中指定登录用户、私钥文件和已核对的主机公钥记录。需要开启网络及本机 SSH 端口转发，并在客户机预置同一回读程序。构建方法和首轮硬件、软件对照见 [Ubuntu Vulkan 验证记录](ubuntu-vulkan-validation.md)。

运行以下命令包括双实例 QMP 测试和真实 Ubuntu 管理器测试。Ubuntu 测试在临时盘上运行，从诊断页触发环境检查、Vulkan 回读和 JSON 导出，并操作暂停、恢复和正常关机。

```powershell
$env:TEMP = (Resolve-Path temp).Path
$env:TMP = $env:TEMP
$env:EASY_VULKAN_QEMU_TEST_REAL = '1'
$env:EASY_VULKAN_QEMU_TEST_UBUNTU_PROFILE = (Resolve-Path vm/ubuntu-vulkan/workbench-library.json).Path
$env:EASY_VULKAN_QEMU_TEST_EVIDENCE = Join-Path $env:TEMP 'workbench-validation'
ctest --test-dir temp/workbench-build --output-on-failure
```
