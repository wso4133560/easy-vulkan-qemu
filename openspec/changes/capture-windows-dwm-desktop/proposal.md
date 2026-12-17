# Proposal

## Why

之前的 AMD 编码实验只验证了 256×256 应用窗口。要判断能否录制完整来宾桌面，需要验证 DWM 合成图像能覆盖桌面、任务栏和应用窗口，并保留局部更新以外的画面。

## What Changes

增加 Windows 实验机的独立桌面采集模式，在交互测试开始后采集 DWM 图像并交给 AMF。对照同次开机的来宾截图、视频、资源日志和 GPU 计数器。

## Capabilities

### New Capabilities

- `windows-dwm-capture` 在 Windows 宿主捕获可信测试机的 DWM 合成图像并验证 H.264 输出。

### Modified Capabilities

## Impact

变更局限于 windows-wddm 实验脚本、渲染器、媒体模块和验证文档。日常 Workbench 和原始虚拟机不变。
