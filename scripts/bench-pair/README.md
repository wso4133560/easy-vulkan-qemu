# Windows vkQuake 成对测试

此目录用于在一台 Linux/X11 GPU 宿主的两台已登录 Windows 测试机上回放同一份 vkQuake。easy 使用 Windows ICD 和宿主 Wayland renderer，Venus 使用已安装的 vgpu3d WDDM/ICD。每次运行临时挂载数据光盘并在结束时恢复原光盘。

## 输入

- 两台 VM 均需提供 QMP Unix socket、可读的 COM1 日志、已挂载原始介质的可换光驱，以及可接受 Win+R 的交互式桌面。分别使用独立的写入盘。easy 的 IVSHMEM 内存文件、direct-map broker 和内核组件须已按项目的 Windows Vulkan 流程配置。
- 同一份 Windows x64 vkQuake 1.32.3.1 发行版、SDL DLL、Quake 共享版 `id1/pak0.pak`。两端使用同一套来宾文件。
- 宿主需要 Python 3、genisoimage、xset、支持 X11 后端和 kiosk-shell 的 Weston、对应 Vulkan ICD、已编译的 easy renderer。Windows x64 探针可在 MSYS2 UCRT64/MinGW-w64 环境配合 Vulkan-Headers 构建。

## 准备

创建一个单独的会话目录，设置以下结构。每次运行在会话目录以不同标签保存日志和原始计数。

```text
lab.json
media/
  play.cmd                从本目录复制
  play.ps1                从本目录复制
  display-mode.exe
  layer/pair.json         从本目录复制
  layer/present-timing.dll
  ring2/icd.dll           本次测试的 easy Windows x64 ICD
  ring2/icd.json          library_path 为 .\\icd.dll 的 ICD 清单
  quake/vkQuake.exe       发行版及其运行时 DLL
  quake/id1/pak0.pak
  quake/id1/autoexec.cfg
```

在本目录下构建来宾辅助程序，再将产物放到上述位置。

```sh
g++ -std=c++17 -O2 -shared -static -o present-timing.dll present-timing.cpp
gcc -Os -static -o display-mode.exe display-mode.c -luser32
```

`autoexec.cfg` 内容如下。

```text
echo EVQ_TIMED_DEMO_BEGIN
cl_startdemos 0
vid_vsync 0
timedemo demo1
```

复制 `lab.example.json` 为会话的 `lab.json`，填写 GPU、compositor、renderer 和两台 VM 的实际路径。光盘有宿主写入目录和 QEMU 命名空间内的可见目录两项。使用隔离容器时，两者可不同。请使用 `query-block` 返回的光驱设备 ID。Weston 使用系统库时可省略其 `environment` 字段，使用独立安装时可在此填写 `LD_LIBRARY_PATH`、`WESTON_DATA_DIR`、`WESTON_MODULE_MAP`。host X11 的分辨率应与 `native_display` 相符。每次启动该尺寸的 Weston 都使用全屏，避免窗口装饰缩小实际输出。

## 执行与统计

进入会话目录，用同一主机独占调度两个后端的游戏。将 `BENCH` 指向本目录的绝对路径。

```sh
python3 "$BENCH/run.py" easy 640 480 warm-e640
python3 "$BENCH/run.py" venus 640 480 warm-v640
python3 "$BENCH/run.py" easy 1920 1080 warm-e1080
python3 "$BENCH/run.py" venus 1920 1080 warm-v1080
python3 "$BENCH/matrix.py"
python3 "$BENCH/summarize.py" . > results.json
```

测试层在 Windows 来宾的 `vkQueuePresentKHR` 返回时读取 QPC。每轮保存第 100 次到第 900 次 present 返回之间的 800 个间隔、实际 Vulkan swapchain 尺寸和 present mode。游戏报告 969 帧 timedemo 的 FPS。统计器按最近秩计算每轮 P95/P99，并将每格三轮的 2,400 个间隔合并。此时 P95 取排序后的第 2,280 个间隔，P99 取第 2,376 个。游戏 FPS 使用三轮中位数。来宾的 present 返回间隔与屏幕物理刷新间隔含义不同。

在单独的诊断会话中，用附加编译选项 `-DPAIR_GPU_TIMING` 重编 timing DLL。使用相同标签之外的新标签运行。诊断层在第 101、111、…、891 帧的单次 queue submit 中插入 GPU 顶部/底部时间戳。带扩展结构、多提交以及无时间戳支持的样本跳过。每条 GPU 记录给出帧编号和两个原始时间戳，纳秒周期和有效位数在 GPU header 中。此诊断会增加 GPU 命令，不参与上述 FPS 统计。
