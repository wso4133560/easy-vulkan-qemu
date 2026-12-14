# WDDM 窗口缓冲区交付实验

此目录配合 ../triton 中的 x64 D3D11 用户态驱动。内核补丁只在单独生成的 viogpu3d 副本中应用。来源是 vgpu3d 24abf2cee71fa129d88e71e4e6283c3de156db88。sources.json 校验每个输入和被修改的输出。phase-lock.patch、timing57.patch 与 phase57.h 对齐此前隔离机的显示时钟。consume.patch 与 window_consumer.inc 实现新协议。普通构建、主显示面翻转和浏览器启动参数不变。

## 构建

在项目根目录的 Ubuntu 环境准备一份新的内核源码树。传给脚本的输出目录必须尚不存在。

~~~sh
python3 -B video/guest/window_present/prepare.py ../vgpu3d temp/queue-test/kmd
~~~

将生成的 kmd 目录完整保留到 Windows 的 temp/queue-test 下。使用 10.0.26100.0 版 Windows SDK 和 WDK、VS 2022 Community 14.44.35207 与 clang-cl。环境变量 EVQ_WDK_ROOT 指向包含 Include 和 Lib 的 WDK 根目录。构建不执行签名、安装或设备重启。

~~~powershell
python -B video/guest/window_present/build.py temp/queue-test
~~~

同一套 UMD 仍用 video/guest/triton/build-umd.sh 生成。只有在隔离机确认两个驱动的版本、签名与清单匹配后才进行配对实验。清单中的用户态和内核态共享结构要完全一致。

## 实验选择

EVQ_WINDOW_BLT 为驱动的进程环境变量。未设置时不进入这些实验。使用 adaptive 作为对照。以下模式都不改变 Edge 的命令行。

- queue 将私有复制请求提交到内核，像素完成后由 DDI 线程通知对应槽位。工作线程不调用运行时。通知只用于唤醒，必须重新检查代次、状态及源数据。内核写完目标才发布 consumed。调用方确认当前代次已消费且解锁成功，之后调用呈现回调。
- queue-delay 为同一路径的图像验收模式，每个槽的前两代在写像素前额外等待 9 ms。不可用于正式计时。
- async 和 async-delay 仅用于诊断系统 Blt 是否真的消费注册源。第一代等待写完。实际消费没有得到确认时停用相应资源的实验，回到原路径。上一代成功不保证系统在窗口遮挡或呈现模式切换后仍执行同一条路径，不能作为发布配置。

承担私有复制的缓冲区不能替代 Windows 的真实消费依赖。事件 90 为提交，97 为尺寸，98 为内核收单，95 为 GPU 围栏，91 紧邻写完标志发布之前，99 为显式通知，93 为调用方确认消费，92 为呈现回调后的 DDI 返回点。94 表示失败或回退，96 记录未完成时的内核路径。回执值 4 和 8 分别表示私有复制无需等待和发生过等待。只有包含整条链的单独诊断记录才能用以下命令分析。

~~~sh
python3 -B video/tools/window_handoff.py temp/queue-test/window.avt
python3 -B video/tests/test_window_handoff.py
~~~

检查器拒绝混合路径、孤立或重复事件、交错代次、异常线程、通知失败和乱序返回。适用于带通知的 queue 和 queue-delay，不用于证明 async 模式安全。普通播放计时关闭记录，不暂停或截屏。

## 生命周期

Lock2 的源映射保留到槽位排空再解除，目标只在本次可写锁期间参与私有复制。每笔内核请求持有两端分配的引用，完成、取消后释放。禁止等待时持有分配锁。用户态 GPU 等待检查期限为 100 ms，内核消费等待为 120 ms，检查回执另有等待窗口。计时阈值不包括排空线程池、阻塞调用和调度开销，不能当作端到端上限。通知事件与已写代次分开，过期通知不能授权复制。测试程序使用可控时钟和内存替身编译同一份内核消费代码，仅模拟上下文以外的依赖。

[Microsoft 对 Present1 的回调约束](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgi1_3_ddi_base_functions) 与 [Lock2 回调说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_lock2cb) 是本实验保留原始线程与映射生命周期的依据。

还可针对已准备的源码运行 CPU 复制测试。脚本核对 viogpu_allocation.cpp、window_consumer.inc 和 window_wire.h 的哈希，提取驱动实际使用的 CanCpuBltTo 和 CpuBltTo 并用 g++ 编译。600 批、每批三个缓冲区按六种完成顺序写同一目标，另外覆盖三个裁剪与错误代次用例。测试使用受控时钟和模拟的驻留内存。它验证复制与拒绝逻辑，不涉及真实的窗口系统调度。

~~~sh
python3 -B video/tests/run_window_copy.py temp/queue-test/kmd temp/queue-test/copy-check
~~~

## Device-local reuse and system tracing

12603 的 pool 在同一 D3D11 设备内共享窗口 Blt 的私有目标。对比基线为 adaptive。两者都走同步交付，pool 不增加内核复制。pool-queue 另复用暂存纹理、工作项、围栏、源和目标，要求逐笔内核消费回执。pool-delay 只用于验收，在每个槽前两代写入前增加 9 ms 等待。均通过 EVQ_WINDOW_BLT 显式选择。未设置时保持原驱动行为。

