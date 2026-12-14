## ADDED Requirements

### Requirement: Independent timing measurements

系统 SHALL 保留原有 CPU 模式，并按需开启客体参考时钟。分析器 MUST 排除没有唯一关联的视频期限，区分采样和实际扫描。

#### Scenario: Ambiguous refresh event

- **WHEN** 两个刷新源事件产生相同的视频期限
- **THEN** 分析器不将该视频更新归给任一事件

#### Scenario: Unchanged virtual machine

- **WHEN** 启动命令未请求参考时钟
- **THEN** 沿用原有 host CPU 参数

### Requirement: Complete current picture

实验性窗口回读 SHALL 在交给 KMD 前完成当前有效矩形的复制，MUST 保留格式和步幅约束，禁止暴露缓存的其余内容。

#### Scenario: Window gets smaller

- **WHEN** 既有暂存纹理的格式匹配且可以覆盖缩小后的图像
- **THEN** 可复用该暂存纹理，仅复制当前宽高内的字节，保留目标槽归属

#### Scenario: Paused playback

- **WHEN** 在视频暂停后没有后续呈现调用
- **THEN** 已提交的最后一张图像不依赖后续调用才完成复制

### Requirement: Separate diagnostics from acceptance

验收 SHALL 使用相同的 720p AV1 样片，独立保存诊断、图像和无插桩测试数据。

#### Scenario: Ended playback

- **WHEN** 一轮 60 秒播放结束
- **THEN** 保存浏览器帧数、丢帧、首帧回调、分段统计及对应的宿主解码活动

### Requirement: Isolated startup mitigation

实验启动入口 SHALL 在独立 Edge 资料中选择播放参数，不得修改系统策略或日常浏览器配置。调度分析 SHALL 区分线程等待和唤醒后排队。

#### Scenario: Unobserved ready event

- **WHEN** 一次阻塞切出后缺少可配对的就绪事件
- **THEN** 不将整段间隔计作已就绪排队时间

#### Scenario: Composited NV12 playback

- **WHEN** 浏览器选择 NV12 平面合成
- **THEN** 单独验证主机进程的解码活动、平面读取和暂停图像，不能以 VideoProcessor 调用次数为唯一判据

### Requirement: Bounded NV12 plane storage

启用按层复用后，单层平面读取 SHALL 保留原数组层索引，逻辑分配预算不得超过 24 MiB。未选择该模式或不满足条件时 SHALL 保留原策略。

#### Scenario: A bound layer is rewritten

- **WHEN** 解码更新了已绑定的 Y 或 UV 所在层，应用未重新绑定
- **THEN** 读取者应看到本次解码内容，其他层不受影响

#### Scenario: Ordinary browser launch

- **WHEN** 客体使用普通 Edge 入口
- **THEN** 分开验证驱动环境、实际后端和浏览器丢帧，不依赖启动命令推断当前进程使用的解码器

### Requirement: Current-frame window readback

窗口 Blt 优化 SHALL 只读取本次提交的图像并在回调前完成当前帧的复制和解映射。共享源、主显示面、多采样及不兼容的资源 SHALL 使用既有路径。

#### Scenario: Eligible private source

- **WHEN** 启用直接读取，窗口 Blt 的私有后缓冲和辅助纹理均为单采样、单层、单级，且格式和宽高一致
- **THEN** 允许从私有源读取，保留原有内核分配和运行时回调。若读取未成功，进入既有路径前须重新填充辅助纹理。

#### Scenario: Transfer submission

- **WHEN** 实验模式在发出复制后提前提交命令
- **THEN** 实际映射、运行时锁定与复制的耗时应能分开检查，不得把重叠区间相加或用前一帧替代当次结果。

#### Scenario: Default profile

- **WHEN** 记录普通 Edge 首播指标
- **THEN** 浏览器命令只包含可执行文件和本地网址。单独记录驱动配置、旧进程及实际后端，排除追踪和暂停截图的轮次。

#### Scenario: Prepared buffer ownership

- **WHEN** 实验设备为窗口交换链提前创建共享后缓冲
- **THEN** 只能使用从未向外发布且完整描述符匹配的纹理。准备失败或进行中时不得阻塞当前创建。每个设备只保留一个候选，且不得复用已提交的内核句柄。

#### Scenario: Video conversion warm-up

