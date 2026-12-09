# Windows 第二款 Vulkan 游戏验证 · Quake II

## Windows 来宾实测

在 x64_server 的 RTX 3080 上，两套 Windows 来宾依次运行。easy 使用合并版 Windows ICD（SHA-256 前缀 e3dbbcaa40ca）与 Linux renderer（68158f730e90），输出到宿主 Weston。vgpu3d 使用 DriverStore 注册的 Venus ICD，经 Windows 桌面显示。两边实际渲染均为 640×480、MAILBOX。三个正式轮次逐帧记录的服务器帧编号序列完全相同，SHA-256 为 65d86490b7e3102cfec9d4b5730f0d145160609910f44bfebeb6641b1eacffa4。

| 后端 | 三轮完整回放 FPS | FPS 中位数 | 平均帧间隔 | P50 | P95 | P99 |
|---|---|---:|---:|---:|---:|---:|
| easy | 45.0 / 44.5 / 43.9 | 44.5 | 22.46 ms | 22.23 ms | 32.47 ms | 37.38 ms |
| vgpu3d / Venus | 69.5 / 64.2 / 66.6 | 66.6 | 15.02 ms | 14.92 ms | 22.79 ms | 28.20 ms |

每一轮含 632 个帧间隔，表中统计量取三轮各自统计量的中位数。该回放下，Venus 游戏 FPS 高约 49.7%，P95 低 9.68 ms。对比同时包含 WSI、窗口显示及驱动实现成本。三轮数据仅代表此次配置。

easy 三个进程各有 8 次 Vulkan 内存分配，全部走 native-shadow。其原因分别为 5 次 memory-type（合计 39.5 MiB）、1 次 pool-capacity（32 MiB）、2 次 allocation-chain（合计 4 MiB）。这个负载没有命中 DMA-BUF 直映。command-ring 每进程统计到 e1/e2/e3 各 781,458、781,458、769,182 个 draw，独立 API 诊断轮为 798,198 个，均无溢出。此前 vkQuake release4 的对应进程计数为 205,315 个 draw；Quake II 的世界渲染、暂存传输和几何提交构成了不同负载。进程级计数包括初始化及回放结束至退出期间，不能直接作为单个游戏帧的 draw 数。

## 最终发布二进制回归

最终 release6 的 easy 来宾独立重跑一次 plain 回放，633 帧、14.1 秒，游戏报告 44.9 FPS。本次用于验证最终二进制，前表的三轮统计保持原始样本。回放服务器帧 ID 序列哈希完全相同，所选设备为 RTX 3080，640×480、MAILBOX。该进程共处理 1,974,376 条环命令、761,370 次 draw，溢出批次和溢出命令均为 0。此次没有另做截图。

客体同时核对输入文件与游戏实际加载模块。最终 Win64 ICD 哈希为 047d6dee2f86ed2aaca88ad0da15ffb14c07741051f4e99731d9068ab5fbb1ef，实际从 D:\\ring2\\icd.dll 加载。宿主 Linux renderer 的 SHA-256 为 11a5f175edf600937849c89f929dbd7ea50df0baa4fee60633df24a3ba32be63。独立光盘目录中的客户端、ref_vk.dll、试玩 PAK 与 gamex64.dll 均与三轮基准一致。串口记录 PID 6276 已退出，renderer 记录客户端断开并停止，QMP 查回原 CD。原始记录在证据包 hardware/finalrelease6.guest、hardware/finalrelease6.renderer、hardware/release6-inputs.json 与 hardware/finalrelease6-results.json。

## 同帧图像

独立截图轮均报告服务器帧 256。easy 的 Weston 输出与 Windows 客户区的 Venus 输出共有 307,200 个像素，其中 **307,164 个 RGB 像素完全相同**。其余 36 个位于画面底部七行。按 8 位 RGB 通道计算，平均绝对差为 0.00652/255，亮度相关系数 0.999586。另在独立 Windows 软件 Vulkan（SwiftShader）中重放同一帧，easy、Venus 对参考图像的平均绝对差分别为 0.642 和 0.645/255。截图中可见走廊、门、武器与 HUD。该比较覆盖一个固定游戏帧，不能推及所有关卡。

保存在证据包 hardware/ec.png、hardware/vc.png、preflight/software-frame256.png 和 hardware/frame256-comparison.png。截图八秒停顿仅用于校验，不计入性能表。引擎原有截图命令在软件参考上返回了黑色，改为读取已呈现的游戏客户区或宿主 Weston 窗口。

## 同步与提交

单独启用分析层后，两后端每个采样帧均有 1.49 次 QueueSubmit、WaitForFences 与 ResetFences，1 次 acquire 和 present。每个后端一次 400 帧窗口，表内值为对应调用在来宾 CPU 上经过的合并时间，单位 ms/帧。

| Vulkan 调用 | easy | vgpu3d |
|---|---:|---:|
| QueueSubmit | 11.016 | 0.263 |
| QueuePresentKHR | 2.174 | 10.531 |
| AcquireNextImageKHR | 2.014 | 0.104 |
| WaitForFences | 1.682 | 0.584 |
| ResetFences | 1.477 | 0.309 |
| ResetCommandPool | 1.417 | 0.432 |
| 所覆盖函数的合并经过时间 | 19.869 | 12.746 |

easy 单个窗口的帧间隔均值 23.239 ms，vgpu3d 为 15.344 ms。两边该窗口内显式 FlushMappedMemoryRanges / InvalidateMappedMemoryRanges 均为 0 次。easy 的 QueueSubmit 期间包含来宾整理工作、传输、排队及宿主操作；从这张表不能拆出各自的占比。easy 整个诊断进程的 ready-wait 有 1,187 次探测，均立即就绪，0 次零超时、0 次转入异步等待。两边在不同 API 返回点等待，逐项 CPU 时间也不能等同于单个 GPU 阶段耗时。

