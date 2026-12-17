# Proposal

## Why

Windows 本机控制台当前用 TCP 逐行传输 Raw 像素，1024×768 整屏占 3 MiB。希望保留现有交互方式并降低回环像素流量。

## What Changes

增加可选的 Windows 共享内存传输，复用 RFB 的矩形选择和请求节奏。打包独立本地 QEMU 实验运行时。Qt 显示实际通道并兼容旧运行时。

## Capabilities

### New Capabilities

- `windows-shared-console` 在同一 Windows 会话内共享桌面增量像素。

### Modified Capabilities

无。

## Impact

涉及工作台配置、控制台、本机 QEMU 独立补丁和测试。保留原磁盘、来宾驱动和 Ubuntu 实验环境。