- **WHEN** 首次解码后选择提前执行离屏转换
- **THEN** 只读取已发布且受完成信号保护的私有解码层，输出不可进入实际呈现，转换失败不得覆盖解码结果。正式计时仍保留首次播放和复播的全部帧。

### Requirement: Independent video pipeline preparation

系统 SHALL 在原有接口之外提供可选的、与输入资源无关的管线准备。准备不得读取解码内容或提交占位帧。

#### Scenario: Optional interface unavailable

- **WHEN** 准备时缺少新接口或图形管线创建失败
- **THEN** 系统 MUST 保持原有解码会话与可见帧不变，允许在需要转换时执行原有延迟初始化

#### Scenario: Real input first use

- **WHEN** 真实视频输入在管线准备后首次到达
- **THEN** 仍按真实图像与数组层创建绑定，遵守解码完成信号，不额外提交预热绘制

#### Scenario: Independent allocation hint

- **WHEN** 提前创建采样数组失败或不符合原有容量上限
- **THEN** 系统 MUST 保留延迟创建和单层回退能力，不得提前读取图像

### Requirement: Reproducible first play and handoff measurements

分析器 SHALL 单独统计进程首播、复播和带插桩的诊断，独立报告启动延迟、帧回调间隔和浏览器质量计数。

#### Scenario: Cadence threshold

- **WHEN** 对同一短片验收至少十次独立启动
- **THEN** 仅当未舍入的首播总丢帧率低于 1% 且所有首秒相邻帧回调间隔均不超过 80 毫秒时才通过节奏指标。完整验收还须核对解码后端和独立画面证据

#### Scenario: Ambiguous shared resource timing

- **WHEN** 相同尺寸的多个后缓冲同时创建，或子事件跨线程、不完整、重复或重叠
- **THEN** 分析器 MUST 按唯一进程和创建编号匹配，拒绝无法准确归属的分段。不得把嵌套的呈现与 Map 耗时相加

### Requirement: Independent window candidates and current-frame consumption

系统 SHALL 在双槽实验中只转移未向应用发布过的纹理，并在窗口复制返回前完成当前帧的交付。

#### Scenario: Concurrent requests for a window and a child surface

- **WHEN** 两个符合条件的共享描述符交错到达
- **THEN** 每设备最多保留两个候选，每个候选逻辑负载不超过 8 MiB。系统 MUST 按完整描述符匹配，创建中不可替换，未准备好时立即回到普通创建。已消费纹理不得再进入候选池。

#### Scenario: Late or unsupported completion signal

- **WHEN** GPU 复制后未取得完成信号、信号尚未到达、设备移除或非阻塞映射未完成
- **THEN** 系统 MUST 以实际映射成功作为可读条件。必要时等待当前帧或报告失败。不得复用先前画面、提前提交、传出映射指针或向 Windows 传递内部 DXVK 信号。

#### Scenario: Geometry is unavailable before DirectComposition switches

- **WHEN** 可选几何提示在亮度平面绑定时取得无效区域、超预算区域或比例不符的区域
- **THEN** 系统 MUST 跳过该提示。每设备最多检查 12 次，只能提交一次双槽候选，并在正式申请时重新按完整描述符校验。

#### Scenario: A small surface is presented during the switch

- **WHEN** 切换窗口内同时出现窗口、视频和较小表面的呈现
- **THEN** 分析器 MUST 通过调用线程中的唯一提交识别表面，校验进程、序号、资源、尺寸、读回顺序和复制字节数。只计入窗口内的时间。映射和复制是呈现的子区间，不能重复累加。存在歧义时标记未匹配。

### Requirement: Calibrated small surface readback

系统 SHALL 在隔离构建中区分提交前等待、从提交到 GPU 复制前的区间、GPU 复制窗口和映射返回。分析器 MUST 在时钟锚点无效、目标歧义或丢失记录时拒绝输出确定结论。

#### Scenario: Delayed publication

- **WHEN** 诊断事件记录了更早的命令线程活动
- **THEN** 只用普通即时发布的事件估算宿主与客体的时钟偏移，排除所有追溯记录

#### Scenario: Two pipeline libraries compile together

- **WHEN** 顶点和片段着色器库正在后台并行编译，命令线程依次获取库句柄
- **THEN** 只在命令线程上根据包含关系归类锁等待，各段裁剪到 Map 窗口，不重复累加后台编译

#### Scenario: Overlapping GPU commands

