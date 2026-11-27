# Proposal

## Why

当前 Qt 程序只能配置并启动一个 QEMU 进程，Windows 客户机的画面还需要通过独立的 noVNC 页面查看；用户无法从一个界面管理多个虚拟机、观察运行状态、控制电源、管理快照或打开控制台。现在已有 QEMU、Vulkan/rutabaga 和 Windows 客户机运行基础，适合把实验性启动器扩展为可日常使用的本地虚拟机管理界面。

## What Changes

- 增加虚拟机配置库和主界面，支持创建、编辑、复制、删除和选择多个本地虚拟机配置。
- 增加完整生命周期控制：启动、优雅关机、强制停止、暂停、恢复、重置，并显示进程、客户机和后端状态。
- 增加硬件与启动配置页面，覆盖 CPU、内存、磁盘、网络、显示、固件、启动顺序、Vulkan gfxstream 预设和额外 QEMU 参数。
- 增加显示与控制台区域，支持原生显示、VNC/noVNC 和串口日志入口；管理界面能够打开当前虚拟机的可见客户机画面。
- 增加 QMP 控制通道和能力检测，用于安全执行电源、暂停、恢复、重置及状态查询操作。
- 增加快照管理、磁盘 overlay 管理、日志查看和导出，保护基础镜像并明确破坏性操作的确认范围。
- 增加资源状态面板，显示 QEMU 进程、CPU、内存、磁盘、网络以及 Vulkan/gfxstream 初始化和宿主 GPU Engine 证据的独立状态。
- 保留现有单机 Vulkan 启动方式，并提供迁移路径；已有配置和 disposable overlay 不应因升级而丢失。

## Capabilities

### New Capabilities

- `qemu-vm-management`: 本地 QEMU 虚拟机配置、生命周期、显示控制台、QMP、快照、日志和状态监控。

### Modified Capabilities

- 无。当前 `openspec/specs/` 没有已发布的能力规范；既有启动器规范属于历史变更目录，本变更通过新能力覆盖管理界面行为。

## Impact

- Qt Widgets 主窗口和导航布局、虚拟机配置持久化、配置迁移与校验。
- QEMU 进程控制器扩展为多实例生命周期管理，并新增 QMP 客户端、VNC/noVNC 启动器、串口日志和资源采样器。
- overlay/快照服务、磁盘和网络配置模型，以及 Windows 本地进程和 GPU Engine 采样适配。
- 需要继续兼容当前 QEMU 子模块、Windows Qt 构建环境和现有 Vulkan/rutabaga 参数；不引入远程主机或 libvirt 作为本次范围。