## 工作负载

使用 vkQuake2 1.5.10 Win64 Vulkan 渲染器和上游随包提供的 Quake II 公开试玩内容。q2demo1.dm2 来自原始 PAK，含 640 个录制包。渲染器有独立的世界、界面和扭曲效果渲染通道，使用 VMA 分配资源，并使用动态、静态及暂存缓冲。640×480 窗口关闭垂直同步、MSAA 和音频，每步模拟推进 100 ms，计时使用真实经过时间。

游戏主程序在 SCR_UpdateScreen 返回后记录 QPC 和服务器帧编号。普通运行仅记录轻量时间戳。相同回放产生 633 个屏幕更新，服务器帧从 137 至 768，末帧 768 重复一次。分位数采自连续 632 个时间差，含末帧，采用线性插值。完整回放 FPS 来自游戏日志。API 诊断另起回放，在第 101 至 500 次 present 的区间测量 Vulkan 调用的 CPU 经过时间。截图轮次在屏幕更新 120（服务器帧 256）后暂停八秒，采集用户实际看到的像素。

发布包 SHA-256 为 6257b51a933ede248fcd1199a732bc047b6279acf55a2722b7bf66ed38c3d854。原始 ref_vk.dll 为 e76b96e7be6c06b8d97659efc06f55aec4593938e9c895e75c4a051f837e8004，试玩 PAK 为 cae257182f34d3913f3d663e1d7cf865d668feda6af393d4ecf3e9e408b48d09。基准保留上游二进制渲染器，从同一版本源码构建带时间戳的客户端。PAK 由准备脚本从上游取得。[源码及试玩内容说明](https://github.com/kondrak/vkQuake2/tree/1.5.10) · [固定版本发布包](https://github.com/kondrak/vkQuake2/releases/tag/1.5.10)

## 复测步骤

1. Windows 需要 VS2022 x64 C++ 工具、MSYS2 UCRT64 G++ 及 Vulkan 头文件。将 Git、tar 和 G++ 加入 PATH。准备脚本验证下载哈希，构建客户端及分析层，生成 media 目录。
2. 将 media 放入 Linux 实验机上的独立目录。两套 Windows 来宾须已登录，能运行 D:\play.cmd。easy 需要匹配的 Linux renderer、Windows ICD、共享内存和 direct-map broker。Venus 需要已注册的 vgpu3d 驱动。宿主使用 Python 3、genisoimage、xset、xwininfo、ImageMagick 和带 X11 插件的 Weston 9。
3. 创建 JSON 实验配置。根字段 session、media、display、xauthority 指定会话目录、光盘源目录、X11 显示及认证文件，genisoimage 可覆盖 ISO 工具路径。easy 和 venus 各有 qmp（接受命令及 JSON 参数、输出 JSON 的 Python 适配脚本）、serial（当前串口日志）、可选的 launch（自定义启动命令数组）与 launch_cwd（工作目录），以及 iso_directory（QEMU 视角下可读的 ISO 目录）。iso_build_directory 可指定对应的宿主写入目录，默认使用 session。缺省启动方式使用 QMP 输入 D:\play.cmd，windows_cd_letter 可覆盖盘符。easy 还需要 renderer、host_icd、ivshmem_file、direct_socket、weston_prefix。Weston 前缀应含 bin/weston 与 lib/x86_64-linux-gnu 的 Weston 9 插件。
4. 按顺序运行这两套 VM。每轮使用不同 tag，光盘在读取完毕后自动恢复。每个后端预热一次，至少三次 plain，一次 profile 和一次 capture。summarize.py 导出原始时间序列、截图及单次分位数，再按轮取中位数。

    powershell -File scripts/bench-second-game/prepare.ps1 -WorkDir D:\q2-build -IcdManifest D:\driver\icd.json -IcdDll D:\driver\icd.dll

    python3 scripts/bench-second-game/run.py --lab /path/to/lab.json easy plain easy1

    python3 scripts/bench-second-game/run.py --lab /path/to/lab.json venus plain venus1

    python3 scripts/bench-second-game/summarize.py /path/to/session/easy1.guest /path/to/session/venus1.guest

## 本次复测环境

实测会话位于 x64_server 的仓库 temp/vgpu3d-hxD21l/secondgame-q2，配置为 integrated-lab.json。固定主程序 SHA-256 为 26dd1aaeb668e3a03ba38173ddb1cbc606a84da72e18bf039bab812a285c40bd，随包 Win64 VC 运行库来自 Visual Studio 2022 的 14.44.35112 x64 redistributable。证据包包含原始串口记录、回放逐帧 CSV、选用设备与交换链模式、API 统计、renderer 日志、原始截图、恢复光盘检查及文件哈希。失败的 vwarm 是未附 VC 运行库的启动尝试，vwarm2 已完成回放但日志采集发生 Windows 文件共享冲突，均未进入性能统计。vwarm3 与 ewarm 为成功预热。每个正式轮运行前创建独立游戏工作目录。

## 专用分配兼容性

游戏使用 VkMemoryDedicatedAllocateInfo 为帧缓冲图像请求专用分配。增量补丁 patches/vulkan_remote/q2-dedicated-allocation.patch 将来宾的 image 或 buffer ID 转为当前逻辑设备所属的宿主对象，保留 Vulkan 分配链。带链分配沿用 native-shadow 回退。Linux 与 Windows 的 pnext 回归包括两类对象、空对象、错误设备、已销毁对象和同时指定两类对象。
