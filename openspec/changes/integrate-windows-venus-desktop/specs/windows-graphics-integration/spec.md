## ADDED Requirements

### Requirement: 可重现的图形后端对照

系统 SHALL 记录每次回放的 GPU、渲染尺度、成功完成的帧以及计量位置。

#### Scenario: 游戏报告成绩但未绘制

- **WHEN** 交换链实际尺度不符、游戏没有完成渲染或采样不完整
- **THEN** 保存原始诊断并将该轮排除在正式成绩之外

### Requirement: 客体桌面回显

可选回显模式 SHALL 将宿主 GPU 实际产生的完整图像传回对应的 Windows 窗口。

#### Scenario: 客体消费速度落后

- **WHEN** 客体仍在读取旧帧而渲染器产生新帧
- **THEN** 已交给客体的缓冲区维持完整内容，测量工具可通过帧序号识别丢帧与重复帧

### Requirement: 可选择的 Windows WDDM 后端

Linux 工作台 SHALL 提供与固定版本 vgpu3d 兼容的 QEMU、固件和图形配置，并保留旧配置库中原有的显示设备选择。

#### Scenario: 启动 Windows Venus 配置

- **WHEN** 选择 KVM 和 Venus 后端以及匹配的 OVMF CODE、专用可写 VARS 和渲染节点
- **THEN** 工作台生成共享客体主存、单一 Venus 图形设备和 EGL 显示参数，继续通过本地 QMP 与控制台管理虚拟机

#### Scenario: 读取旧配置库

- **WHEN** 配置中没有 Venus 字段
- **THEN** 按原配置恢复标准 VGA 或 gfxstream 图形选项

### Requirement: 客体 API 验证

集成验收 SHALL 检查实际选中的显卡以及测试的图像或计算结果。

#### Scenario: 应用回退到软件设备

- **WHEN** 默认加载器选中软件后端、请求的 API 不可用或输出不正确
- **THEN** 对应能力记录为未通过，并保留该后端、进程架构和错误信息