- **WHEN** 采集带屏障和不带附加屏障的时间戳
- **THEN** 分组报告，标明提交到复制前时间包含提交及前序工作，保留当前帧完成约束

### Requirement: Bounded per-device graphics library preparation

系统 SHALL 在显式选择的实验构建中支持提前提交一对图形着色器。缺少本地输入或未开启选项时 MUST 保留原注册时机。预建内容不得替换不同键的应用着色器。

#### Scenario: Start the video path twice

- **WHEN** 同一设备多次请求视频准备，且加载了匹配的本机配置
- **THEN** 仅首次准备提交预建。early 模式复用编译请求，首次绑定不再重复排队

#### Scenario: Publish a ready device lifetime handle

- **WHEN** 在 early 模式成功创建无需跟踪引用生命周期的选中库
- **THEN** 在向其他线程发布就绪状态前写完句柄和链接标志。未成功、仍在编译或要求引用计数的分支只走原有加锁路径

#### Scenario: Evaluate the ordinary Edge window

- **WHEN** 通过命令线程计时验证库命中后评估浏览器
- **THEN** 用去除内部计时的构建，关闭追踪、截图与暂停，仅向浏览器传入页面 URL。分别报告交错首播与同一进程复播的网页丢帧数据

### Requirement: Correlate Edge frame selection with presentation waits

系统 SHALL 对 25 fps 样片中连续缺少两张图像的现象，分开报告已解码帧到达、播放选帧和窗口呈现。不得将网页丢帧读数的采样时刻直接当作丢帧发生时刻。

#### Scenario: A later frame is selected

- **WHEN** 同一次播放中，同一合成线程选择的相邻媒体时间戳相距 120 ms
- **THEN** 检查中间两帧的唯一解码通知、实际选出的渲染帧、相邻呈现期限和独立丢帧通知。缺少交叉证据时只保留候选事件

#### Scenario: The window is waiting for its current frame

- **WHEN** 已对齐浏览器时间标记和驱动性能计数器
- **THEN** 限定同一 GPU 进程，按视频和外窗的实际尺寸裁切、合并映射等待区间，单独保留外层呈现。不得将嵌套时间相加或将追踪缺失视为零开销

#### Scenario: A scheduling alternative is evaluated

- **WHEN** 比较宿主调度设置
- **THEN** 两组使用相同客体、驱动、正常用户资料和样片，分离带诊断的记录与无追踪正式结果。不得复用前一帧、跳过当前帧交付或静默修改日常虚拟机设置

### Requirement: Keep host cache and page readback measurements separate

系统 SHALL 仅在显式启用时给本次虚拟机进程设置专用的宿主着色器缓存。以实际浏览器复测判断收益，单独记录网页处理读回与窗口呈现。

#### Scenario: The cache directory is missing or unsuitable

- **WHEN** 用户显式要求使用私有缓存
- **THEN** 试运行仅显示配置。真正启动时创建或复用当前用户所有的 0700 目录，拒绝符号链接和权限不匹配的目录。缺省启动不改变已有环境

#### Scenario: The page requests pixels during playback

- **WHEN** 诊断记录到浏览器页面读回
- **THEN** 记录同线程的页面分析上下文、唯一的 GPU 主线程读回和窗口映射交集，保留无丢帧事件和缺失项。不得把线程挂起时间直接计作硬件执行或用缓存尺寸推断命中率

### Requirement: Partition the browser pixel readback

系统 SHALL 将浏览器 ARGB 读回、临时纹理创建、复制提交、设备执行和映射后区间分开统计。正式播放使用关闭探针的同一浏览器和样片。

#### Scenario: An ambiguous or incomplete staging readback

- **WHEN** 进程、线程、资源编号、时钟样本、图像尺寸或 GPU 复制不能唯一对应
- **THEN** 拒绝给出该读回分段，不把映射后区间直接等同于格式转换耗时

#### Scenario: The optional texture is not ready

- **WHEN** 预创建未完成、设备受限、纹理已有初始数据或描述符不匹配
- **THEN** 继续按原路径创建，不等待预创建任务，也不交付旧内容。每设备至多预留一张初始纹理，销毁前取消定时器并回收资源

#### Scenario: A long composition stall occurs during replay

- **WHEN** 某次复播出现明显异常
- **THEN** 保留原始丢帧数，单列诊断和正式结果，对照提交墙钟、线程 CPU、解码与宿主时间，不因单轮异常推断因果

