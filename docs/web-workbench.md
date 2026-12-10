# QEMU Workbench Web 首版

Web 服务运行在 Ubuntu 宿主。C++ 代理复用 QEMU Workbench 配置库、磁盘与 UEFI 锁、QMP 状态机和会话日志。浏览器用 noVNC 显示客体控制台，支持启动、暂停、恢复和 ACPI 正常关机。关闭或刷新网页后，宿主进程继续管理虚拟机。

## 构建和启动

需要 Qt 6.4+ 的 Widgets、Network 和 Test 开发包，以及 CMake 3.21+、C++17、Node.js 22+ 和现有 QEMU 运行时。自装 Qt 可通过 `CMAKE_PREFIX_PATH` 指向其安装目录。从仓库根目录执行以下命令。

```bash
cmake -S . -B temp/web-build -DEASY_VULKAN_QEMU_BUILD_WEB=ON
cmake --build temp/web-build --target qemu-workbench-agent
npm --prefix web ci
node web/cli.mjs --agent "$PWD/temp/web-build/qemu-workbench-agent" \
    --library /absolute/path/to/vm-library.json --port 8765
```

`--library` 读取桌面工具使用的同一版本 JSON。首版从指定文件载入配置，网页提供查看和电源控制。修改配置文件后，先关机再重启服务以重新加载。Linux 下运行 Windows WDDM 需要选择 Venus、KVM、渲染节点及私有 OVMF VARS。使用独立 Linux 运行时的部署保留原 `VGPU3D_*` 环境及包装器。[vgpu3d 设置](vgpu3d-backend.md) · [桌面配置库](qt-qemu-vulkan-launcher.md)

浏览器在宿主本机访问 `http://127.0.0.1:8765/`。从其他机器操作时，可先打开 SSH 本地转发。

```bash
ssh -NT -L 127.0.0.1:8765:127.0.0.1:8765 user@ubuntu-host
```

首版面向单宿主、单用户，HTTP、VNC、QMP 都仅使用宿主回环，浏览器电源操作和控制台 WebSocket 校验同源。控制台连接由服务按 VM 标识查找，本机 VNC 端口无需手工配置。关机时等待页面确认「已关机」，再停止服务。首版服务重启后需要重新启动它管理的 VM。

对 Windows WDDM 客体，按 [vgpu3d 上游安装说明](https://github.com/fastchain/vgpu3d/blob/24abf2cee71fa129d88e71e4e6283c3de156db88/README.md#-install-on-the-guest-step-by-step)，在客体的管理员终端运行 `powercfg /hibernate off`，关闭快速启动和休眠。这样下次开机时 Windows 会重新初始化当前 QEMU 实例的图形资源。

noVNC 显示 QEMU 客体桌面。使用 Weston 直显的游戏画面在 Ubuntu 宿主窗口。如果需要客体桌面显示游戏，使用项目已有的[窗口回传模式](windows-vulkan-desktop-present.md)。

## 验证

```bash
WORKBENCH_AGENT="$PWD/temp/web-build/qemu-workbench-agent" npm --prefix web test
```

自动测试覆盖现有 JSON 库、状态约束、同源电源请求、事件流和双向 RFB 代理。实机可用已安装 WDDM 的独立 qcow2 子盘按序验证列表、启动、noVNC 像素与键盘、刷新、暂停、恢复、正常关机和实时日志。
