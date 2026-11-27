# Spec Delta

## Purpose

为 Windows 本地用户提供一个统一、可观察且可恢复的 QEMU 虚拟机管理界面，覆盖多个虚拟机配置、运行控制、客户机画面、存储快照、日志诊断和 Vulkan 后端证据，并保护基础镜像和已有实验配置。

## ADDED Requirements

### Requirement: 管理本地虚拟机配置

系统 SHALL 提供虚拟机配置列表，并允许用户创建、编辑、复制、选择和删除本地虚拟机配置。每个配置 SHALL 保存唯一标识、显示名称、QEMU/qemu-img 路径、基础镜像、overlay 路径、CPU、内存、磁盘、网络、显示、固件、启动顺序、QMP 和额外参数。配置保存 SHALL 使用版本号，以便后续迁移；正在运行的配置 SHALL 不能被删除。

#### Scenario: 创建并选择虚拟机

- **WHEN** 用户填写唯一名称和有效的 QEMU、镜像及资源配置并保存
- **THEN** 系统 SHALL 持久化该配置，将其加入列表，并在主界面显示其当前状态为“已停止”

#### Scenario: 复制虚拟机配置

- **WHEN** 用户复制一个已有配置并为副本输入新的名称或磁盘路径
- **THEN** 系统 SHALL 创建独立配置，保留可复制的设备和 Vulkan 预设，但不得让两个配置默认写入同一个可写 overlay

#### Scenario: 删除运行中的虚拟机

- **WHEN** 用户尝试删除状态为运行中、暂停中或停止中的配置
- **THEN** 系统 SHALL 拒绝删除并提示先完成停止操作

### Requirement: 配置、校验并生成虚拟机启动参数

系统 SHALL 提供按页面组织的基础、硬件、磁盘、网络、显示和启动配置，并在启动前校验路径、资源范围、磁盘冲突、端口冲突和互斥参数。系统 SHALL 展示最终参数摘要，并 SHALL 将核心参数作为独立参数传递，禁止额外参数覆盖受保护的设备、磁盘、显示和资源设置。

#### Scenario: 配置校验失败

- **WHEN** 必需的 QEMU 或镜像路径不存在，资源值无效，或端口、overlay 与基础镜像冲突
- **THEN** 系统 SHALL 阻止启动，标出具体字段和修正原因，并保留用户输入

#### Scenario: 启用 Vulkan gfxstream 预设

- **WHEN** 用户启用 Vulkan 预设并通过配置校验
- **THEN** 系统 SHALL 在参数摘要中显示 WHPX、virtio-gpu-rutabaga-pci、gfxstream-vulkan、WSI 模式和 hostmem，并允许用户追加非冲突参数

#### Scenario: 修改已运行配置

- **WHEN** 虚拟机正在运行且用户打开会改变 QEMU 命令行的配置页面
- **THEN** 系统 SHALL 将该页面设为只读或要求先停止虚拟机，并说明当前运行实例使用的参数不会被隐式改变

### Requirement: 管理虚拟机生命周期和 QMP 控制

系统 SHALL 为每个虚拟机显示“已停止、启动中、运行中、暂停中、停止中、错误或未知”状态，并提供启动、优雅关机、强制停止、暂停、恢复和重置操作。系统 SHALL 使用 QMP 能力检测来启用可用操作；QMP 不可用时 SHALL 明确显示原因，不得把进程存在误报为客户机已就绪。

#### Scenario: 启动并进入运行状态

- **WHEN** 用户选择有效配置并点击启动
- **THEN** 系统 SHALL 创建或复用所选 overlay，启动 QEMU，连接 QMP，并按进程、QMP 和客户机事件分别更新状态

#### Scenario: 优雅关机超时

- **WHEN** 用户点击优雅关机且客户机在配置的等待时间内没有停止
- **THEN** 系统 SHALL 显示超时和强制停止选项，只有用户确认后才终止进程

#### Scenario: 暂停和恢复

- **WHEN** 虚拟机运行中且 QMP 报告支持暂停
- **THEN** 点击暂停 SHALL 发送 QMP 暂停操作并显示“暂停中”直到收到确认，点击恢复 SHALL 以同样方式恢复并更新状态

#### Scenario: QMP 连接失败

- **WHEN** QEMU 进程存在但 QMP 握手或能力查询失败
- **THEN** 系统 SHALL 保留进程日志，标记控制操作不可用，并允许用户查看连接错误和重新连接

### Requirement: 提供客户机显示和串口控制台入口

系统 SHALL 允许用户为每个配置选择原生显示、VNC/noVNC 或无窗口输出，并提供串口日志入口。启动 VNC/noVNC 时 SHALL 自动分配或校验本地端口，显示连接地址和连接状态，并提供打开客户机画面的操作；显示服务不可用时 SHALL 给出可操作错误。

#### Scenario: 打开运行中的 Windows 画面

