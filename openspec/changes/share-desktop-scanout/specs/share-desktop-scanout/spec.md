## ADDED Requirements

### Requirement: Explicit desktop sharing

共享路径 MUST 由私有构建和宿主显式开关控制，且只处理按约定导出线性图像的主显示。未选择共享的客机 SHALL 保留原有二维桌面和发送机制。

#### Scenario: Legacy primary

- **WHEN** 未使用共享构建或没有启用宿主开关
- **THEN** 保留原显示路径，不推断未知桌面缓冲的布局

#### Scenario: Invalid layout

- **WHEN** 资源范围越界、非单平面、带偏移、裁剪、格式不受支持或宽高超限
- **THEN** 拒绝使用该资源进行共享采样，不把旧主表面冒充本次输入

### Requirement: Complete the producer before publishing

共享模式下的 Windows x64 桌面提交 SHALL 覆盖主表面更新和关联的显示面复制。驱动 MUST 在发布本帧之前确认对应完成值。超时后仍未完成、设备丢失或信号失败时不得提交该帧。

#### Scenario: Delayed rendering

- **WHEN** 主表面的写入尚未完成
- **THEN** 已完成的上一个栅栏不能满足本次提交，普通窗口和二维桌面沿用原等待策略

### Requirement: Sample the shared desktop

宿主 SHALL 将允许的 dma-buf 绑定为外部纹理，使用显示上下文把图像采样到现有可写的 A 或 B。宿主 MUST 在返回刷新前结束对客机输入的读取。活动编码期间不得为此新增 CPU 像素读回、二维上传或逐帧等待 NVENC 取流。

#### Scenario: Rotating primary surfaces

- **WHEN** 客机轮换主表面且编码线程仍持有一个目标纹理
- **THEN** 使用另一纹理并沿用原有 GPU 栅栏、发送窗口和代际取消逻辑，记录共享路径及上传计数

#### Scenario: Mode change and reconnect

- **WHEN** 切换尺寸、释放显示或连接断开
- **THEN** 旧输入及失效的延迟快照不得作为新尺寸的桌面送达，静止画面仍能在重连后完整刷新
