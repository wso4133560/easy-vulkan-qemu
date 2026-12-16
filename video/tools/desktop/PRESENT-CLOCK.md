# Windows 桌面提交时钟

专用隔离机诊断用。宿主仍使用原共享主表面、导入复用、同步保护和后台编码，不改动系统 QEMU。默认构建没有这些事件。运行下面的构建前需准备与 [共享桌面](../../../patches/qemu_display/gl/SCANOUT.md) 匹配的固定版本源码和私有测试环境。

## 构建独立的诊断版本

在项目根目录执行，NEW 指向项目 temp 内的新批次目录。正常播放对照使用未传入 --present-clock 的原驱动。

~~~bash
GL=patches/qemu_display/gl
python3 -B "$GL/build-scanout-umd.py" --present-clock \
  "$MESA" "$VGPU3D" "$DDK" "$VULKAN_INCLUDE" "$NEW/umd"
x86_64-w64-mingw32-gcc-posix -O2 -Wall -Werror -municode -I "$GL" \
  video/tools/desktop/present_clock.c -ladvapi32 -o "$NEW/evqclock.exe"
~~~

依照项目既有流程在专用副本中安装已签名的配套测试包。仅修改私有构建。工具只采集指定 GUID 提供程序，不开启内核跟踪。关闭诊断时用原驱动与原盘副本。

## 采集及复算

使用隔离机独有的未占用结果路径和显式盘符。管理员权限启动与结束同名会话。使用相同的 CSV 路径，确保目录存在，文件尚未创建且有充足空闲空间。单个 ETL 上限 16 MiB。成功转存后清理采集的临时 ETL。

~~~bat
evqclock.exe start E:\bench\new-run.csv
evqclock.exe tick a
rem Run the default browser playback here.
evqclock.exe tick b
evqclock.exe stop E:\bench\new-run.csv
~~~

每组播放前后各发五个串口标记，宿主在接收每条完整标记时记录单调时间。多组可共用一个跟踪会话。工作目录布局如下。

- meta/presents.csv 为工具输出的单个 DWM 进程、连续完成栅栏记录。
- raw/组号/clock-sync 每行依次是宿主单调微秒、A 或 B、客机 QPC、QPC 频率和序号 0 至 4。
- raw/组号/probe 使用 EVQ-S 的末两列作为宿主实时时钟和单调时钟的微秒读数。gpu-events 取同一次诊断的 virtio_gpu_cmd_set_scanout_blob 时间戳。
- audit/组号/content.json 的 canvas 数组给出独立识别的每次播放首个可见内容采样时刻 start，单位为宿主单调微秒。

~~~bash
TZ=CST-8 python3 -B video/tools/desktop/present_clock.py "$NEW" 772200 772210
~~~

输出 presents-aligned.csv 与 present-gaps.csv，不覆盖已有表格。entry 是 DWM 调用进入被测驱动提交路径后第一个计时点。gate 到 complete 含提交、登记事件及等待，armed 到 complete 才是等待段，submit 到 returned 是系统回调。串口最小偏移仍含传输延迟，只对照时间窗口。入口间隔不能单独指认浏览器、DWM 内部调度或 GPU。正式比较关闭该跟踪，并独立保留 Edge 自报、画布帧号和渲染服务警告。

## Edge 与 DWM 启动时序

