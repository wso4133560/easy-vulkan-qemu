# 窗口和页面像素读回计时

此目录保存可选诊断和实验补丁。正式构建不会应用它们。不要用带探针的帧率替代无插桩首播结果。读回完成前不得交付旧帧。

## 构建顺序

1. 宿主使用本项目的 virglrenderer 实验树，基线提交 add87c05362359bf4d82067f2e9e37cd8705dc63。先按 digests.json 核对输入文件内容，摘要基于 LF 换行的 UTF-8 文本。对副本应用 virgl-clock.patch，成对重建并加载 libvirglrenderer 和 virgl_render_server。保留 vkr_object 作为首成员。要求设备支持 KHR 校准时间戳、DEVICE 与 CLOCK_MONOTONIC 时间域、64 位队列时间戳。
2. 12587 使用原有 D3D11 客体。根据 guest/dxvk/README.md 准备好本项目的 DXVK 3.1.1 树。在它的副本上应用 dxvk-clock.patch，同时在 video 副本上应用 triton-clock.patch，得到 12588 的诊断源码。若要跟踪管线库，在上述两棵副本上分别叠加 dxvk-library.patch 和 triton-library.patch，得到 12589 的诊断源码。各补丁均用 patch -p1 --fuzz=0，先做 --dry-run。重建 x64 DXVK 和 Triton，保持内核文件不变。仅限隔离实验机。
3. Linux 从 video 构建启用 BUILD_TESTING 的 video_venus_clock，或用 cc -std=c11 -O2 tools/venus_clock.c -o video_venus_clock。只读观察器须在 EVQAVT01 启用前启动，关闭该轮追踪后结束。超时、溢出或计数回退均须废弃该轮。

## 采集

宿主在渲染服务环境设置 EVQ_COPY_CLOCK=1。值 2 会在复制前插入 ALL_COMMANDS 执行屏障，仅作独立对照。设置 EVQ_COPY_CLOCK_SERIAL_FILE 后，启动设备时该文件是否存在决定屏障开关。每设备最多 16 组，限一次性主命令缓冲。读回只配对单区域 32×32×1 的 ImageToBuffer 或 ImageToBuffer2。提交后至少 30 ms 再查询，不发起等待。

Windows 的实验环境采用 EVQ_AV1_BACKEND=venus、EVQ_AV1_OUTPUT=queued、EVQ_AV1_PLANES=packed、EVQ_AV1_VP_PREPARE=decoder、EVQ_AV1_TRACE=1。EVQ_WINDOW_BLT 选 adaptive 或 fence。使用原有的 EVQAVT01 采集器启停一轮新 Edge 进程，浏览器只传播放页 URL。保存与同一轮对应的渲染日志和原始事件文件。

```sh
video_venus_clock bar0.mem bar1.mem bar2.mem bar3.mem > "logs/$tag.clock"
# 同一轮还需要 logs/$tag.srv 与 results/$tag-barN.avt
python3 -B tools/venus_copy_clock.py . "$tag"
python3 -B tests/test_venus_copy_clock.py
```

## 解释数据

- 输出单位为微秒。Map 前后按原始 QPC 计时。普通事件的结束时间位于计数预留与类型发布之间。用附近 ±150 ms 的宿主时间界限求交，放宽 100 ppm 漂移。57 至 74 为追溯采集，排除在校准之外。计时配对必须唯一。
- record、batch、front、prior、gpu_window、return 六段裁剪到 Map 区间后互斥。queue 为提交入口至复制前标记，包含提交开销和前序工作。transfer 为同设备时间戳之差，控制组含屏障。return 含完成通知、调度及映射返回。copy_cpu 为随后行复制加 Unmap。
- map-sync-cs、map-flush、map-wait-gpu 在映射线程取区间并集。map-other 为其余墙钟时间。cs-* 仅累计该次复制的命令线程，后台线程记录另见 history。不要将不同线程或嵌套的管线与等待相加。
- 记录最多 64 条已结束的近期事件。图形和库子项过滤短于 80 微秒的调用。零值表示没有观察到合格区间。未记录锁对象地址、着色器身份或调用者像素。并发编译与解锁时间相近，不单独证明具体持锁者身份。
- 时间戳边界解释见 [Vulkan vkCmdWriteTimestamp](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdWriteTimestamp.html)。

## 12591 管线库命中验证

