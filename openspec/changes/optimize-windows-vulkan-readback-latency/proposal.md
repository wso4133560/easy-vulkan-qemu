# Proposal

## Why

Windows 11 客体在 RTX 3080 上同步回读 1 MiB 时，现行 IVSHMEM 与 SSE2 合并版本的轻负载吞吐为 101.6 次/秒，提交至结果可读的 P95 为 6.392 ms。独立计时构建测得回读请求往返均值为 1.548 ms，客体合并为 0.695 ms。下一轮最值得验证的是，等待 fence 成功后再发起回读所增加的控制往返，究竟占了多少端到端时间。[合并优化实测](../../../docs/windows-coherent-merge.md)

## What Changes

- 建立同机可重放的提交、等待、回读和合并计时，定位可消除的等待，并记录 GPU 忙闲与队列深度。
- 优先评估单 fence、单映射、单块结果的等待与回读合并。只有剖析显示收益空间时才制作可关闭的原型。
- 如果耗时主要来自提交前的映射扫描或大范围读取，改做相应的单因素实验。按端到端收益、正确性和兼容性决定是否交付。

## Capabilities

### New Capabilities

- `windows-vulkan-readback-performance`：定义 Windows 客体同步计算回读的测量、候选路径的可见性语义、回退和发布验收。

### Modified Capabilities

无。

## Impact

影响 easy-vulkan-qemu 维护的 vulkan_remote 补丁、Windows ICD、Ubuntu 渲染服务和测试副本上的基准工具。规划阶段交付本变更目录中的文档。后续实现以独立补丁叠加在已验证的三个补丁之上，沿用现有应用入口、私有共享文件和 TCP 兼容路径。
