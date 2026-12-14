# 在 Linux 宿主上运行 Windows 11 的 Venus/WDDM 后端

Windows 11 x64 来宾使用 vgpu3d 的 WDDM 显示驱动。Vulkan 命令经过 Mesa Venus、QEMU 的 `virtio-vga-gl` 和宿主 `virgl_render_server` 到达 GPU。Direct3D、OpenGL、OpenCL 使用上游驱动包提供的用户态组件。不同 API、位数和具体应用需要分别验证。[上游项目与组件许可](https://github.com/fastchain/vgpu3d/tree/24abf2cee71fa129d88e71e4e6283c3de156db88)

## 准备 Linux 宿主

使用 x86_64 Linux、KVM 和硬件 Vulkan 驱动。QEMU 至少需要 9.2，安装与该版本匹配的 OpenGL 设备模块、EGL headless 显示模块及启用 Venus 的 virglrenderer。Ubuntu 26.04 的软件包示例如下，宿主显卡驱动按实际硬件安装。测试帐号需要对 `/dev/kvm` 和选定的 DRM render node 具有读写权限。[Ubuntu OpenGL 模块](https://packages.ubuntu.com/resolute/qemu-system-modules-opengl) · [上游宿主要求](https://github.com/fastchain/vgpu3d/blob/24abf2cee71fa129d88e71e4e6283c3de156db88/docs/SETUP.md)

```bash
sudo apt install qemu-system-x86 qemu-system-modules-opengl qemu-utils ovmf \
    libvirglrenderer1 virgl-server vulkan-tools xorriso tigervnc-viewer
ls -l /dev/dri/by-path /dev/kvm
python3 scripts/vgpu3d/workbench-vgpu3d.py check --render-node /dev/dri/renderD128
```

`check` 验证 QEMU 版本、设备属性、显示模块、KVM、渲染服务，以及同一个 DRM 设备上的 dma-buf 扩展和 timeline semaphore。设备匹配使用内核主、次设备号。多卡机器应根据 `/dev/dri/by-path` 选择实际显卡。宿主 Vulkan 驱动未报告 DRM 节点标识时，检查会给出具体原因；GPU 的实际执行还需来宾提交和回读验证。

2026-12-09 的 Ubuntu 宿主实测使用 QEMU 11.1.4、`/usr/lib/virgl_render_server` 和 `/dev/dri/renderD128` 上的 NVIDIA GeForce RTX 3080，通过了上述预检。已装过驱动的独立 Windows 11 子盘完成正式安装程序升级、完整关机后启动，以及 23 项 API、桌面和唤醒验证。[来宾验证结果](vgpu3d-api-validation.md)

## 准备测试盘和驱动光盘

以下示例从**已经关机的 Windows 11 x64 UEFI/SATA 虚拟机**创建单独的可写子盘。先设置基础盘和适合该测试 VM 的 OVMF 变量模板路径。保留基础盘及其 backing chain。使用与原 VM 配套的 OVMF CODE 和 VARS，确保测试 VM 的 Secure Boot 未强制执行。源 VARS 如有已注册密钥，另用与 CODE 同系列、不含已注册密钥的 OVMF VARS 模板给测试子机初始化。使用 `Confirm-SecureBootUEFI` 核对来宾的实际状态。已启用 BitLocker 的镜像还需要配套的 TPM/恢复流程；下面的独立启动示例面向未加密的测试盘。

```bash
set -e
base=/absolute/path/windows-11.qcow2
test_vars_template=/usr/share/OVMF/OVMF_VARS_4M.fd
ovmf_code=/usr/share/OVMF/OVMF_CODE_4M.fd
vm=$(mktemp -d "$HOME/venus-vm.XXXXXX")
qemu-img create -f qcow2 -F qcow2 -b "$(realpath "$base")" "$vm/windows.qcow2"
cp "$test_vars_template" "$vm/OVMF_VARS.fd"
python3 scripts/vgpu3d/workbench-vgpu3d.py media --output "$vm/driver.iso"
```

`media` 从上游发布站下载固定版本的安装程序、驱动 ZIP 和 Vulkan Runtime，按 [release.json](../guest/vgpu3d/release.json) 中的 SHA-256 校验，生成只读安装介质。离线构建可同时指定 `--installer /path/vgpu3d-setup-1.0.26340.12530.exe` 、`--driver-package /path/vgpu3d-m1.zip` 和 `--runtime-installer /path/VulkanRT-X64-1.4.363.0-Installer.exe`。仓库保留脚本和校验信息。驱动中的 Mesa、DXVK、vkd3d-proton、WDK 工具等遵循各自的许可，分发自己制作的介质前须核对相应条款。[vgpu3d 固定版发布页](https://github.com/fastchain/vgpu3d/releases/tag/v1.0.26340.12530) · [LunarG Vulkan Runtime](https://vulkan.lunarg.com/sdk/home/)

## 启动并安装

```bash
state=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/venus.XXXXXX")
launch=(python3 scripts/vgpu3d/workbench-vgpu3d.py launch \
    --disk "$vm/windows.qcow2" --ovmf-code "$ovmf_code" \
    --ovmf-vars "$vm/OVMF_VARS.fd" --cdrom "$vm/driver.iso" \
    --render-node /dev/dri/renderD128 --state-dir "$state")
"${launch[@]}" --install-display
```

启动器前台运行，打印 VNC 和 QMP 的 UNIX 套接字。在宿主的另一个终端用 `vncviewer /实际路径/vnc.sock` 打开画面。默认 4 vCPU、8 GiB RAM、4 GiB hostmem、单个 virtio 显示适配器，来宾网络关闭。可指定 `--cpus`、`--memory-mib` 和 `--qemu`。迁移旧 VM 时可用 `--machine pc-q35-6.2` 等参数保留原 q35 机型版本。加 `--dry-run` 仅输出参数。来宾完整关机后可去掉 `--cdrom` 再启动。安装和升级前保存打开的文件。[TigerVNC 套接字用法](https://tigervnc.org/doc/vncviewer.html)

对 Windows 桌面调度敏感的应用，可在 `launch` 上试用 `--hv-time`，对应 `-cpu host,hv-time`。这个选项只改新建的 QEMU 进程。若已有其他 Hyper-V 兼容配置，先用 `--dry-run` 核对完整参数。更改前先正常关闭客体。参考 [QEMU Hyper-V 时钟说明](https://www.qemu.org/docs/master/system/i386/hyperv.html) 和 [视频呈现诊断](../video/guest/venus/README.md#窗口呈现与时钟)。默认仍是 `-cpu host`。

在 NVIDIA 宿主上，可为 `launch` 追加 `--nvidia-shader-cache`。启动器为每个镜像在同目录建立一个模式为 0700 的私有缓存目录。例如 `windows.qcow2` 使用 `.windows.qcow2.nvidia-cache`。只为本次启动的进程树设置 `__GL_SHADER_DISK_CACHE=1` 和 `__GL_SHADER_DISK_CACHE_PATH`，不修改全局设置。未指定选项则沿用宿主环境。`--dry-run` 只显示变量，不创建目录。自定义运行环境必须让渲染进程能写入该路径，项目内的 `run-in-runtime` 会在相同路径挂载虚拟机目录。

首次编译仍有开销。测试时记录初始目录状态、生成的缓存量及每次首播结果，重新启动浏览器并核对实际用时。缓存文件增长只能说明有写入。需要回退时，正常关闭客体，下次启动去掉选项即可。切换驱动版本或清理缓存后要重新测量。不要在多个不相关的客体之间共用目录。

首次部署建议先用 `check --install-display` 检查 KVM、VNC 和标准 VGA，上例已指定 `--install-display`，可以用标准 VGA 登录。`Stage.cmd` 会验证上游 ZIP 哈希，用本来宾的测试证书签名，然后用 Windows DriverStore 预置固定版本。第一次启用测试签名时，请保留标准 VGA、重启并再次运行 `Stage.cmd`。看到 DriverStore 版本确认后完整关机，在原终端运行 `"${launch[@]}"`，以单个 Venus 适配器启动，再运行正式安装程序。已有可见 VirtIO 桌面的来宾可以直接安装。

1. 在 Windows 打开 `VGPU3D` 光盘，运行 `Install.cmd`，接受 UAC，阅读变更并键入 `INSTALL`。缺少系统 Vulkan 加载器时，脚本先运行 LunarG 安装程序。随后上游安装程序按需启用测试签名，建立并信任本地测试证书，签名并安装 WDDM 驱动。固件的 Secure Boot 设置需要事先满足测试签名条件。
2. 按窗口提示重启并登录。首次启用测试签名后，上游可能在下次登录继续安装。使用完整关机或重新启动。Windows 快速启动会恢复上一次的显卡状态，上游建议在测试来宾内使用 `powercfg /hibernate off`。
3. 在光盘上运行 `Check.cmd`。检查应显示 `vgpu VirtIO GPU 3D (WDDM)`、设备状态码 0 和版本 `1.0.26340.12530`。已安装 `vulkaninfo.exe` 时还会检查默认 Vulkan loader 枚举出的 `Virtio-GPU Venus (<宿主显卡>)`。设备枚举与应用工作负载应分别记录。

旧实验镜像可能注册了 Easy Vulkan Remote 的全局 ICD。安装器会显示匹配的条目；确认切换后，仅将该清单在 Khronos 注册表中的 DWORD 从 0 改为 1，并输出恢复位置。其他应用进程的 `VK_DRIVER_FILES` 或 `VK_ICD_FILENAMES` 可覆盖系统发现；用没有这些覆盖的会话做默认路径测试。

自动化可以从**测试来宾内的管理员 64 位 PowerShell**运行下面的命令。示例的 `D:` 是光盘盘符。明确接受测试签名后使用上游静默安装，脚本将需要重启报告为退出码 3010，重启由调用方在保存工作后安排。标准 VGA 预置阶段将 `-Install` 换为 `-Stage`，程序会检查实际运行的 Windows 内核是否已启用测试签名。旧镜像已启用该全局 ICD 时，还需显式传入 `-DisableLegacyRemoting` 允许切换。

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File D:\Driver.ps1 -Install -AcceptTestSigning
```

在 Windows“设置 → 应用”卸载 vgpu3d 可移除其驱动和测试证书。确认不再需要测试签名后，在来宾管理员终端运行 `bcdedit /set testsigning off` 并重启。要切回旧实验 ICD，按安装日志将相应 DWORD 恢复为 0。使用测试子盘时，也可完整关机后回到原始 VM 和对应的 VARS。

## 从未装过 vgpu3d 的镜像首装记录

另一台独立 Windows 11 build 26100 子机从 Microsoft Basic Display 开始。来宾内的 DriverStore 中没有 vgpu3d，My、Root、TrustedPublisher 中没有 vgpu 测试证书，系统尚未启用测试签名。该机使用独立的 80 GiB qcow2 子盘和未预置密钥的专属 OVMF 变量，Secure Boot 实测为关闭。两种位宽的 Vulkan 加载器均已存在，本次没有触发 LunarG 的补装分支。

| 阶段 | 观测结果 |
|---|---|
| 标准 VGA，第一次运行 Stage | 返回 3010，Windows 正常重启，在原先挂起的系统更新完成后登录。 |
| 标准 VGA，第二次运行 Stage | 生成本机测试证书，Inf2Cat 报告 0 个错误和 0 个警告，PnP 导入 oem4.inf。DriverStore 查到固定版本，旧 easy ICD 的 DWORD 从 0 改为 1，返回 0。 |
| 完整关机，切单卡 Venus | 新 QEMU 的实际 RFB 显示锁屏和交互桌面。以管理员运行产品入口及未修改的上游 NSIS，状态码 0，驱动为 1.0.26340.12530，安装返回 0。 |
| 安装后再次完整关机、冷启动 | Windows 再次报告设备 1AF4:1050、状态 0、固定版本和单个 DriverStore 包。进程、用户和计算机三级没有 Vulkan ICD 强制选择项。My、Root、TrustedPublisher 均含同一个本机测试证书。 |

冷启动后的实际应用验证通过 **23/23**。x64 和 x86 的系统 Vulkan 入口都选择 `Virtio-GPU Venus (NVIDIA GeForce RTX 3080)`，报告 Vulkan 1.3.289，各有 1,048,576 个计算结果正确。两种位宽的 Direct3D、DXR、OpenGL、Vulkan 光追，以及 x64 的 OpenCL、DirectML 均通过。DWM 的 3D 引擎计数增加 3,338,914，桌面 12/12 次像素切换正确，熄屏唤醒后再次通过 12/12。套件的输出目录打包后由来宾计算 SHA-256，宿主核对哈希并逐项比对 PE 清单。

对冷启动后的 DriverStore 文件调用 `Get-AuthenticodeSignature` 时，`viogpu3d.sys`、`vgpu3d.cat` 均返回 Valid，签名者与来宾三个证书存储中的证书指纹一致。Win32_PnPSignedDriver 的 IsSigned 字段另报 False，原始结果一并保存在证据包。该版本使用每个测试来宾自己的证书。

本轮宿主测试时间为 18:28:04–18:31:47（UTC+8）。按这台 QEMU 及其动态子进程筛选 NVIDIA pmon，55 个采样秒内取得 70 条非零 SM 记录，单条最高 47%。18:33:07 Windows 正常关机，私有 CLI、QEMU 和两个套接字均已退出。

工作区归档 `temp/venus-fresh-DpqjtB/fresh-install-evidence.zip` 的 SHA-256 是 `79cc2614f0f12fbad7fcc3fd761dcc8b76eb3d26cc400a40fc0068ee438e3fa8`。其中包含来宾结果 ZIP、完整串口、前后清单、签名和介质哈希、宿主进程树与 RFB 截图。来宾结果 ZIP 的 SHA-256 是 `71bc150b3a8e90ee823ee921d685bdea628c724acf29b379dcdec7c690d10bcb`，宿主复核了全部 23 项运行时 PE 哈希。

## 宿主系统 QEMU 较旧时

可给 `check` 和 `launch` 指定 `--runtime-wrapper /path/to/executable`。包装器接收 `COMMAND ARG...`，在同一运行环境中执行 QEMU、vulkaninfo 和渲染服务检查。使用自有具备上述组件的 Linux 根文件系统时，仓库提供非特权 Bubblewrap 包装器。

```bash
export VGPU3D_SYSROOT=/absolute/path/linux-runtime
export VGPU3D_VM_DIR="$vm"
export VGPU3D_RO_DIR="$(dirname "$(realpath "$base")")"
export VGPU3D_STATE_DIR="$state"
wrapper="$(realpath scripts/vgpu3d/run-in-runtime)"
python3 scripts/vgpu3d/workbench-vgpu3d.py check --runtime-wrapper "$wrapper"
```

确保 CODE、基础盘及其 backing chain 在此运行环境中可读。可把同版本 CODE 复制到 VM 目录，并将 `--ovmf-code` 指向该副本。按需通过 `VGPU3D_MODULES` 指定同一 QEMU 构建的模块目录。使用 NVIDIA 私有驱动时，运行环境的 Vulkan、EGL 和 GBM 用户态库必须匹配宿主内核驱动。可用 `VGPU3D_NVIDIA_LIBS` 指定包含对应库、`nvidia_icd.json` 和 `10_nvidia.json` 的目录，用 `VGPU3D_GBM_DIR` 和 `VGPU3D_EGL_PLATFORMS` 指定 GBM 后端和 EGL 外部平台 JSON 目录。两份 NVIDIA JSON 应使用可在包装器中解析的库名。

Qt 工作台可把 QEMU 目录设为 `scripts/vgpu3d/runtime-bin`，从上述环境启动。包装器默认使用运行环境内的 `qemu-img`，也可用 `VGPU3D_HOST_QEMU_IMG=/usr/bin/qemu-img` 指定宿主工具。宿主原生安装可直接选择包含 QEMU 和 qemu-img 的目录。工作台和独立命令使用相同的共享 memfd、Venus 和 EGL 显示设备配置。独立命令连接本地 UNIX 套接字，工作台使用自身的 QMP 和控制台。