### Requirement: Attribute window waits and preserve current-frame ownership

系统 SHALL 将浏览器窗口提交内的 Map、行复制、回调锁和运行时呈现回调分开度量。可选的提前提交和完成通知等待策略 MUST 保持当前帧可见性和原有资源生命周期。

#### Scenario: The map runs on a worker

- **WHEN** 窗口复制由应用线程提交，工作线程完成 Map 和行复制
- **THEN** 以进程、资源、序号和唯一外层 Present 绑定工作。单独校准设备复制区间并拒绝无法唯一匹配的标记，不把工作线程的等待重复计入提交

#### Scenario: Commands are published ahead of the readback

- **WHEN** 像素着色器新绑定视频平面并启用提前提交实验
- **THEN** 仅在原设备上下文的首次相关绘制结束时提交一次。保持当前帧写入完成与解锁约束，不允许以旧帧代替或在缺少消费者完成依赖时提前返回

#### Scenario: The caller opts into shorter completion waits

- **WHEN** 进程启用早期围栏或信号量等待实验
- **THEN** 仅缩短对应休眠请求。不改变其他原因、长期等待、超时和设备错误的语义。实际改善按独立无追踪首播与复播判定

### Requirement: Window buffers have independent completion signals

启用逐缓冲区同步时，窗口 Blt 生产者和发布者 SHALL 使用相同的资源流标识、环槽和代次。用户态 GPU 复制信号不能代替当前像素写入完成信号。

#### Scenario: A delayed producer finishes on another buffer

- **WHEN** 其他缓冲区、旧代次或已取消的生产者给出完成信号
- **THEN** 当前缓冲区不得凭该信号发布。当前代次须在 Map 成功、目标写入、Unmap 和运行时解锁成功后才可交付并推进环槽

#### Scenario: A buffer is retired or a handoff fails

- **WHEN** 缓冲区变更尺寸、释放、等待超时、设备移除或无法写入
- **THEN** 在复用或释放前结束相关生产者访问，拒绝无效回执。若改走兼容路径则仍要生成当前帧，禁止借用前一帧

#### Scenario: Compare the same driver with and without per-buffer signals

- **WHEN** 按交错顺序测试同一段 720p AV1 样片
- **THEN** 用未附加浏览器开关的 Edge 分别统计首播和复播，逐帧回执与图像对照另行运行。不得将仪器开销或暂停时间计入正式丢帧率

### Requirement: Validate the actual kernel consumer before early window handoff

系统 SHALL 区分提交成功、像素就绪、内核消费成功和窗口 Present 返回。每个回执 MUST 只对应一个已认领的资源流、槽位和代次。除显式选择的窗口实验外，系统 SHALL 保持原有呈现方式。

#### Scenario: A late writer or stale notification reaches the kernel

- **WHEN** 生产者尚未完成、回执属于另一槽或代次、目标已接收更新提交，或请求已取消
- **THEN** 内核不得使用旧像素完成当前提交。等待期间释放分配锁，超时和异常不得产生当前代次的成功回执或提前复用源

#### Scenario: A private copy succeeds without a verified system consumer

- **WHEN** 私有队列可以立即接单，但没有证据证明系统对该窗口的读取也受完成信号约束
- **THEN** 驱动 SHALL 等待当前代次消费成功且目标解锁再调用窗口呈现回调。对照报告 MUST 将提前入队和真正提前返回分开计数

#### Scenario: Check image order independently of playback counters

- **WHEN** 验收首播与复播
- **THEN** 计时轮 SHALL 使用同一份 720p AV1 文件、仅传入网址的 Edge 和均衡交错顺序。其他诊断轮分别记录延迟写入、帧号匹配与连续画面采样范围。没有同时观测到提前返回和匹配消费的轮次不能用于宣称提前返回安全

### Requirement: Reuse only released compatible window targets

系统 SHALL 将可选复用限制在同一设备上宽高、格式、通道顺序和轮转位置相同的私有目标。复用 MUST 保留运行时可写锁、流与代次检查、失败隔离和容量上限。应用资源关闭不得释放仍由设备持有的池目标。

#### Scenario: Two resources use compatible targets

- **WHEN** 两个不同资源交替租用同一兼容槽
- **THEN** 系统 SHALL 保持流标识，推进代次，验证前代已经归还并且本代目标写入成功，使用独立图像观察检查两个窗口的内容

