# 项目协作说明

本仓库维护 Windows 上的 QEMU Workbench，使用 Qt 6 Widgets、C++17 和 CMake。QEMU 源码位于 `third_party/qemu/` 子模块，管理器从同一外部运行时目录调用 `qemu-system-x86_64.exe` 和 `qemu-img.exe`。用法和依赖见 [项目文档](docs/qt-qemu-vulkan-launcher.md)。

## 主要入口

- `src/main.cpp` 启动应用或导入配置库，`src/main_window.cpp` 管理虚拟机库、电源工具栏、控制台和日志。
- `src/vm_profile.cpp` 管理版本化配置库、原子保存、配置验证和受管启动参数。每台虚拟机由独立的 `VmSession` 管理，并通过回环上的 `QmpClient` 控制 QEMU 和发现 VNC 端口。
- `src/vm_console.cpp` 提供本地 RFB 显示及键鼠操作。Ubuntu 的独立 GPU 验证和 SSH 复测方式见 [Ubuntu Vulkan 验证](docs/ubuntu-vulkan-validation.md)。
- `src/launcher_config.cpp` 校验配置并组装 QEMU 和 `qemu-img` 参数。传给 `QProcess` 的参数应保留为 `QStringList`，每项对应一个参数。
- `src/overlay_manager.cpp` 创建或复用 qcow2 overlay。基础镜像作为 backing image，来宾写入留在 overlay 中。重建已有 overlay 需经用户明确选择。
- `src/qemu_process_controller.cpp` 管理 QEMU 进程生命周期，从输出中识别 gfxstream 和 Vulkan 初始化证据。
- `tests/` 覆盖配置库、参数、overlay、QMP、RFB、会话和工作台。`scripts/watch-windows-iso.ps1` 是独立的 Windows 安装镜像等待与启动脚本，会操作指定的 VM 目录并启动 QEMU。

## Windows 构建与验证

在仓库根目录运行以下示例。示例使用 MSYS2 UCRT64 的 Qt、CMake 和 Ninja，实际安装位置可按本机环境调整。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;$env:Path"
cmake -S . -B temp/check-build -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64
cmake --build temp/check-build
ctest --test-dir temp/check-build --output-on-failure
```

安装了 Qt 6 Widgets 和 Qt 6 Test 即可运行核心测试。实际启动 Vulkan guest 还需要启用 rutabaga/gfxstream Vulkan 的 QEMU。报告宿主 GPU 执行时，应保存可重复的 guest Vulkan 操作结果以及同一时段按 QEMU PID 采集的 Windows GPU Engine 数据。

## 文件存放与规格

- 初始化和后续任务的临时脚本、日志、测试数据及验证构建放在仓库根目录的 `temp/`。该目录由 Git 忽略。
- `vm/` 用于本地虚拟机镜像和安装文件。修改启动器时，将变更留在父仓库。只有任务涉及 QEMU 源码或子模块版本时才更新 `third_party/qemu/`。
- OpenSpec 规则见 `openspec/config.yaml`。规格在 `openspec/specs/`，变更材料在 `openspec/changes/`。材料正文使用简体中文，保留英文结构标题和 `SHALL`、`MUST` 等关键字。
