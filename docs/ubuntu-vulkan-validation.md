# Ubuntu Vulkan 硬件加速验证

2026-11-26，在 Windows 11 26H2（26300.9974）上使用 WHPX 和 QEMU 11.1.50 启动 Ubuntu Server 26.04.1 LTS。Ubuntu 通过 Mesa GFXStream Vulkan ICD 把计算着色器提交到宿主 AMD Radeon 780M。客体回读了 262,144 个 `uint32_t` 结果，全部与 CPU 算出的期望值一致。同一 QEMU 进程的 Windows GPU Engine 采样记录了对应的 Compute 0 活动。

本机的 AMD 驱动版本为 `32.0.32029.2010`。客体内核为 `7.0.0-43-generic`，Mesa Ubuntu 包为 `26.0.8-1ubuntu0.3`。指定 GFXStream ICD 后，`vulkaninfo --summary` 枚举到 `Virtio-GPU GFXStream (AMD Radeon 780M Graphics)`，设备类型为集成 GPU，PCI 厂商和设备 ID 为 `1002:15bf`，Vulkan API 版本为 `1.4.357`。Ubuntu 的 `mesa-vulkan-drivers` 包提供这个 ICD。 [Ubuntu 包文件清单](https://packages.ubuntu.com/de/resolute/all/mesa-vulkan-drivers/filelist) [QEMU virtio-gpu 文档](https://www.qemu.org/docs/master/system/devices/virtio/virtio-gpu.html)

## 负载与宿主采样

| 客体路径 | 运行时间 | 调度次数 | 调度速率 | 宿主 Compute 0 |
|---|---:|---:|---:|---:|
| GFXStream → Radeon 780M | 35.002 s | 21,139 | 603.94 次/s | 平均 71.28%，峰值 74.41%，33 个有效样本 |
| Lavapipe → 客体 CPU | 25.001 s | 1,151 | 46.04 次/s | 24 个样本均为 0% |
| 三段空闲合计 | — | — | — | 39 个样本均为 0% |

两个路径使用同一个程序和 SPIR-V。每次 dispatch 运行 4,096 个工作组，每组 64 个 invocation，每个 invocation 执行 256 轮整数运算。程序等待 Vulkan fence 后读取最终 dispatch 的完整输出。此负载的 GFXStream 调度速率约为 Lavapipe 的 13.1 倍，速率受当次负载与本机配置影响。

Windows 每秒采集一次 `\GPU Engine(*)\Utilization Percentage`，保留 PID `7356` 的全部引擎行，再按宿主 UTC 记录的 SSH 起止时间切分阶段。统计时避开阶段开始后的 1.5 秒及结束前的 0.75 秒。客体日志同时保留客体 UTC、ICD 路径、设备信息和回读结果。 [Microsoft 对 WDDM GPU 引擎计量的说明](https://devblogs.microsoft.com/directx/gpus-in-the-task-manager/)

原始证据位于本机 `temp/ubuntu-vulkan/`，其中 [`capture-20261126-135243`](../temp/ubuntu-vulkan/capture-20261126-135243/) 包含 [GFXStream 客体日志](../temp/ubuntu-vulkan/capture-20261126-135243/gfxstream.log)、[Lavapipe 客体日志](../temp/ubuntu-vulkan/capture-20261126-135243/lavapipe.log)、[GPU Engine CSV](../temp/ubuntu-vulkan/capture-20261126-135243/gpu-engine.csv)、[宿主 UTC 时间线](../temp/ubuntu-vulkan/capture-20261126-135243/host-timeline.jsonl)和[分阶段统计](../temp/ubuntu-vulkan/capture-20261126-135243/phase-summary.json)。

## 本机镜像和配置

| 用途 | 本机路径或配置 |
|---|---|
| QEMU 和 qemu-img | `D:/code/qemu/build-windows-rutabaga/` 下同版本的两个 EXE，`11.1.50 (v11.1.0-2123-g3377670ee9-dirty)` |
| BIOS 目录 | `D:/code/qemu/pc-bios`，使用 SeaBIOS |
| 基础镜像，格式 qcow2 | `vm/ubuntu-vulkan/ubuntu-26.04-server-cloudimg-amd64.img` |
| 可写 overlay，虚拟容量 20 GiB | `vm/ubuntu-vulkan/ubuntu-26.04-vulkan.qcow2`，VirtIO 盘，从硬盘启动 |
| NoCloud seed 光盘 | `vm/ubuntu-vulkan/ubuntu-26.04-seed.iso` |
| 机器与资源 | `q35,accel=whpx`、`-cpu host`、4 vCPU、2560 MiB RAM |
| 加速设备 | `virtio-gpu-rutabaga-pci,gfxstream-vulkan=on,wsi=surfaceless,hostmem=512M` |
| SSH | VirtIO 网络，宿主回环端口 `127.0.0.1:22342` 转发到客体 `22` |
| 控制台 | 标准 VGA，QEMU VNC 绑定宿主 `127.0.0.1`，本次使用端口 `5930` |

基础镜像来自 Canonical 的 Ubuntu 26.04 LTS amd64 云镜像发布目录。启动前后均核对 SHA-256 为 `7b90593f5532b49b7e3fe3d2743f0d1f0d822e5b07cebcd8e00c0df8069ecab9`。客体正常关机后，`qemu-img info --backing-chain` 显示 overlay 与 backing image 的 `dirty-flag` 和 `corrupt` 均为 `false`。 [Ubuntu 云镜像发布目录](https://cloud-images.ubuntu.com/releases/resolute/release/) [cloud-init NoCloud 文档](https://docs.cloud-init.io/en/latest/reference/datasources/nocloud.html)

控制台复测加入 `-vga std -vnc 127.0.0.1:30,to=99 -device qemu-xhci -device usb-tablet`。网络使用 `-nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:22342-:22`，同时保留 `-display none` 与独立 rutabaga 设备。VNC 返回了 1280×800 的 Ubuntu `tty1` 登录画面，同一次启动通过 SSH 再次完成 GFXStream Vulkan 计算与逐项回读。 [VNC 控制台截图](../temp/ubuntu-vulkan/vnc-ubuntu.png) [双设备配置的 Vulkan 日志](../temp/ubuntu-vulkan/manager-topology-vulkan.log)

这个镜像是 Ubuntu Server，控制台提供文本终端，`ubuntu` 用户使用 SSH 密钥登录。硬件验证覆盖无窗口 Vulkan 计算和回读，桌面会话、窗口交换链及 Vulkan 应用画面呈现尚未验证。

## 工作台诊断页验收

2026-11-28 03:05 UTC，通过 Windows 原生界面在临时 overlay 启动同一 Ubuntu。启动前五项环境检查通过，启动后先导出 gfxstream 初始化记录，再点击 **验证 Vulkan**。6 秒内完成 5,255 次调度，262,144 个整数回读正确。5 个采样时刻均观测到 QEMU PID 36900 的 Compute 0 活动，该引擎的峰值为 74.61%。再次验证时暂停客体，界面将这次结果记录为中断，随后客体正常关机。 [原生界面截图](../temp/workbench-diagnostics-native/workbench-ubuntu-diagnostics.png) · [导出的完整报告](../temp/workbench-diagnostics-native/workbench-diagnostics.json) · [中断报告](../temp/workbench-diagnostics-native/workbench-interrupted.json)

## 登录与复测

从仓库根目录执行以下 PowerShell 命令。私钥和已核对的宿主公钥记录位于 Git 忽略的 VM 目录内，Windows ACL 仅授权当前用户。

```powershell
ssh.exe -o BatchMode=yes -o StrictHostKeyChecking=yes `
    -o UserKnownHostsFile=vm/ubuntu-vulkan/.ssh/known_hosts `
    -i vm/ubuntu-vulkan/.ssh/guest_ed25519 -p 22342 ubuntu@127.0.0.1
```

进入 Ubuntu 后运行以下命令。镜像中已保留编译好的工作负载和 SPIR-V。

```bash
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/gfxstream_vk_icd.json
vulkaninfo --summary
cd "$HOME"
./vk-readback vk-readback.spv 0
```

一次调度的期望结果是 `PASS words=262144 dispatches=1`，校验和为 `0001ff72978d7e24`。仓库保存了[回读程序](../guest/vulkan-probe/vk-readback.c)和[计算着色器](../guest/vulkan-probe/vk-readback.comp)。要准备另一个 Ubuntu 客体，请把这两个文件放入对应 SSH 用户的主目录，安装 `gcc`、`libvulkan-dev`、`glslang-tools`、`spirv-tools`、`vulkan-tools` 和提供 GFXStream ICD 的 `mesa-vulkan-drivers`，在该目录执行以下命令。工作台的 **诊断 → 验证 Vulkan** 会调用这个程序。

```bash
gcc -std=c17 -O2 -Wall -Wextra -Werror vk-readback.c -lvulkan -o vk-readback
glslangValidator -V vk-readback.comp -o vk-readback.spv
spirv-val vk-readback.spv
```

在 Windows 同时复测硬件、软件对照和按 PID 采样时，从仓库根目录运行以下命令。脚本通过 SSH 发起两个负载并记录各阶段的宿主 UTC 时间。

```powershell
$qemuProcessId = (Get-NetTCPConnection -State Listen -LocalAddress 127.0.0.1 `
    -LocalPort 22342).OwningProcess
python temp/ubuntu-vulkan/capture-run.py --qemu-pid $qemuProcessId
```
