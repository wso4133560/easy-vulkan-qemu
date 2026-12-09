# Windows vkQuake 端到端测试

Windows 11 x64 客体运行 vkQuake 1.32.3（官方发布标签 1.32.3.1），读取 Quake 1.06 共享版 id1/pak0.pak，完整播放 demo1 的 the Necropolis 场景。640 × 480 窗口，无声音，游戏配置请求关闭垂直同步。客体 4 vCPU、8 GiB；Ubuntu/QEMU/KVM 宿主为 NVIDIA GeForce RTX 3080，驱动 565.57.01，项目基线 0ef3096。

## 正式结果

| 回放 | 游戏计帧 | 游戏耗时（秒） | 游戏 FPS | 宿主呈现间隔中位数（ms） | 宿主呈现间隔 P95（ms） |
|---|---:|---:|---:|---:|---:|
| 1 | 969 | 130.5 | 7.4 | 135.6 | 158.0 |
| 2 | 969 | 128.7 | 7.5 | 133.0 | 154.0 |

FPS 由游戏 timedemo 输出。宿主探针在原生 vkQueuePresentKHR 返回后记录单调时钟和返回码，P95 在每轮第 101 至 900 次成功呈现与各自前一次呈现之间的 800 个间隔上计算，排除首尾加载及退出。该指标覆盖应用和远程渲染提交节奏；屏幕扫描时间和按键到显示的延迟另需测量。

## 呈现路径和对照

正式轮次沿用已验证的 Windows ICD、Ubuntu 渲染器二进制、共享命令环、直接映射及已就绪 fence 回复。游戏的 Win32 surface 由渲染器映射为宿主 Wayland 窗口，Weston 9.0 的 X11 后端用 RTX 3080 将其显示在 Ubuntu 桌面。正式轮次只给渲染器增加呈现时间记录，未替换其表面创建逻辑。截图取自宿主 Weston 窗口。Windows 桌面内的画面回传与交互延迟未验证。

最初使用独立 GNOME/Mutter 无显示会话时，游戏识别到 RTX 3080，随后在 surface formats 查询处退出。相同 NVIDIA ICD 的宿主原生小程序在该合成器得到 VK_ERROR_SURFACE_LOST_KHR 和零个格式。定位期间用临时 XCB 表面对照观察到游戏画面。在 Weston 上原生 Wayland 查询成功，枚举到七种格式，故正式回放恢复使用项目自带的 Win32 → Wayland 实现。

## 复测材料

游戏和共享版数据分别来自 [vkQuake 发布页](https://github.com/Novum/vkQuake/releases/tag/1.32.3.1) 和 [id Software 共享版镜像](https://ftp.gwdg.de/pub/misc/ftp.idsoftware.com/idstuff/quake/)。Windows 游戏目录中放置 Microsoft 签名的 x64 VCRUNTIME140.dll。游戏资料及引擎未包含在证据包内。

证据包内有两轮客体控制台、宿主逐帧时间、渲染器日志、截图、分析和测试脚本。解压后执行 `python analyze.py` 可重算两轮数值。脚本按该测试机的 ISO、QMP、渲染器和显示环境组织。

## 现场内存分配记录

两轮宿主日志各记录 20 和 20 次带直接映射判定的分配，均因内存类型走 native-shadow。这个计数描述分配路径；实际传输字节及其帧时间占比尚未测量。

| 整个游戏连接 | 环批次 | 命令条数 | 环记录字节 | 溢出批次 | 绘制命令 | 计算派发 |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 72,105 | 610,775 | 29,598,256 | 0 | 112,490 | 2,887 |
| 2 | 72,021 | 607,991 | 29,485,660 | 0 | 111,633 | 2,887 |

上述命令环计数包括启动和退出。若要定位帧率瓶颈，可将环通知、主机可见内存同步和 GPU 执行时间按同一帧对齐采样。

## 游戏侧复测

在已配置本项目远程 ICD 的 Windows 环境，将 `cl_startdemos 0`、`vid_vsync 0`、`timedemo demo1` 各占一行写入该测试副本的 `id1/autoexec.cfg`。启动 `vkQuake.exe -window -width 640 -height 480 -nosound -nojoy -condebug`，从游戏目录的 `qconsole.log` 读取带 frames、seconds、fps 的计时结果。默认轮播也会播放 demo1，须以游戏输出的计时行验证 timedemo 确已完成。

同一回放的宿主原生基线、逐帧内存上传与 GPU 时间戳、压缩优化的 Windows 实测见[逐帧分析与大块上传优化](windows-vulkan-vkquake-frame-profile.md)。
