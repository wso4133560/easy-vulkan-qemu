# Proposal

## Why

在已有 Windows EVQ1 共享内存控制台上支持 GPU 纹理显示、可验证的 H.264 硬件录制以及按需双向文本复制。

## What Changes

增加 EVQ2 共享纹理协议与本地呈现、AMF 录制、NAT 剪贴板通道和来宾工具盘。保持同一个工作台入口。

## Capabilities

### New Capabilities

- `windows-gpu-console-clipboard` 支持 Windows 主机的 GPU 显示、编码和双向文本同步。

### Modified Capabilities

无。

## Impact

涉及工作台、配套 QEMU 的 VNC 单元、Windows 来宾用户程序及测试。来宾使用现有显卡、网卡与系统盘。