#### Scenario: A failed or busy lease reaches capacity

- **WHEN** 上一代仍繁忙、回调失败、解锁失败或所需回执缺失
- **THEN** 系统 MUST 禁止借出或淘汰该槽，无法分配其他安全槽时保持同步兼容路径

#### Scenario: Classify the actual system path

- **WHEN** 诊断轮观察到私有复制收单、内核回执或 Windows 图形事件
- **THEN** 系统 SHALL 区分生产完成、回调返回、私有复制完成与系统实际读取。无法建立系统消费者对同代写入的依赖时 MUST 保留写完后交付并将提前返回验收列为未完成

### Requirement: Verify Windows visibility separately from producer completion

系统 SHALL 在独立诊断中区分应用返回、驱动回调返回、生产完成、历史完成及 DWM 可见结果。诊断不得依赖应用程序名称、分辨率或视频编码来选择同步策略。

#### Scenario: A history token is reused or lacks a surface identity

- **WHEN** 跟踪记录复用令牌值，或者 Composition 没有唯一的表面标识
- **THEN** 校验器 SHALL 按生存期匹配，拒绝重叠和缺失的回调，禁止把邻近轮询、历史通知或私有复制回执当作纹理读取时刻

#### Scenario: A delayed producer publishes a new rectangle

- **WHEN** 测试在同一提交上下文使用等待并让应用在本代写入前返回
- **THEN** 验收 SHALL 逐代验证真实 GPU 源的测试色、写回、通知顺序和可见像素。无等待对照必须能检测未完成的内容。开启等待时保留上一完整帧可接受，完成并显示后不得回退、串窗或显示过渡色

#### Scenario: An atlas also contains previously published pixels

- **WHEN** 相邻图像和更新区域共用分配
- **THEN** 系统 MUST 限定本次允许写入的区域，无法证明区域独占时保持同步交付。诊断功能 MUST 从普通构建中排除

### Requirement: Publish an unmodified GPU source with bounded generations

系统 SHALL 在显式选择的窗口路径上只交付满足条件的共享源，并将 GPU 写入完成与窗口消费者的等待建立在相同代次。不能通过应用名称、视频格式、分辨率或先前内容选择快速路径。

#### Scenario: The real producer has outstanding GPU writes

- **WHEN** 当前帧使用无伴随副本的受支持共享纹理
- **THEN** 驱动 MUST 在写入后排入同代信号，在同一提交上下文安排等待或先确认完成。不得在交付后向图像补写或把超时记作就绪

#### Scenario: Updates overlap or a resource is replaced

- **WHEN** 在途槽与待登记区域共享图像或内核分配，或者窗口正重建
- **THEN** 系统 SHALL 保留在途源的引用，缺少范围时按全幅处理，在相交代次尚未完成通知及回调时禁止复用该槽。不得将生产完成当作读者释放

#### Scenario: Compare timing without diagnostic work

- **WHEN** 评估共享源交付和异步等待的收益
- **THEN** 验收 SHALL 分离图像诊断和性能测试，使用同驱动三条路径、平衡顺序、独立进程首播及同页复播。必须报告各轮数据、样本量与解码活动，不以回调缩短代替丢帧改善

### Requirement: Prepare first-use resources without reusing published pixels

实验路径 SHALL 分别控制解码平面与窗口纹理的后台准备，禁用时保留原先的创建和呈现路径。

#### Scenario: More than one view is created for a decoder output

- **WHEN** 在支持多线程的设备上为同一有效读取器并发创建多个采样视图
- **THEN** 系统 MUST 至多提交一次后台数组创建，首次绑定和最后释放必须先回收工作，无法提前准备时仍能按需创建

#### Scenario: A window extent changes during presentation

- **WHEN** 新的共享资源请求到达时已有候选、候选仍在生成或描述发生改变
- **THEN** 系统 SHALL 仅使用完整描述匹配的未发布纹理，不等待尚未完成的候选。禁止复用已交付给系统的图像

#### Scenario: Delayed selection precedes a skip

- **WHEN** 观察到连续两帧没有入选
- **THEN** 验收 SHALL 记录解码提前量、选帧时间和相邻两次间隔，禁止跨进程、线程或播放拼接。正式丢帧率 MUST 取自独立关闭插桩的播放

