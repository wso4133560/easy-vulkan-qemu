# Proposal

## Why

独立 FFmpeg 的 Vulkan Video 回放结果不能说明 Windows 网页会走同一条硬件解码链路。现有 WDDM 驱动通过 IV42 提交图像，应用已经使用 D3D11 视频接口。复用该入口可以直接检验 Venus 的解码正确性、兼容性和实际网页表现。

## What Changes

- 给现有 x64 Triton 视频 DDI 增加按进程选择的 Venus AV1 后端，默认保留 IV42。
- 固定两端 Vulkan Video 依赖，提供可复现的独立构建、参数测试和真实纹理回放。
- 使用同一段 AV1 码流分别检查 D3D11 逐帧结果、Edge 选择的解码器、宿主硬件使用和播放质量。

## Capabilities

### New Capabilities

- `d3d11-venus-av1` 在现有 Windows D3D11 视频接口下提供可选的 AV1 Vulkan Video 解码。

### Modified Capabilities

无。未启用时沿用现有构建和 IV42 选择策略。

## Impact

修改 `video` 和 `patches/venus_video`。部署实验版需要匹配的 x64 UMD、ICD、宿主渲染服务和现有 WDDM 环境。工作台默认启动参数、浏览器代码和 QEMU 子模块保持不变。
