## ADDED Requirements

### Requirement: Desktop encoding is optional

系统 SHALL 仅在显式开启后台编码且原有 GL 整桌面订阅条件成立时交接 GPU 快照。主线程 MUST 保留协议和显示对象所有权，不执行后台路径的逐帧编码等待。

#### Scenario: Ordinary clients
- **WHEN** 关闭开关、缺少协商、请求局部区域或存在第二个查看端
- **THEN** 维持同步直读或兼容位图路径，离开直读时恢复一次最新桌面

#### Scenario: One eligible viewer
- **WHEN** 唯一全屏订阅者收到持续桌面更新
- **THEN** 编码线程等待可见性信号后才映射，取到对应码流并解除映射后才能复用，连续 GL 期间不做 CPU 原始图读回

### Requirement: Bounded delivery

系统 SHALL 将待编码、已预留、已提交的更新分别管理。预留和在途合计 MUST 不超过二，参考帧按序交付。

#### Scenario: Backpressure and still desktop
- **WHEN** 回执延迟或编码繁忙，最后一次更新后桌面停止变化
- **THEN** 仅合并未提交的桌面内容，保留强刷，完成或释放额度后唤醒并发送最新画面

#### Scenario: Detached generation
- **WHEN** 断线、换尺寸、切换编码或停订发生在取码流期间
- **THEN** 旧结果不可写入当前连接，资源由原线程退役，后续视频重新以 IDR 和参数集开始

#### Scenario: Encoder failure
- **WHEN** 会话建立、GPU 同步、提交或取流失败或过期
- **THEN** 隔离该代并降级，不能等待队列排空或强制释放仍在使用的纹理

### Requirement: Evidence separates timing domains

诊断 SHALL 默认关闭，保留实际路径汇总。验收 MUST 分开报告页面丢帧、画布不同内容、回执、主线程与全部相关线程开销。

#### Scenario: Paired playback
- **WHEN** 评价后台编码对观看效果的影响
- **THEN** 同一构建交错测试同步与后台各至少六次启动，保留每次首播、复播、异常及首秒，并核对实际编解码进程和显存

### Requirement: Direct double-buffer composition

显式启用 evq-double 时，系统 SHALL 把合成结果直接交给后台编码器。合成和编码共用两个纹理，MUST 保留原桌面方向、光标、H.264 参数、协议流控和输出顺序。

#### Scenario: Admitted frame
- **WHEN** 单个全桌面订阅满足异步直读条件，且允许交接
- **THEN** 直接交出当前最终合成纹理及完成信号，不再复制到单独的编码纹理，编码线程等就绪后映射

#### Scenario: New composites while busy
- **WHEN** 已有任务或等待协议额度时出现连续更新
- **THEN** 只在另一张可写纹理上合成最新画面，不能覆盖编码中的纹理，也不能丢掉最新未提交画面

#### Scenario: Forced refresh without damage
- **WHEN** 在没有新合成时收到强刷请求
- **THEN** 前一次编码完成后仍使用原画面，不能交换到过期或未初始化的一侧

#### Scenario: Cancellation while mapped
- **WHEN** 编码过程中出现尺寸切换、停订、超时、断线或第二个查看器
- **THEN** 在可用上下文内利用未占用目标恢复兼容位图，原工作线程结束使用后注销并删除共享纹理，旧结果不能交给新订阅

#### Scenario: Baseline and measurement
- **WHEN** 省略 evq-double 且启用了原异步路径
- **THEN** 保持三槽复制路径，同一构建可以仅切换该选项复测，分别核对直接交接、复制次数、CPU、显存、画布和首秒缺帧

### Requirement: Submit the latest eligible composition immediately

系统 SHALL 允许双缓冲桌面在合成完成时直接交给已有的后台编码线程。开关 MUST 默认关闭。使用原有 H.264 参数、流控及非阻塞输出。

#### Scenario: Composition is ready
- **WHEN** 启用 evq-submit 的单一有效全屏订阅完成合成，工作线程空闲且有输出额度
- **THEN** 同次回调中提交带栅栏的纹理，不在主线程等待编码和取流，不增加逐帧复制

#### Scenario: Deferred final frame
- **WHEN** 后台仍忙、协议额度已满或输出暂不可用，之后桌面静止
- **THEN** 保留最新内容及强制刷新需求，在完成、回执、写就绪或保底刷新时重新检查，不排队积累旧帧

#### Scenario: Incompatible or retired consumer
- **WHEN** 客户端断开、变更订阅、画面换代或出现第二个查看器
- **THEN** 恢复原有取消和位图路径，退役任务不能进入新连接或新尺寸的输出

#### Scenario: Control and dependencies
- **WHEN** 显式启用 evq-submit 却缺少双缓冲或其前置条件
- **THEN** 拒绝启动该配置，关闭 evq-submit 时保留既有双缓冲刷新行为

### Requirement: Separate stall attribution from performance measurement

系统 SHALL 在诊断中标明每次成功交接的触发来源，保留被合并的输入时刻和主循环延迟，并报告有界记录的截断状态。

#### Scenario: Frame gap during playback
- **WHEN** 画布在目标源帧附近出现长间隔
- **THEN** 对齐传输、合成、交接、编码、发送回执和画布，分别报告首播及复播的诊断范围，明确无法确定的上游阶段

#### Scenario: Paired acceptance
- **WHEN** 比较双缓冲原路径和直接提交
- **THEN** 在同一私有程序和隔离机上关闭重型跟踪，按平衡顺序测量内容帧率、首秒缺失、Edge 计数、各相关 CPU 线程、显存及 GPU 路径，保留异常组

### Requirement: Optional incremental desktop upload

系统 SHALL 仅为已验证的单显示 2D 扫描资源提供默认关闭的直接上传。启用时 MUST 以更新编码目标取代原上传及整屏绘制，不得逐帧增加 CPU 整屏复制、GPU 读回或主线程取流等待。

#### Scenario: Disjoint partial transfers

- **WHEN** A 编码中，后续多次变化只改动桌面的不同局部
- **THEN** B 在下一次交接前补齐上次使用以来的已发布变化，保持未变化像素，不能覆盖编码中的 A

#### Scenario: Ownership change

- **WHEN** 发生资源换代、上下文挂接、客户端切换、故障或尺寸变化
- **THEN** 恢复正常扫描输出或走兼容路径，旧代不得污染新图，不依赖已经归还客机的地址

#### Scenario: Disconnect before a pending FLUSH

- **WHEN** 编码器仍占用最后一张已发布纹理，下一笔 TRANSFER 已写入暂存区，且连接在 FLUSH 之前退出
- **THEN** 仅在解除映射后、销毁纹理前读取最后一张已发布的纹理，不得为退出快照重画未发布的像素。若已发布新画面或显示对象已经换代，取消旧代快照。主循环不得在此等待编码线程。

#### Scenario: Isolated comparison

- **WHEN** 比较上传端双缓冲与合成端双缓冲
- **THEN** 在同一构建和启用后台编码的条件下只变更上传选项，核实实际路径和 CPU、显存、帧率、首秒损失
