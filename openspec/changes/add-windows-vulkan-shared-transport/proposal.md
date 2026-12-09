## Why

现行 Windows ICD 在共享槽与应用的映射地址之间仍有数据复制。连续录制绘制指令也会逐条跨越虚拟机边界。真实 Windows 客体需要可以单独选择、可以回退的低开销通路。

## What Changes

- 从 Linux Vulkan 导出可供 Windows 与 GPU 同时访问的缓冲区内存。
- 对可以归属到单个映射的 fence 等待，允许服务端保存请求并在完成或超时时回复。
- 在原控制 BAR 内按命令缓冲区批量发布录制命令。

## Capabilities

### New Capabilities

- `windows-vulkan-shared-transport`：协商持久映射、异步完成回复和共享命令环。

## Impact

影响 Windows x64 ICD、Linux 渲染进程、测试 VM 的第二个 PCI 设备与宿主同用户 broker。普通 Vulkan 应用使用标准入口。保留原入口作为基线。
