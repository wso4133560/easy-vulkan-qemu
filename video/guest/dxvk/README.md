# DXVK 与 Vulkan Video 共用逻辑设备

这是 [D3D11 AV1 入口](../venus/README.md)的 x64 可选组件。保留原有应用程序、D3D11 API 和系统显示驱动接口。仅在进程显式选择 `EVQ_AV1_BACKEND=venus` 且选择 GPU 输出时，为 DXVK 申请支持 AV1 和传输的独立视频队列。游戏、IV42、自动选择及旧的 Venus 读回模式不会因此要求 Vulkan Video。应用的输出格式、适配器、纹理绑定或同步能力不匹配时应先检查能力和返回码。

## 构建

使用干净的 [DXVK 3.1.1](https://github.com/doitsujin/dxvk/tree/b1a1c99ab52b687cf950d62c88bc2fa316b41663) 递归检出和 [vgpu3d](https://github.com/fastchain/vgpu3d/tree/24abf2cee71fa129d88e71e4e6283c3de156db88) 源码。精确提交、子模块版本、补丁和改动文件的摘要见 [sources.json](sources.json)。输入是上游原版 DXVK。不要预先应用 vgpu3d 补丁。源码目录不应包含本地生成的构建树。

在 Windows PowerShell 中从本仓库根目录运行。需要 MSYS2 UCRT64 的 64 位 GCC、Meson、Ninja、glslang、Git 和 Python 3。输出目录应在两个输入树之外且尚不存在。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;$env:Path"
.\video\guest\dxvk\build.ps1 -Dxvk $env:DXVK_SRC -Vgpu3d $env:VGPU3D_SRC -Output .\temp\evq-dxvk -Jobs 4
```

[prepare.py](prepare.py) 在临时副本上先应用 `patches/dxvk-vgpu.patch`，再依次应用 [dxvk-video.patch](dxvk-video.patch) 和 [dxvk-libraries.patch](dxvk-libraries.patch)，检查受影响文件的摘要。脚本会编译并运行 [gate.cpp](gate.cpp)，之后构建 `dxvk_d3d11.dll` 和 `dxvk_dxgi.dll`。这两个文件应和同一版 `vgpu_d3d11.dll` 一起进入经过测试环境签名、验证的驱动包。脚本不安装组件，不提供签名材料，也不构建 32 位桥接。

## 可选的图形管线库预创建

[dxvk-libraries.patch](dxvk-libraries.patch) 在 DXVK 原有的设备内模块表中准备一对顶点和像素着色器。适用于视频合成首次绘制反复使用相同着色器，且应用直到绘制前才创建着色器的情形。只使用有权用于本机测试的着色器。实际的 DXBC 由本地构建提供，不放入仓库，不从网页或运行时文件加载。

从项目根目录构建，传入一对经过核对的 Shader Model 4.0、4.1 或 5.0 图形着色器。形参顺序为顶点、像素。每份最多 8192 字节，只接受 ISGN、OSGN 和一个 SHDR 或 SHEX 块。仅在试验构建目录内生成常量数组。换浏览器或路径后重新确认着色器是否仍然匹配。

```powershell
.\video\guest\dxvk\build.ps1 -Dxvk $env:DXVK_SRC -Vgpu3d $env:VGPU3D_SRC -Output .\temp\video-gpl -VideoProfile @($env:EVQ_VS, $env:EVQ_PS)
```

进程使用现有 Venus 视频路径，实验采用 `EVQ_AV1_OUTPUT=queued` 和 `EVQ_AV1_VP_PREPARE=decoder`。对应的 `EVQ_AV1_GPL` 配置如下。

| 配置 | 行为 |
| --- | --- |
| 未设置、off 或无法识别 | 保留原有注册时机与调度 |
| warm | 在 PrepareNv12 时提交一次本机着色器对，使用原有编译队列 |
| early | 同时把预创建的两项直接提交到高优先级队列。绑定时不再提交重复任务，已发布的设备生命周期句柄可直接读取 |

未提供着色器对或不支持图形管线库时不执行预创建。该选项不向浏览器加入命令行参数，不改变其他着色器的查找规则。普通创建仍使用应用提供的字节码及 DXVK 的校验与缓存键。配置不匹配时，应用按需创建自己的着色器，预建项可能浪费资源。在启用句柄生命周期追踪的设备上继续持锁管理引用计数。关闭此功能可在启动应用之前移除 `EVQ_AV1_GPL`。

准备与绘制的耗时分别测量。12591 的诊断计时和 12592 的无插桩首播是独立数据集。首播必须以浏览器报告的丢帧数为准。参见 [窗口呈现复测](../../../openspec/changes/measure-windowed-video-cadence/results.md)。

## 接口与同步

- Triton 查询独立的私有 COM 接口。Video1 提供借用的逻辑设备、视频队列、提交锁和时间线。Video2 增加按图像获取上次图形提交与发布解码完成值的接口。未提供相应版本时不启用该实验模式。原 DXVK 互操作接口的虚表布局保持不变。
- 借用方不销毁设备。提交锁仅保护共享队列的外部同步，等待单槽 fence 时不占有该锁。图形、解码和必要的独立传输队列以并发共享方式访问合格的 NV12 图像。禁止对这些图像使用会改变底层句柄的内存搬迁。
- `queued` 使用两个单写者时间线。图形队列在交还纹理后发信号，视频队列等待该值后写入，再发布完成值。DXVK 的命令流在下次访问对应图像时加入等待。同一命令列表对同一时间线只保留最大值。即便 CPU 已经看到完成数值，也要保留 GPU 侧内存可见性依赖。
- 依赖跟踪粒度为整个 Vulkan 图像。数组层用于 DPB 参考校验和事件关联，层之间仍可能互相等待。外部共享纹理保留保守同步。切换输出布局只允许在重建且所有在途工作回收之后。
- 符合要求的私有数组以 AV1 Profile 0 的视频用途创建，编码尺寸与纹理分配尺寸分别校验。后者允许 1920×1152 以适配 1080p 的填充。DXVK 视频处理在实验路径上补足有限范围 NV12 色度缩放。显示端仍可能执行 WDDM Blt 暂存和 CPU 复制。

## 直写约束

[Vulkan 对视频图像的创建约束](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageCreateInfo.html#VUID-VkImageCreateInfo-pNext-06811)要求创建标志包含在对应视频格式返回的能力中。测试的原生 NVIDIA 和 Venus 在这一配置下都返回 `imageCreateFlags=0`。解码数组未使用 `MUTABLE_FORMAT`，DPB 视图只声明视频用途。采样视图使用整个 NV12 格式和 `VkSamplerYcbcrConversion`。这与 [D3D11 解码数组的 SRV 限制](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_bind_flag)一致。

采用单路逐行 NV12 到 BGRA8 的视频处理路径。按上下文复用管线和不可变采样器，按输入视图复用描述符。命令列表持有它们直到 GPU 完成。着色器按源矩形采样并限制边界，支持 BT.601、BT.709、有限和全范围。缩放不会读取填充行。未满足转换、色度采样或视频格式条件时，在会话开始时选择复制。多流、旋转、隔行和其他目标格式没有接入这条直写处理路径。使用这些格式的应用应选择 `async` 或原兼容路径。

在 Linux 上可用以下命令运行独立的可见颜色校验。传入已经应用两份补丁的 DXVK 源码路径。需要 Vulkan 1.3、AV1 视频扩展、支持 YCbCr 的设备、Vulkan-Headers、C++20 编译器、glslang 和 Python 3。脚本直接编译该补丁的管线及着色器，在 14 层数组中选择两层，从非零源位置裁剪、放大并写入偏移视口。每层比对 4,096 个 BGRA 像素，每通道容差 1。该检查不包含真实码流解码，解码回归见 [Venus 文档](../venus/README.md)。

```bash
python3 -B video/tests/dxvk_nv12.py "$DXVK_PATCHED" --include "$VULKAN_HEADERS/include"
```

Windows 实测还有一个兼容性要求。Edge 的 ANGLE 会在带有 `D3D11_BIND_SHADER_RESOURCE` 的解码数组上请求 R8 和 R8G8 平面视图。拒绝该请求会使 Edge 报 `Error allocating ShaderResourceView` 并退出 GPU 进程。应在独立进程中按实际调用验证，不能仅凭绑定标志文档推断应用行为。

[平面视图适配](../triton/av1_planes.h)先保存描述，真正绑定时才分配普通采样纹理。请求一个切片时只分配一层，两个平面共用一次 NV12 GPU 复制。多层视图共用一个兼容数组。设备按六个着色器阶段和槽位持有引用，写入当前绑定的层时立即同步，写入未绑定的层时只标为失效。后续读取才复制最新内容。单独统计 `plane-view`、`plane-bind`、`plane-copy` 和 `plane-allocate`，禁止将解码直写计数等同于整条渲染链零复制。

## 诊断

性能测量保持 `EVQ_AV1_TRACE` 未设置或为 `0`。以下步骤仅在受控诊断轮使用。需要已初始化且按本项目 IV42 布局预留空间的共享文件，采集前后保持写入进程静止。多适配器时逐个准备、逐个收集，保留有事件的文件。诊断记录中没有媒体内容或来宾内存地址。

```bash
python3 -B video/tools/venus_capture.py arm "$BAR"
# 在独立客体进程中设定 EVQ_AV1_TRACE=1，完成一次播放后退出该进程
python3 -B video/tools/venus_capture.py collect "$BAR" "$OUT.avt"
python3 -B video/tools/venus_timeline.py "$OUT.avt" --csv "$OUT.csv" --links "$OUT.links.csv" >"$OUT.json"
```

采集器只写入 IV42 首个控制块与输入区之间的空隙，从偏移 8192 开始。事件头 16 字节，每条记录 48 字节。收集时拒绝覆盖旧文件，溢出、未完成记录或无效时钟不作为有效统计。长片需要按容量分轮。没有预先准备的记录头时，客体不会写入诊断记录。

`--links` 根据进程、资源 ID 和 NV12 层，关联每次成功的 VideoProcessor 读取与最近完成的 `EndFrame` 或上传。输出中的时间差是两次调用之间的时间，包括播放器预排队。解码提交号和媒体 PTS 不是一一对应关系。旧驱动未记录消费层时不做推断。

若另有诊断页面的 JSON，可加 `--page page.json`。`runs` 的每个对象包含 `index`、`dropped`、`anchors` 和 `frames`。时钟样本为 `[performance.now()起点毫秒, 客体QPC微秒, performance.now()终点毫秒]`，每帧至少包含 `[回调毫秒, 媒体秒, presentedFrames]`。工具用往返最短的一组样本换算时钟，在 25 fps 样片中只将 `presentedFrames` 增量为 1 的媒体跳跃列为待解释缺口。各阶段可能嵌套，不能把重叠时长相加，也不能据此认定因果关系。

## 独立准备 NV12 管线

Video3 以单独的 IID 在 Video2 末尾增加 PrepareNv12。原接口不要求调用方认识新方法。调用方必须先成功查询 Video3。D3D11 立即上下文使用原有锁，完整初始化后才缓存对象。已有管线返回 S_FALSE，失败仅销毁尚未发布的对象。首次真实转换仍会尝试初始化。

只创建 YCbCr 转换、采样器、描述符布局、管线布局和图形管线。此时没有指定输入层，也不创建描述符池、提交绘制或等待图像。真正的输入视图仍按原路径延迟绑定。这个提示不保证宿主已完成所有编译和调度。视频处理器模块在原生 Vulkan 测试中先模拟一次管线创建失败，再在分配任何图像之前创建新管线，最后使用两个独立数组层校验颜色和像素。

实验入口和跟踪字段见 [Venus 使用说明](../venus/README.md)。不可把提示调用本身的 CPU 耗时当作端到端收益。
