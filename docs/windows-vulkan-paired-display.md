# Windows vkQuake 同时段交错回放

RTX 3080 上每种分辨率和后端各跑三轮正式回放，每轮由游戏完成 demo1 的 969 帧计时。

| Vulkan 交换链 | 后端 | 三轮游戏 FPS | FPS 中位数 | P95 帧间隔（ms） | P99 帧间隔（ms） |
|---|---|---|---:|---:|---:|
| 640×480 | easy-vulkan-qemu | 101.0 / 108.2 / 98.5 | 101.0 | 12.90 | 20.36 |
| 640×480 | vgpu3d/Venus | 67.1 / 68.2 / 70.1 | 68.2 | 23.24 | 29.24 |
| 1920×1080 | easy-vulkan-qemu | 80.8 / 83.4 / 91.8 | 83.4 | 15.51 | 21.62 |
| 1920×1080 | vgpu3d/Venus | 22.0 / 21.9 / 21.1 | 21.9 | 69.54 | 88.62 |

按游戏 FPS 中位数计算，easy 在 640×480 为 Venus 的 1.48 倍，在 1920×1080 为 3.81 倍。这个比值覆盖两条实际显示路径和各自驱动的全部差异。

## 游戏、显示和采样条件

- 2026-12-09，同一台 Linux 宿主，NVIDIA GeForce RTX 3080，565.57.01 驱动，HDMI-0 为 1920×1080、60 Hz。X11 DPMS 计时器为零，每轮确认 Monitor is On。来宾运行时请求保持显示唤醒。两台 Windows 11 x64 测试机均为 KVM、4 vCPU、8 GiB 内存。各轮使用新的游戏进程和目录。
- Windows vkQuake 1.32.3.1、Quake 1.06 共享版 pak0.pak、demo1，关闭声音、摇杆和垂直同步。640×480 使用普通窗口，1920×1080 在两端使用无边框窗口。640×480 的每对顺序为 V/E、E/V、E/V；1080p 为 E/V、V/E、E/V。先完成每个分辨率的预热，再采集该分辨率的三对数据。
- easy 使用 8a0fd34 构建的 Windows ICD 和宿主 renderer，命令环、多缓冲、IVSHMEM、直接映射、LZ4 和同步优化掩码 15 开启。游戏由宿主 Weston/X11 窗口显示，Windows 基本显示适配器的桌面保持 1280×800，1080p 的窗口客户区、Vulkan 交换链、Wayland configure 和宿主全屏输出均为 1920×1080。此路径未包含图像回传到来宾桌面。
- vgpu3d WDDM 1.0.26340.12530，QEMU 11.1.4、virglrenderer 1.3.0，virtio-vga-gl/Venus，EGL headless 和 QEMU VNC 控制台。640×480 测试时来宾桌面为 1024×768，1080p 测试时为 1920×1080。vkQuake 在两端均设置 vid_vsync 0，最终选用的 Vulkan present mode 分别为 easy MAILBOX、Venus IMMEDIATE。
- 同一 Windows Vulkan 层用 QPC 采集第 100 至 900 次 vkQueuePresentKHR 返回之间的 800 个间隔；每格合并 2,400 个间隔，按最近秩取 P95/P99。各正式轮均确认目标尺寸、成功完成 timedemo 和有效 present。easy 另核对 renderer 命令环 draw 计数。此指标描述应用提交呈现的节奏，屏幕扫描刷新和操控延迟未计入。

1920×1080 调试时，GNOME 给普通 Weston 窗口留下 1920×1011 的客户区。vkQuake 在表面尺寸不相符时仍输出 969 帧和 300 FPS 以上，renderer 的实际 draw 数为零。正式回放使用全屏 Weston，丢弃上述记录。

## 单轮帧间隔

| 交换链 | 后端 | 第 1 轮 P95 / P99 ms | 第 2 轮 | 第 3 轮 |
|---|---|---:|---:|---:|
| 640×480 | easy-vulkan-qemu | 12.82 / 17.37 | 12.00 / 18.49 | 13.61 / 21.31 |
| 640×480 | vgpu3d/Venus | 24.24 / 29.84 | 23.08 / 28.05 | 22.76 / 29.36 |
| 1920×1080 | easy-vulkan-qemu | 15.94 / 24.76 | 15.74 / 20.98 | 14.68 / 17.84 |
| 1920×1080 | vgpu3d/Venus | 68.82 / 88.38 | 69.22 / 88.62 | 70.31 / 89.60 |

## GPU 时间戳

诊断轮在每十帧中的一帧给图形队列单次 submit 的首尾插入 Vulkan TOP_OF_PIPE / BOTTOM_OF_PIPE 时间戳。有效样本只统计同一队列、单次提交且查询已就绪的帧。该区间可包含 GPU 内部等待，呈现、桌面合成和网络时间另计。诊断轮未并入 FPS 表。

| 诊断标签 | 有效样本 | 中位数 ms | P95 ms | 均值 ms |
|---|---:|---:|---:|---:|
| gpu-640-easy | 80/80 | 0.096 | 0.134 | 0.096 |
| gpu-640-venus | 80/80 | 0.248 | 0.293 | 0.253 |
| gpu-1920-easy | 80/80 | 2.541 | 4.158 | 2.428 |
| gpu-1920-venus | 80/80 | 0.181 | 0.221 | 0.187 |

## 复现与证据

运行说明和计时代码位于 [scripts/bench-pair](../scripts/bench-pair/README.md)。本机证据目录为 `temp/vgpu3d-hxD21l/pair-R9WMsHn6/`，包含每轮串口原始 QPC、实际显示状态、renderer 和 Weston 日志、`lab.json`、输入哈希、`results.json` 与 `gpu-results.json`。

vkQuake.exe SHA-256 为 `336912e5c4d48a0b0aa5addfe13362d0556263b5659593eedc1a7789cda6650b`，pak0.pak 为 `35a9c55e5e5a284a159ad2a62e0e8def23d829561fe2f54eb402dbc0a9a946af`。
