# Windows vkQuake 同步往返优化

Windows 11 客体在 RTX 3080 宿主上回放同一段 vkQuake demo1。使用同一对最终二进制，三项关闭时三轮合计 **62.2 FPS**，全部开启时为 **100.2 FPS（+61.0%）**。宿主呈现间隔 P95 从 **19.29 ms** 降至 **12.31 ms**。此前已推送的 6b91b50 原版在本轮三次分别为 78.3、68.7、62.7 FPS，合计 69.2 FPS，最终配置相对该版本为 +44.8%。在整套测试末尾，另将已提交原版和最终版紧邻各跑一轮，分别为 62.7 和 100.5 FPS（+60.3%）。这两轮单列复核，未计入下表。单轮波动见表。

| 正式回放配置 | 各轮 FPS | 合计 FPS | 呈现间隔 P95 ms | QEMU CPU ms/帧 | 渲染器 CPU ms/帧 |
|---|---|---:|---:|---:|---:|
| 最终二进制，三项关闭 | 61.3 / 62.6 / 63.0 | 62.2 | 19.29 | 42.1 | 2.92 |
| 仅缓存交接共享回执 | 68.9 / 70.5 | 69.7 | 17.46 | 37.9 | 2.66 |
| 再开启单 fence 等待和重置 | 80.4 / 80.7 | 80.8 | 15.19 | 33.2 | 2.61 |
| 再开启 acquire 优化 | 100.7 / 101.1 / 98.7 | 100.2 | 12.31 | 26.9 | 2.15 |

每轮 969 帧，640×480、关闭垂直同步和声音，4 vCPU、8 GiB 客体内存，宿主 Weston 呈现。正式回放关闭性能计时层和细粒度日志。按总帧数除以游戏报告的总秒数计算合计 FPS；游戏时间保留一位小数。P95 使用各轮第 101–900 次呈现的 800 个宿主时间间隔合并计算，每组正式回放的呈现均返回成功。CPU 为同一稳定区间附近的进程 CPU 时间，涵盖各线程；此指标无法换算为整卡 GPU 利用率。第一对正式回放后交错运行各级开关，对照运行配置见原始日志。

上一次实验留下的 vgpu3d 四轮合计为 67.3 FPS；本轮未重新测试 vgpu3d。两条路径的显示、驱动和渲染功能有差异。这里的性能覆盖游戏及宿主呈现，不含回传至 Windows 桌面的成本。

## 三项实现

1. **直接映射缓存同步。** 保持 DMA-BUF 的真实缓存交接。客体在原有有序 TCP 连接发出请求，渲染器完成操作后在主 BAR 的 4 MiB 偏移处发布带序号的 64 字节槽回执。控制通道仍使用 TCP。与原二进制分阶段对照时，两次 flush 的客体合计从 3.445 降到 2.317 ms/帧。宿主独立基线实测 1,601 次缓存操作合计 5.234 ms，覆盖稳定区间 800 帧。
2. **单 fence 等待与重置。** 已就绪的单 fence 返回真实探测结果，并完成既有的 GPU 写入可见性处理。未就绪时保留剩余超时并交给原等待机制，其他线程仍可向同连接提交任务。单 fence 重置共享回执。分阶段诊断从仅开启第一项到同时开启前两项，等待由 1.594 降至 0.710 ms/帧，重置由 1.596 降至 0.728 ms/帧。该会话的 999 次首次探测均已就绪。
3. **交换链获取。** 宿主实际执行 vkAcquireNextImageKHR，返回图像索引及结果。可用时以零超时首次获取，明确未就绪时再按剩余等待预算继续。宿主同时检查唯一关联窗口的输入队列，客体仅在收到空队列确认且表面仍一致时省略输入轮询。开启组稳定区间内，800/800 次实际零超时获取成功，800/800 次确认输入为空。独立的 F8 和空队列用例验证了客体分支。

## 客体 API 耗时

最终二进制各单独一轮，启用 Vulkan 层，覆盖第 101–900 帧，样本未溢出。下表为客体所见的调用时间并集，单位 ms/帧。取样开销和并发重叠使这些差值无法直接相加推导正式 FPS。