- 宽、高、格式、通道顺序、轮转索引均要相同。每个设备最多 12 槽，按每槽三份 32 位图像和两个尾部记录保守估算，载荷合计限制为 96 MiB。此值不包括其他缓存、对象和页对齐，不能当作实测显存节省。
- 槽位记录单调代次和数值资源标识，跨资源不保留调用方地址或资源引用。在 presentLock 内租用，回调成功并完成本次交付后才归还。下一次写入仍调用 Windows 的写锁。失败的槽禁止复用或淘汰，设备关闭时统一排空。显式队列另要求前代 written 与 consumed 一致且未被拒绝。
- 事件 100 标明新建、同资源命中或跨资源命中，分别取值 0、1 和 2。115 表示直接路径写入和解锁完毕，113 表示租约归还。101–104、105–108、109–112 在回调前、回调后、下一次取得写锁后读取设备和目标的累计计数，最后一组附在上一代。114 表示探针失败。探针不会转移所有权。没有再次租出的末代没有下一次写锁记录。
- 设备级 Blt、Flip、Render 和其他调用只表示区间内有活动。分配级匹配、生成、复制另行统计。零增量只能说明这些钩子未观察到读取，不代表屏幕没有消费。92 的结束包含后探针和 amortized processing，不能视为 DWM 扫描输出时刻。

~~~sh
python3 -B video/tools/window_pool.py temp/window/diagnostic.avt
python3 -B video/tests/test_window_pool.py
python3 -B video/tools/window_route.py temp/window/diagnostic.avt temp/window/route.csv
~~~

Windows MinGW 构建目标 video_window_pair 和 video_window_route 由测试人员显式启动。前者在无遮挡的 SDR 桌面上创建同设备的两个同尺寸 D3D11 窗口，每次只改一个，连续两次 DwmFlush 后分别检查两个窗口五处颜色。普通运行无需参数。12603 的可选诊断轮仅给该测试程序附加已有的 --type=gpu-process 标记，使驱动初始化采集映射。普通轮不使用标记，诊断轮另外要求 EVQ_AV1_TRACE=1 和宿主采集缓冲区就绪。该测试没有解码器或浏览器依赖。

独立的 video_window_route 从管理员终端接受一个不存在的 CSV 输出路径，打开 62 秒临时图形 ETW 会话。启动测试前等待 EVQ_ROUTE_READY，结束后检查退出状态和丢失计数。它只输出选定的 DxgKrnl、DXGI 事件的编号、时间、进程、线程与路径分类字段。使用原始 QPC 时间匹配相同进程与线程中事件 92 开始到 105 开始的回调范围。分类参考 [PresentMon 的 Blit 处理](https://github.com/GameTechDev/PresentMon/blob/main/PresentData/PresentMonTraceConsumer.cpp) 和 [Microsoft 的 DXGI 呈现流程](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/dxgi-presentation-path)。存在 Blit 事件仍不能确定最后一次读像素的时间。上述诊断均不得并入丢帧统计。

回调区间内恰有一个 Present 及一个 PresentHistory 或 PresentHistoryDetailed 事件时，按 [D3DKMT_PRESENT_MODEL](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmthk/ne-d3dkmthk-_d3dkmt_present_model) 解读 Model。2 表示重定向翻转，3 表示重定向 Blt，7 表示重定向合成。历史令牌与物理翻转事件分别统计。缺少可归属的事件时保留未分类状态。

## Headless refresh control

`headless-refresh.patch` 保存已有隔离机使用的 QEMU 测试模块改动，只在需要复现刷新节奏实验时，在独立 QEMU 源码副本中使用。它不参与 Windows 驱动包构建，不更改默认刷新率。请使用同一版本和构建配置重新生成显示模块，勿将不同版本的模块混装。

实验机的 QEMU 11.1.4 工作树中，`hw/display/virtio-gpu-base.c` 输入 SHA-256 为 `3e473f8e28da6a9fdd63e0d2fa823456e81a6cceb2a0141082c81e20e4719949`。在该副本根目录以 `patch -p1 --fuzz=0 < "$patch"` 应用后应为 `174456c6ce817f571af003eeb6cc1b5d88250ca50608998cbf021826609d6dcf`。重新生成的模块在启动无头测试机时支持以下选项，每次只选一个。

| QEMU 参数 | 用途 |
| --- | --- |
| `-global virtio-gpu-gl-device.x-lab-headless-refresh-millihz=75000` | 75 Hz 对照 |
| `-global virtio-gpu-gl-device.x-lab-headless-refresh-millihz=60000` | 60 Hz 对照 |

选项只设置第一输出的初始刷新率请求。前端的后续显示更新可以覆盖它。重新启动测试客体，在 Windows 中检查实际分辨率、刷新率和 PhaseLockedVSync 状态，在诊断跟踪中另行核对实际 BeginFrame 周期。改变显示频率可能影响桌面和游戏，不应根据单一视频的丢帧率全局切换。
