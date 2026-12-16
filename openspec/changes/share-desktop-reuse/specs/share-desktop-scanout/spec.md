## ADDED Requirements

### Requirement: Bounded reuse of linear desktop inputs

私有共享桌面接收器 SHALL 仅在启用复用且独占订阅时复用已校验的外部采样对象。缓存 MUST 绑定实际 dma-buf 对象、宽高、行距与格式，每个显示最多持有四份引用，每份不超过 64 MiB。

#### Scenario: Same descriptor number references different primaries

- **WHEN** 原文件描述符编号被另一个桌面资源复用
- **THEN** 根据仍持有引用的设备与 inode 身份区分两者，不得将旧画面作为新资源交给编码器

#### Scenario: Repeated update to a rotating primary

- **WHEN** 已缓存的主表面再次完成写入且布局未变
- **THEN** 复用外部纹理并重新绑定采样，像素结果反映此次写入，不建立 CPU 像素缓存

#### Scenario: Layout changes, eviction or disconnect

- **WHEN** 尺寸、行距或格式变化，缓存淘汰，关闭显示或连接退出
- **THEN** 释放失效的外部纹理和资源引用，保留仍被当前显示引用的输入直至切换，后台编码器只能接触其已有的 A/B 目标

#### Scenario: No verifiable cache identity

- **WHEN** 设备类型、对象大小或引用无法确认
- **THEN** 不复用旧槽，按原校验及 EGL 导入流程处理，导入失败时禁止发布旧画面

### Requirement: Complete source reads before returning the guest buffer

启用局部栅栏时，宿主 SHALL 等待本次最后一个读取共享输入的 GPU 命令完成。超时或无法建立同步时 MUST 使用原完整等待。不得提前返回共享输入，也不得逐帧等待 NVENC 取流。

#### Scenario: Fence signals normally

- **WHEN** 采样之后的栅栏已经完成
- **THEN** 恢复 GL 状态并沿用已有的后台编码和发送流程，无额外整屏复制

#### Scenario: Fence cannot prove completion

- **WHEN** 创建失败、等待失败或超过局部等待时限
- **THEN** 退回完整等待并记录次数，存在 GL 错误时不得发布受损画面

### Requirement: Comparable opt-in measurements

新增复用与同步选项 MUST 默认关闭，必须可独立切换。计数 SHALL 分开记录查找、导入、命中、保留引用和同步等待，并区分连接首个画面和后续更新。

#### Scenario: Identical binaries on both sides

- **WHEN** 使用同一构建、驱动和测试桌面进行平衡交错的正式播放
- **THEN** 全部连接按实际选项和计数核对，保留首播复播与异常，分别报告首秒、画布内容、硬件路径、全部相关线程、显存和长间隔
