# WDDM 桌面交接实验

仅在隔离测试机使用专用驱动和测试进程。测试会刻意制造未写完的图像。禁止对正常应用使用图像标色模式。默认构建不编译实验路径。

1. 按原构建流程给 build-umd.sh 传入 EVQ_WINDOW_PROBE=1 环境变量。保持相同的内核和图形栈。在隔离机确认安装的版本，构建 video_window_visual 和 video_window_route 两个显式目标。
2. 在可见、无覆盖的 SDR 桌面运行。用管理员终端运行 video_window_route.exe route.csv --handoff。工具只保留筛选的图形事件，默认窗口为 62 秒。等到 EVQ_ROUTE_READY 后，在普通用户环境启动测试。每轮使用新的输出名。确认结束输出中 rc、consumer、lost、buffers、errors 都是 0。
3. 使用项目的 IV42 采集流程开启独立记录，设置 EVQ_AV1_BACKEND=venus、EVQ_AV1_OUTPUT=queued、EVQ_AV1_TRACE=1、EVQ_WINDOW_BLT=pool。每一轮只选择一种 EVQ_WINDOW_GATE，依次覆盖 off、image-free 和 image-late。在同一条 ETW 和 IV42 记录内顺序运行以下两个进程。命令行标志只激活测试程序的诊断映射。

```bat
video_window_visual.exe flip --type=gpu-process > flip.csv
video_window_visual.exe surface --type=gpu-process > surface.csv
```

4. 在两个进程退出后收集 IV42，保存为 test.avt。图形事件必须完整覆盖两个进程。把下例的模式改为当前轮次的值。image-free 的预期结果是观测到还没写完的测试色。只查最终画面或退出码会漏掉这个错误。

```sh
python3 -B video/tools/window_timing.py test.avt route.csv --csv joined.csv
python3 -B video/tools/window_visual.py test.avt route.csv flip.csv surface.csv --mode image-late
```

探针只用于独占更新区、单一生产者和相邻更新之间显式留出时间的测试。EVQ_WINDOW_TEST_BOX 由程序逐次提供，禁止用固定窗口尺寸推算图集更新位置。observe 只测等待调度，marker 和 late-test 只更改 CPU 副本。它们不能独立验收 GPU 显示。系统完成通知不能证明不可见区域何时可复用。当前没有用实验逻辑替换普通驱动的同步读回。