先按 [DXVK 构建说明](../../guest/dxvk/README.md) 在副本中应用项目的库预创建改动和本机着色器配置。对这个目录只应用 dxvk-ready.patch，其中已包含 12588 和 12589 的线程计时。Triton 在原来的 triton-clock.patch 和 triton-library.patch 后追加 triton-ready.patch。此项检查无需宿主校准构建。

在记录的同一进程、窗口和提交编号下，用 cs-copy 确定命令线程。事件 75 和 76 标记已经发布的顶点和片段库句柄被获取。命中事件即使持续时间不足一微秒也予以保留。统计限于提交复制至 Map 返回期间，不能用全局命中数替代。warm 模式仍走 DXVK 普通锁，因此没有这两种事件。

12592 性能轮使用未应用任何计时补丁的 DXVK 和原版 12587 Triton。关闭 EVQ_AV1_TRACE，不运行观察器或暂停截图。独立画面校验安排在性能轮结束后。

## 12594 页面像素读回

宿主在已应用 virgl-clock.patch 的独立副本上追加 virgl-readback.patch。该探针用 1024 个一次性槽记录单区域、深度为 1 的图像至缓冲区复制，保留实际宽高，不再跟踪 4 KiB 缓冲区复制。每次提交通过命令缓冲区位图关联。默认不启用时间戳。EVQ_COPY_CLOCK=1 记录被动计时，额外执行屏障的诊断轮须独立统计。

客体使用与 12592 相同的 DXVK，在完成常规 Triton 构建准备的源码副本根目录应用 triton-readback.patch，无需叠加旧的 Triton 计时补丁。两侧补丁先以 patch -p1 --fuzz=0 --dry-run 验证，再实际应用。readback.json 保存相对路径和按 LF 归一化的前后 SHA-256。仅限隔离机。

事件 77 至 81 依次记录暂存资源创建、写入、成功映射、取消映射、失败映射。以同一浏览器 GPU 主线程的 ARGB 调用为边界，资源按进程、线程、单调分配的编号、尺寸、格式和子资源配对。仅处理唯一、顺序完整、未重试的读回。对齐 EVQAVT01 发布计时与 Vulkan 校准时间戳，排除回填事件，拒绝时钟样本跨轮、重复、倒序或复制配对不唯一的结果。

~~~sh
python3 -B tools/edge_readback.py trace.events.json page.json trace-bar0.avt trace.clock render.srv
python3 -B tests/test_edge_readback.py
~~~

输出以微秒计。Map 内部依次统计等待宿主记录命令、记录至提交、提交至首标记、此前工作、复制和完成后返回，按 Map 边界裁剪。gpu_copy_us 单独给出完整复制时间，不能再叠加到 Map。mapped_interval_us 是成功 Map 返回至 Unmap 进入的墙钟时间，包含 CPU 读取、可能的转换与线程等待，无法单独识别每个转换函数。graphics_in_map_us 统计慢管线创建的并集，可与等待重叠。drops_nearby 只表明通知在读回开始至结束后 40 ms 内。

## 12596 单次预创建实验

在上述客体副本的 src/virtio/neptune/triton 下复制项目 guest/triton/window_spare.inc，随后在副本根目录应用 stage-timer.patch。核实 stage-timer.json 两端摘要。默认不启用。只在实验进程设置 EVQ_STAGE_AHEAD=1，与窗口预创建模式互斥。首次符合条件的亮度平面绑定启动一次性定时器，一秒后由工作线程创建一张未发布的 RGBA8 只读暂存纹理。设备需支持多线程，边长至少 256，像素数不超过 1048576。工作线程不访问立即上下文、客体运行时回调或解码层。

完整描述符匹配、非共享、无初始数据时只能消费一次。未就绪、失败或描述符不同均使用原创建路径。销毁时先取消并等待定时器，再等待后台工作并释放尚未消费的纹理。不改变复制、Map、Unmap 和窗口呈现语义。以事件 44、45、46 区分准备、命中和未命中。计时关闭后只能用配对播放评价结果，不按诊断命中数推算正式丢帧率。

在独立 video 副本中将已打补丁的 window_spare.inc 放回 guest/triton，并应用 test-stage-timer.patch。以 MinGW 编译 tests/window_spare_win32.c。在 Windows 分两个进程运行无参数测试和带 timer 参数的测试，分别检查旧窗口模式及新定时器模式。真实线程池搭配模拟 D3D 设备，用信号量验证未就绪、失败、描述符不匹配、取消和销毁。真实像素和解码在隔离机另行验证。
