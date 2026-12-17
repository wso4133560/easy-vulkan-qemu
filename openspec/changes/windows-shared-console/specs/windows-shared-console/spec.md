# Spec Delta

## Purpose

Windows 本机工作台通过按连接隔离的共享内存访问 QEMU 更新的桌面像素，保持输入、尺寸变化、重新连接以及对原有虚拟机配置的兼容性。

## ADDED Requirements

### Requirement: 共享画面与兼容模式

工作台 SHALL 仅在 Windows 用户启用时请求私有编码。协商成功时 QEMU MUST 通过共享内存传输像素，保留 RFB 的更新请求、键鼠和尺寸通知。界面 SHALL 显示实际传输方式。

#### Scenario: 支持共享的双方

- **WHEN** 启用共享并接入配套 QEMU
- **THEN** 首屏和增量像素来自该连接的共享映射，RFB 只发送对应元数据

#### Scenario: 原始运行时或配置

- **WHEN** 未开启选项或服务端只支持 Raw
- **THEN** 控制台继续正确显示 Raw 像素并接受输入

### Requirement: 读取校验和会话隔离

客户端 MUST 校验映射长度、序列号及矩形范围，断开后释放映射。

#### Scenario: 映射不可用

- **WHEN** 共享映射失效、内容越界或读取期间序列发生变化
- **THEN** 客户端停止读取该映射并重新请求完整 Raw 画面
