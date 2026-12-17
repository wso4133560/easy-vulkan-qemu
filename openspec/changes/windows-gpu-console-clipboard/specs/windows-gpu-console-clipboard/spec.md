# Spec Delta

## ADDED Requirements

### Requirement: 共享纹理

工作台 SHALL 在 Windows 用户选择共享纹理时优先协商 EVQ2，允许回退到 EVQ1 或 Raw。

#### Scenario: 客户端重新连接

- **WHEN** 配套 QEMU 支持共享纹理，用户重新连接
- **THEN** 客户端使用新连接的纹理，首帧与相同静态画面的 Raw 像素一致

### Requirement: 硬件录制

用户主动开始录制时工作台 SHALL 使用 AMD AMF 编码，停止时完成文件写入，编码失败 MUST 向用户提示。

#### Scenario: 录制和停止

- **WHEN** 使用可用的 AMD AMF 硬件编码器录制控制台
- **THEN** 用户可保存可解码的 MP4 或 H.264 裸码流

### Requirement: 剪贴板按需同步

双方 MUST 在控制台显式开启同步、进程与会话匹配时才交换新复制的纯文本。失联、切换会话或离开控制台时 SHALL 停止同步。

#### Scenario: 中英文往返

- **WHEN** 双方开启同步并复制中英文文本
- **THEN** 对端收到相同文本，不自动回送，拒绝超长或损坏的数据