- **WHEN** 虚拟机启用 VNC/noVNC 且 QEMU 与显示代理均已就绪
- **THEN** 系统 SHALL 在控制台页面显示连接状态、访问地址和“打开画面”操作，打开后用户可看到客户机画面

#### Scenario: VNC 端口冲突

- **WHEN** 配置的 VNC 或 noVNC 端口已被其他进程占用
- **THEN** 系统 SHALL 阻止显示服务启动，指出冲突端口，并允许重新分配端口后重试

#### Scenario: 无窗口 Vulkan 模式

- **WHEN** 用户选择 surfaceless Vulkan 模式
- **THEN** 系统 SHALL 明确显示该模式没有桌面画面，并将 Vulkan 后端状态与客户机显示状态分开

### Requirement: 管理 overlay、磁盘和快照

系统 SHALL 在启动前创建或复用 disposable overlay，并 SHALL 保护基础镜像不被写入。系统 SHALL 展示磁盘链路和占用情况，并提供创建、恢复、删除快照及导出快照元数据的操作；所有会丢失客户机写入的操作 SHALL 要求明确确认，运行状态不支持的操作 SHALL 被禁用并说明原因。

#### Scenario: 首次启动创建 overlay

- **WHEN** 选择的 overlay 不存在且用户确认启动
- **THEN** 系统 SHALL 创建以基础镜像为 backing file 的 qcow2 overlay，显示创建结果，并将其作为本次运行磁盘

#### Scenario: 恢复快照

- **WHEN** 用户选择一个有效快照并确认恢复
- **THEN** 系统 SHALL 在满足运行状态和磁盘格式约束时恢复快照，刷新磁盘链路和客户机状态，并记录操作结果

#### Scenario: 保护基础镜像

- **WHEN** 用户尝试把基础镜像设置为可写目标或删除仍被 overlay 引用的基础镜像
- **THEN** 系统 SHALL 拒绝操作并说明引用关系，不得修改或删除基础镜像

### Requirement: 展示资源、后端和 Vulkan 执行证据

系统 SHALL 提供实时或最近一次采样的 QEMU PID、CPU、内存、磁盘、网络和显示状态。Vulkan 状态 SHALL 至少区分参数已生成、QEMU 运行、gfxstream 已初始化、guest Vulkan 操作完成和宿主 GPU Engine 采样完成；未采集的证据 SHALL 显示为“待验证”或“未知”。

#### Scenario: 仅 QEMU 进程运行

- **WHEN** QEMU 进程正在运行但没有 gfxstream 初始化或 guest/GPU Engine 证据
- **THEN** 系统 SHALL 显示进程运行和资源数据，同时将 Vulkan 执行证据标记为待验证

#### Scenario: 完成宿主 GPU 采样

- **WHEN** guest Vulkan 操作成功且采样器在对应 QEMU PID 上记录带时间戳的 GPU Engine 数据
- **THEN** 系统 SHALL 显示证据来源、采样窗口和原始记录入口，不得把单个引擎值自动表述为整卡利用率

#### Scenario: 进程退出

- **WHEN** QEMU 进程退出或异常终止
- **THEN** 系统 SHALL 停止采样，保留退出码、最后状态和日志，并将显示、QMP 与 Vulkan 状态标记为已停止或未知

### Requirement: 集中查看、筛选和导出诊断信息

系统 SHALL 集中显示 QEMU stdout、stderr、QMP 事件、显示代理和资源采样日志，并允许按来源、时间和严重级别筛选、复制和导出。日志 SHALL 关联虚拟机配置和运行实例，且清理日志不得删除磁盘、快照或配置。

#### Scenario: 定位启动失败

- **WHEN** QEMU 启动失败或很快以非零退出码结束
- **THEN** 系统 SHALL 在诊断页面展示错误来源、退出码、启动参数摘要和相关 stderr，并提供重新配置入口

#### Scenario: 导出一次运行记录

- **WHEN** 用户选择一个已结束的运行实例并点击导出
- **THEN** 系统 SHALL 生成包含配置摘要、时间线、日志和 Vulkan 证据索引的文件，并提示未验证项目

### Requirement: 兼容已有启动器配置并限制本地管理范围

系统 SHALL 能够导入当前启动器使用的 QEMU、qemu-img、基础镜像、overlay、CPU、内存、Vulkan 预设和额外参数，并在迁移前备份原配置。系统 SHALL 将本次管理范围限制为本机 QEMU 进程和本地文件，不得默认连接远程主机或修改第三方 QEMU 子模块。

#### Scenario: 导入现有配置

- **WHEN** 用户首次运行新版管理器且检测到旧版启动器配置
- **THEN** 系统 SHALL 提供导入预览，保留原 overlay 路径和 Vulkan 参数，并在导入后创建一个可编辑的虚拟机配置

#### Scenario: 启动远程管理

- **WHEN** 用户输入远程地址或要求连接远程 QEMU
- **THEN** 系统 SHALL 显示当前版本仅支持本地管理，并不建立远程连接