| API | 三项关闭 | 三项开启 | 变化 |
|---|---:|---:|---:|
| vkFlushMappedMemoryRanges，每帧两次 | 3.840 | 2.240 | -1.600 |
| vkWaitForFences | 1.584 | 0.777 | -0.807 |
| vkResetFences | 1.540 | 0.807 | -0.733 |
| vkAcquireNextImageKHR | 2.845 | 0.784 | -2.060 |
| vkQueueSubmit | 2.164 | 1.974 | -0.190 |
| vkQueuePresentKHR | 3.128 | 3.200 | +0.072 |

最初逐帧写客体诊断日志的一轮在看门狗期限内仅记录了 604 次宿主呈现，已排除。最终版在客体内存中累计采样。游戏重定向输出，空队列及零超时命中数取自宿主原始日志；真实窗口输入分支另有独立客体记录。原版基线的宿主原生 acquire 合计 4.906 ms/800 帧，fence 探测 3.208 ms/800 帧，重置 1.053 ms/800 帧。

## 验证与复现

- 新端配对、旧 ICD 配新渲染器、新 ICD 配旧渲染器都完成实际 GPU 回读。覆盖两块映射共 2 MiB、三轮 GPU 拷贝的 6,144 个输出字、非一致性路径校验和 9cbed09c、纹理采样与 1,024 次索引绘制。第 90 次宿主呈现截图中，两组均能辨认同一走廊、敌人、武器与 HUD。绘制读回 SHA-256 为 9E059175F11A4CD8E4B59745FA38B0AFFCAAC734E1C195BE05BFABB79A524B81。新 ICD 配旧宿主另完成 969 帧游戏回放。实际启动脚本在清除本轮开关后亦完成直接映射探针。
- 真实 Windows HWND 测试中，两次首次 acquire 都获得有效索引与已触发的 fence。测试渲染器注入 F8 按下和抬起，客体在首次 present 之前依次收到两条消息，轮询一次。测试渲染器清空队列时，客体未收到按键并省略轮询。注入只用于专用测试渲染器。
- Linux Release 在带 Weston 的环境中 CTest 25/25 通过。Linux samples 内的一项因宿主未枚举非一致 host-visible 类型而自行跳过；Windows GPU 用例已独立覆盖对应的 262,144 字节上传。Windows Release 的 6 项定向回归全部通过。首次发现 capabilities 用例把 Vulkan 头文件路径写死为 /usr/include；现由 CMake 传入所用 SDK 目录，Windows 复测通过。覆盖旧端协商、并发槽占用、损坏和延迟回执、连接中断、fence 超时及唤醒、图像获取的零/有限/无限超时及错误返回。OpenSpec 严格校验通过。原始上游及所有补丁依次重放后，121 个文件与本次构建输入逐文件一致，比较时统一行尾。
- 在 [上一版补丁](../patches/vulkan_remote/411bfb82-vkquake-mapped-recording.patch) 后应用 [本轮补丁](../patches/vulkan_remote/411bfb82-vkquake-sync-roundtrips.patch)，分别构建 Windows x64 ICD 与 Ubuntu 渲染器。Windows 共享传输入口 guest/ivshmem-readback/run-transport.cmd 默认启用三项。设置 VK_REMOTING_INLINE_MASK=0 可关闭共享回执，并在未显式配置 ACQUIRE_FUSE 时关闭窗口合并。单独关闭某一功能可设置 VK_REMOTING_INLINE_FENCES、VK_REMOTING_ACQUIRE_FUSE、VK_REMOTING_ACQUIRE_PROBE 为 0。
- 此次实验使用临时介质和专用渲染器。Ubuntu 复测目录为 `/home/tanglin/workspace2/easy-vulkan-qemu/temp/vgpu3d-hxD21l/roundtrip-73X8g9Kl`。以新标签运行 `./step my-off reviewed.dll reviewed-server plain-m0` 和 `./step my-on reviewed.dll reviewed-server plain-m15`。GPU 验证使用 `./step my-check reviewed.dll reviewed-server verify-m15`。证据包含原始日志、绘图对照、可部署二进制与核验脚本；运行 `python3 summarize.py` 可复算结果。
