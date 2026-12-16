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