### Requirement: Link Viz acknowledgements to actual frame choices

工具 SHALL 仅使用同一次播放中可验证的发送、回执及帧时钟关系，区分回执前的等待与恢复发帧后的分派延迟。

#### Scenario: GPU busy while vertical sync continues

- **WHEN** Viz 记录待完成交换已达到上限，垂直同步任务仍然运行
- **THEN** 工具 MUST 统计未包含新 BeginFrame 的任务，按唯一标识匹配交换并按期限匹配选帧。重复、缺失或跨线程错误的记录不可用于确认直接关联

#### Scenario: A candidate frame may already be late

- **WHEN** 由网页时钟推算选帧目标时刻
- **THEN** 工具 SHALL 拒绝跨暂停、跳转或无有效相邻采样的估计。验收 MUST 单列正常帧、反例及未能校准的事件

### Requirement: Bound host ring latency experiments

宿主 SHALL 默认使用原有等待策略。短等待实验不得改变命令顺序、信号条件或空闲通知。

#### Scenario: Bursty producer becomes idle

- **WHEN** 生产者短暂连续提交后停止工作
- **THEN** 实验策略 MUST 同时限制延长期限和重试次数，空闲后清除状态。验收 SHALL 同时检查输出、播放质量和 CPU 成本

### Requirement: Reuse only unpublished window successors

新路径 SHALL 在设备内按完整纹理描述符复用未注册的空白窗口资源，最多两个槽。普通模式、单线程设备、不支持的形状、带初始数据的资源 MUST 保留原路径。

#### Scenario: New window sizes alternate while creation is pending

- **WHEN** 请求的描述符已在后台创建、命中缓存或两槽都忙
- **THEN** 调用线程 MUST 不等待后台分配。取得就绪图像时只移交一次所有权，未就绪时走同步创建。同一描述符不得同时发起两次后台准备，已发布的纹理不得返回池中

### Requirement: Synchronous GPU publication with a completion event

同步窗口呈现可在显式选择后使用每槽独占的提交完成事件，SHALL 保持对外可观察的同步边界。

#### Scenario: A completion is late or the device has failed

- **WHEN** 等待的代次不符、事件超时或者设备失效
- **THEN** 该次提交 MUST 不得报告成功。尚未消费的事件不得被新一代复用，迟到的通知不得使后续帧提前交付

#### Scenario: Compare resource and synchronization policies

- **WHEN** 评估两项独立策略及组合
- **THEN** 验收 SHALL 分别记录实际命中、同步完成、参考画面和默认浏览器丢帧，并把带诊断或暂停截图的轮次排除在正式计时之外

### Requirement: Correlate display timing and media decisions

播放测量 SHALL 在同一客体性能计数器时间轴上关联内核定时器、垂直同步通知、Viz 帧时间与视频选帧。跨层没有共同标识时必须标注关联限制。

#### Scenario: VSync evidence is incomplete or ambiguous

- **WHEN** 捕获存在丢失、显示钟发生切换或一个通知对应多个候选帧
- **THEN** 分析器 MUST 拒绝不连续的时钟记录或将歧义样本标为未匹配，保留覆盖率，不得按最近时间强行分派或据此认定物理扫描完成

#### Scenario: Separate a scheduled frame from a delayed selection

- **WHEN** 能唯一关联相邻两次选帧所用的显示通知
- **THEN** 输出 SHALL 区分目标间隔、定时器迟到、翻转线程唤醒、通知前处理、浏览器采样相位和选帧调度，并独立列出媒体时间戳与选帧截止时间的变化

### Requirement: Object-bound window export preparation

窗口后台准备 SHALL 仅在显式启用时为尚未发布的后继纹理查询布局，不得凭尺寸借用另一图像的行跨度或偏移。

#### Scenario: Worker result cannot be used

- **WHEN** 未命中、查询失败、行跨度无效或对象不一致
- **THEN** 驱动 MUST 走原有前台布局查询。后台任务不得调用 WDDM 分配与驻留回调，不得改变发布前的等待条件

#### Scenario: Attribute export and residency time

- **WHEN** 对比不同资源准备策略
- **THEN** 工具 SHALL 按进程和窗口序号分别校验共享句柄、资源查询与打开、布局查询、注册、驻留请求和分页等待，拒绝重复消费或错误嵌套，防止将子调用重复计入总耗时
