# 从 Winlator Vortek 到 Windows 客体的 Vulkan 共享传输

在 Ubuntu、QEMU/KVM 6.2.0、NVIDIA RTX 3080（565.57.01）和 Windows 11 x64 测试副本上，普通 Vulkan 应用已通过三项优化的集成验证。客体为 4 vCPU、8 GiB。数据面使用共享内存，控制请求与通知仍使用 TCP。原入口仍可单独使用。

## 从 Winlator 借鉴了什么

| Vortek 源码位置（Winlator app 子模块 a030f55） | Windows/QEMU 中的实现 |
|---|---|
| vortekrenderer/src/resource_memory.c，约第 138 行。用 Android 硬件缓冲区建立可共享的资源内存。 | Linux broker 从 Vulkan 导出 DMA-BUF；QEMU 与同一物理设备上的渲染器使用同一块内存。Windows 应用从标准 vkMapMemory 获得对应 BAR 地址。 |
| vortekrenderer/src/request_handler.c，约第 543 行。非零超时的 fence 等待向客户端传递同步 fd。 | Windows 客体不能直接等待 Linux fd。对合格的暂存映射，客体登记一个请求，服务端完成或超时时回复一次；对直接映射，等待后即可读同一组页。 |
| vortekrenderer/src/vk_context.c，约第 85 行。通过共享环交换命令。 | 在原 IVSHMEM 主 BAR 中划出八槽的命令环，积累同一命令缓冲区的录制命令。通过 TCP 发布批次描述，空间不足时走有界 TCP 回退。 |

直接映射使用第二个 8 MiB PCI BAR，上半部 4 MiB 用于分配，粒度为 64 KiB。这个后端适用于经能力查询合格的 host-visible 缓冲区。池满、图像、专用分配和不兼容资源仍有复制开销。被共享的是 GPU 可访问的系统内存；GPU 显存、整个桌面呈现链路和其他厂商驱动的零拷贝均未验证。每个测试 VM 的私有 broker 将直接映射租给一个渲染连接。

## 同机配对测量

按照 A1 → B1 → B2 → A2 顺序运行。A 使用原 Windows ICD，B 同时开启三项功能。四个窗口均连接同一个新版服务端。下表按每版两个窗口取算术平均；P95 先在每个窗口按客体 QPC 样本计算。吞吐按整个测量窗口计算。单次录制耗时从 vkBeginCommandBuffer 前至 vkEndCommandBuffer 返回，与 GPU 渲染时间和整帧耗时分别计量。

| 工作负载 / 指标 | A 原路径 | B 共享路径 |
|---|---:|---:|
| 256 轮，1 MiB 同步回读，派发/秒 | 98.5 | 213.5 |
| 同上，P95 | 6.17 ms | 2.94 ms |
| 16,384 轮，1 MiB 同步回读，派发/秒 | 81.2 | 121.0 |
| 同上，P95 | 8.28 ms | 5.23 ms |
| 客体密集写入，1 MiB，两个在途缓冲区，派发/秒 | 31.4 | 173.1 |
| 录制 1,024 次索引绘制，毫秒 | 278.04 | 4.67 |

两次 B 绘制各发布 1 批，包含 1,031 条命令与 1,024 次绘制，均无溢出。四次渲染的输出 SHA-256 相同，为 `9e059175f11a4cd8e4b59745fa38b0affcaac734e1c195be05bfabb79a524b81`。轻载 B 的两个吞吐窗口分别为 186.0、241.1 次/秒，有可见波动。以上结果来自一轮 ABBA、每个同步计算窗口 4 秒、密集写入窗口 3 秒；不能据此推算游戏 FPS、GPU 利用率或各优化单独贡献了多少。

## 正确性与兼容性

- 普通 Windows 应用同时保持三个映射，使用非零映射和绑定偏移，跨三次 GPU 拷贝全量比对 6,144 个输出字。日志记录两个 4,100 字节分配使用不同的 DMA-BUF 偏移，一个 4,198,404 字节分配和线性图像使用兼容后端。旧版及 Vulkan 1.1 的内存属性、需求与混合绑定接口均已执行。
- 另一测试保持四个各 1 MiB 的直接映射，按独立种子核验 360,710,144 字节。连续六次 fence、提交后单字写入、3 MiB 加尾块、部分 wait-any、显式非一致内存和新旧版本双向组合均通过。
- 暂存回读的延迟 fence 用例中，服务端收到两次调用（一次预期超时，一次成功），发回两条回复；成功的延迟等待通过主 BAR 送回 1 MiB，TCP 回复内嵌结果为 0 字节。已就绪用例一次调用、一次回复；直接映射的 fence 不用此回读操作。
- Windows 客体同时启动两个进程，第一个持有直接租约，第二个通过兼容路径取得正确数据。直接终止第一个进程后，新连接重新取得直接映射并完成结果核对。
- Linux Release CTest 共 18 项，16 项通过，两个需要图形会话的呈现测试跳过。独立 KVM 检查覆盖 vCPU 写、GPU 从共享源拷贝、vCPU 从共享目的读的完整双向链路。Windows 索引绘制已在真实 RTX 3080 上做离屏像素校验。

## 运行与重放

Ubuntu 项目目录为 `/home/tanglin/workspace2/easy-vulkan-qemu`。测试副本中的独立入口为 `%LOCALAPPDATA%\EasyVulkan\SharedTransport\run-transport.cmd`，接收可执行文件及参数；默认宿主端口 24675。原入口位于相邻的 IVSHMEM 目录，默认端口 24690。新渲染器与 broker 在本次测试会话中运行；宿主重启后按重放说明启动 broker、VM 和渲染器。

父仓库中的 [增量补丁](../patches/vulkan_remote/411bfb82-shared-transport.patch) 应用于既有五个补丁之后。[broker 与 QEMU 参数](../guest/ivshmem-readback/direct-broker/README.md) 和 [OpenSpec](../openspec/changes/add-windows-vulkan-shared-transport/tasks.md) 随源码保存。实验目录 `temp/transport-z2AOhzWa/` 的分发包内含 REPLAY.md、上游源码归档、六个补丁、编译成品、原始日志、校验和以及计算配对统计的脚本。新版 Windows DLL 的 SHA-256 为 `c7fbf49548ee8e815b076febd6e5060ada811061e1f1a00f30645d7022d40371`。