只在项目独立测试盘、测试签名驱动和专用结果盘中使用。下列选项不影响原有的 `start` 和 `stop` 调用。用上面的命令编译工具。诊断模式通过 [ETW 事件编号筛选](https://learn.microsoft.com/en-us/windows/win32/api/evntprov/ns-evntprov-event_filter_event_id) 另开两个提供程序。[DWM 事件定义](https://raw.githubusercontent.com/GameTechDev/PresentMon/main/PresentData/ETW/Microsoft_Windows_Dwm_Core.h) 和 [DXGI 事件定义](https://raw.githubusercontent.com/GameTechDev/PresentMon/main/PresentData/ETW/Microsoft_Windows_DXGI.h) 是所用编号的核对依据。

### 记录

1. 在私有介质放入工具和 [onset.html](onset.html)。用原来提供六秒 720p60 AV1 样片的客机回环服务器，将该页作为诊断版 play.html。页面地址的片段为 `venus-short-数字批次号`。服务端提供 `/sample.mp4`、`/clock` 及 `POST /result/批次名`。时钟响应第二个逗号分隔字段是客机 QPC 微秒。每个新 Edge 进程播放两次，使用相同控件、尺寸、静音和默认浏览器设置。
2. 在专用测试机内以管理员身份运行 `evqclock.exe start-onset E:\bench\run.csv`。使用新文件名，并按测试盘实际盘符调整。只在启动成功后继续。每次播放进程启动前在其普通用户启动脚本里运行 `start "" /b evqclock.exe watch` 和 `evqclock.exe tick a`。浏览器退出后执行 `evqclock.exe tick b`。watch 在约 13 秒处获取 Edge 进程树，用启动器打印的根进程和父子关系选取进程。不要同时启动其他浏览器实例。
3. 一组诊断结束后用相同的路径运行 `evqclock.exe stop-onset E:\bench\run.csv`。正常停止时拒绝丢事件或丢缓冲的跟踪，转换后只保留 CSV 时序与表头字段。临时 ETL 上限为 128 MiB，含提供程序原始事件，留在专用结果盘内，成功导出后删除。记录 START、STOP、ROWS 和 EXTERNAL 返回值，将两份 CSV 的数据行数和返回值核对后分别放到 meta/presents.csv 和 meta/events.csv。
4. 按上一节保存每个批次的 raw/数字批次号/clock-sync。另保存页面结果 page.json 和同目录 venus-short-数字批次号.com。后者只需启动器的 Edge pid 行、EVQ_EDGE_CHILD 及 EVQ_ONSET_TRACE。该标记为 0 或 1。只有第二阶段单独设置 EVQ_AV1_TRACE=1，启动前配置测试用 BAR，退出后用 venus_capture.py 收集同次 *.avt。关联以同一进程的 NV12 视图、层和已结束的驱动写入为准，不能把解码提交序号当成视频帧号。
5. 用既有画布匹配流程核对两组不相交的像素。audit/数字批次号/content.json 的 canvas 数组依次给出两段播放的 seq_start 和 seq_end。对应 canvas.csv 需要 seq、sample_us 和 frame。分类不明、倒序、跨进程、时钟冲突或驱动栅栏断续须保留并单独处理。批次号必须唯一，输出目录必须是新目录。

~~~bash
python3 -B video/tools/desktop/onset_clock.py "$NEW" "$NEW/reports/windows" \
    773340 773350 773360 773380 773390 773400 773410 773420 773430
~~~

### 读取结果

- summary.csv 取第一条回调里的 presentationTime 减去 mediaTime 得到媒体零点估计。固定取第 6 至 10 帧的名义时窗，分别选择与时窗重叠的最长 DXGI、DWM 调度、表面更新及主表面提交间隔。主表面入口间隔等于前一次驱动调用时长加返回后空档。等待段已包含在调用时长内。另按实际帧号计算触及 6–10 的视频回调与画布内容变化间隔。每层独立选取，时间戳相邻不表示同一帧。
- events.csv 限定到该次启动的 Edge 进程树和诊断驱动记录的 DWM 进程。用先前 DXGI 调用的配对返回区分调用耗时与下一次调用前的空档。DWM 调度、SurfaceUpdate 和真正的主表面驱动入口有不同含义。ETW 事件头没有具体媒体帧号。present.csv 保留各阶段的原始时间差。
- video.csv 是[视频帧回调](https://developer.mozilla.org/en-US/docs/Web/API/HTMLVideoElement/requestVideoFrameCallback)记录，回调到达时间与携带的提交时间分列。raf.csv 为播放开始后约 520 毫秒内的页面刷新和视频质量计数。presentedFrames 跳变不能作为丢帧计数。页面对时采用全部回环请求可行偏移区间的交集，单端另留 101 微秒的时间精度余量。canvas.csv 的相对位置还含串口时延。
- stages.csv 是可选驱动事件。creation.csv 检查四个特定尺寸的连续窗口缓冲创建。inside_dxgi_gap_ms 只计前次 Present 返回到下次开始之间，同一进程同一线程创建区间的交集。vp_lead_ms 仅代表驱动写入调用结束到对应 VideoProcessor 调用的时间，不能证明 GPU 在前者结束时已完成。
- 正式对照使用普通驱动、原播放页，移除 watch、两次 tick、ETW 与 AV1 分段跟踪。创建模式固定为 0 或 3，分别在新进程首播和同进程复播。回退时将 EVQ_VN_QUEUE_MODE 设为 0 或清除。无需更改刷新率、编码或客户端配置。
