# 从 Windows D3D11 使用 Venus AV1 解码

这条实验路径复用 Triton 的 D3D11 视频接口。应用继续调用 `ID3D11VideoDevice` 和 `ID3D11VideoContext`。Windows UMD 将 DXVA 图像参数、参考关系、分块和码流转换成 Vulkan Video 命令。宿主的 virglrenderer 将命令交给 NVIDIA 驱动，RTX 3080 执行 AV1 硬解。Edge 和 FFmpeg 本身无需修改。

## 选择和回退

在新建目标进程之前设置 `EVQ_AV1_BACKEND`。第一次读取后，该进程固定选择策略。已在运行的 Edge 实例可能接管新开的标签页，实验使用独立用户数据目录。

| 值 | 创建解码器时 | 提交图像后 |
|---|---|---|
| 未设置、`iv42` 或未知值 | 保留原有 IV42 路径和 EVA1 宿主能力协商 | 继续走 IV42 |
| `venus` | 仅接受具备 AV1、传输队列及相应 NV12 能力的 Venus 设备。探测阶段不创建逻辑设备或视频会话 | 首个有效输入才分配资源，出错返回失败，不发送 IV42 请求 |
| `auto` | 优先 Venus，提前完成资源创建。仅在能力或创建失败且旧宿主能力有效时允许 IV42 | 保持已选后端，禁止在 GOP 中途切换 |

严格模式约束的是 UMD。浏览器仍能自行选择软件解码，必须独立查看媒体诊断和宿主计数。该设置不修改全局浏览器策略。移除变量并退出对应进程后，新进程恢复默认策略。

### GPU 输出模式

`EVQ_AV1_OUTPUT` 只在 `EVQ_AV1_BACKEND=venus` 时生效。先安装与 UMD 匹配的 [x64 DXVK 桥接组件](../dxvk/README.md)，再在独立进程中选择模式。未设置或未知值仍用原 Venus 读回。`auto` 保留原有的提前探测与 IV42 回退。旧桥接缺少所选接口时，严格 GPU 模式不悄悄切换到旧接口。

| 值 | 输出 | 等待方式 |
|---|---|---|
| `cpu` 或未设置 | NV12 回读后通过 D3D11 重新上传 | 每帧等待 fence |
| `copy` | 单个 `vkCmdCopyImage` 的两个平面区域 | 每帧等待 fence |
| `async` | 同上 | 最多三张在途，覆盖对应槽前回收 |
| `direct` | 优先直接写入私有数组，可降为异步 GPU 复制 | 图形上下文显式 Signal 和 Wait |
| `tracked` | 同上 | 查询上一份图形提交，按图像发布完成值 |
| `queued` | 同上 | 图形队列发就绪信号，按图像发布视频队列的独立完成值 |

数组直写要求使用同一图像，至少 9 层，具备相应 NV12 的 DPB、解码目标、队列共享和布局条件。单张纹理、外部共享或缺少视频用途的输出若满足传输条件，可在会话开始时选用异步 GPU 复制。输入参考仍活跃时不能切换图像或覆盖仍被引用的层。解码器重建后可在数组与单张之间切换。共享目标不走按图像的私有同步优化。超出能力范围的目标返回失败。

## 代码与生命周期

- [Triton 补丁](../triton/triton-ddi.patch)在设备初始化时接入视频 DDI，并在释放 DXVK 设备前清理缓存。[视频入口](../triton/vgpu_av1_video.c)处理能力、解码器、输出视图、`BeginFrame`、两个 `SubmitBuffers` 版本和 `EndFrame`。
- [参数转换](params.c)校验 DXVA ABI、格式、分块和码流范围，区分逻辑纹理号与 9 层参考图像缓冲区。提交成功后才更新参考表。序列头和颜色配置保存在解码对象内。
- [Vulkan 后端](av1.c)尽量借用 DXVK 提供的 `VkInstance` 和 `VkPhysicalDevice`。读回模式可以独立枚举 Venus，并创建自己的逻辑设备。GPU 模式由 [桥接接口](../triton/av1_gpu_bridge.h)借用 DXVK 的逻辑设备与解码队列，持有输出纹理的 COM 引用直到相应工作完成。
- 每个 D3D11 设备最多缓存一份已完成的 1280×720 解码器，采用原子交接。重开时清空参考历史和旧输出数组，下次提交重置视频编码状态。未分配、出错或仍在途的资源不进入缓存。设备销毁时释放空闲对象。视频处理输入视图按资源和数组层缓存，并在资源回收前释放。
- `cpu` 中 `vkCmdCopyImageToBuffer` 读回两个平面，`EndFrame` 用 `UpdateSubresource` 上传到 NV12 子资源。720p 每张 NV12 有 1,382,400 字节。选用 GPU 输出后跳过这两步。直接写入还省去 DPB 到输出的 GPU 内复制。但压缩输入、颜色转换、桌面合成和显示仍有各自的成本。
- 三槽路径在设备对齐允许时共用一块 192 KiB 的映射码流缓冲，每槽 64 KiB。仅在对应 fence 完成后才能复用。较大输入只为需要的槽扩容，每槽最大 4 MiB。三槽都改用独立缓冲后会释放小缓冲。实际显存占用还包括驱动分配粒度、DPB 和其他资源。

范围限非加密 AV1 Main、8 位 4:2:0、固定偶数宽高、128×128 至 1920×1088，并受实际设备能力限制。每次图像提交最多 4 MiB 码流和 256 个分块。需要同一图像承担 DPB、解码输出和传输源。暂不支持受保护内容、10 位、单色、胶片颗粒和超级分辨率。给定样片通过不代表所有码流和硬件均兼容。

## 单元测试和录制数据回放

从仓库根目录运行。依赖 CMake 3.20+、Python 3.8+、C11、C++17、Ninja、Vulkan-Headers v1.4.363 和含 AV1 的 MinGW-w64 13 `dxva.h`。组件默认关闭，不改变工作台启动行为。开启 CMake 开关只构建桥接库与测试程序，不会自动生成或安装整套 WDDM 驱动。

```bash
work="$PWD/temp/video-d3d11"
cmake -S video -B "$work/core" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DEVQ_ENABLE_VENUS_AV1=ON -DEVQ_VK_INCLUDE="$VK_INCLUDE" \
  -DMINGW_DXVA_HEADER="$MINGW_HEADERS/dxva.h"
cmake --build "$work/core"
ctest --test-dir "$work/core" --output-on-failure
```

`video_venus_params` 无需 GPU，覆盖参考槽、分块、错误输入与失败时输出。硬件回放另行执行。每个测试目录需提供 IV42 录制文件 `decode.bin` 和逐帧紧密排列 NV12 的 `reference.sha256`，后者每行一个摘要。命令同时测试立即创建和推迟到首张图像创建，默认重复三次。原生模式需限定正确的 ICD，Venus 模式需提前配置匹配的客体 ICD 和渲染服务。

```bash
exe="$work/core/guest/venus/evq-venus-replay"
VK_DRIVER_FILES="$NVIDIA_ICD" python3 video/tests/venus_fixtures.py "$exe" \
  --mode native "$FIXTURES"/{640x360,854x480,1280x720,1920x1080}
python3 video/tests/venus_fixtures.py "$exe" --mode venus "$FIXTURES"/1280x720
```

另一个回放程序提供独立的图形队列消费者，等待完成信号后读回验证，支持 `copy`、`async`、`direct` 和 `rebind`。`rebind` 需要至少三轮，检查数组直写、单张复制、再回到数组直写。回放程序的验证读回不属于浏览器播放路径。

```bash
gpu="$work/core/guest/venus/evq-venus-gpu-replay"
for output in copy async direct rebind; do
    python3 video/tests/venus_fixtures.py "$gpu" --mode venus --gpu-output "$output" --loops 3 \
        "$FIXTURES"/{640x360,854x480,1280x720,1920x1080}
done
```

### Windows 平面读取验证

在安装了配套用户态驱动的测试机上，选择 `venus` 和 `queued`。使用同一份 720p DDI 记录和逐帧 SHA-256 参考值。测试需要系统 D3DCompiler 47。普通模式在同一 D3D11 设备依次重建数组、单张、数组三次。`--planes` 建立逐层 R8 和 R8G8 视图，轮换绑定和解绑。`--bound-planes` 一次绑定 14 层的 28 个独立视图，后续只切换着色器，检查解码器重写后的内容。Windows 可能拒绝在解码器数组上创建单个跨层 SRV。两种着色器测试都通过计算着色器重新打包 NV12，每次展示检查完整的亮度和色度数据。

```powershell
$env:EVQ_AV1_BACKEND = 'venus'
$env:EVQ_AV1_OUTPUT = 'queued'
.\evq-venus-surfaces.exe submit.bin reference.sha256
.\evq-venus-surfaces.exe submit.bin reference.sha256 --planes
.\evq-venus-surfaces.exe submit.bin reference.sha256 --bound-planes
```

解码可直写时，VideoProcessor 直接采样输出数组。应用若另外绑定单独的平面视图，则仍可能触发额外 GPU 复制，详见 [DXVK 直写约束](../dxvk/README.md#直写约束)。显示和验证阶段的读回也要分别计量。

## 构建完整的 x64 用户态组件

先按[运行库说明](../../../patches/venus_video/README.md)准备固定版本、MinGW-w64 POSIX C/C++ 交叉编译器和两端运行库。`MINGW_HEADERS` 指向 mingw-w64-13.0.0/mingw-w64-headers/include，`VK_INCLUDE` 指向 Vulkan-Headers/include。SDK 与 WDK 分别为 Microsoft.Windows.SDK.CPP 和 Microsoft.Windows.WDK.x64 的 10.0.26100.6584 NuGet 包。头文件目录和 UMD 构建目录均须尚不存在。

```bash
work="$PWD/temp/video-d3d11"
python3 video/guest/triton/stage-headers.py "$SDK_NUPKG" "$WDK_NUPKG" \
  "$MINGW_HEADERS" "$work/headers"
bash video/guest/triton/build-umd.sh "$UTM_MESA" "$VGPU3D" \
  "$work/headers" "$VK_INCLUDE" "$work/umd"
```

`UTM_MESA` 和 `VGPU3D` 必须分别为 [UTM Mesa](https://github.com/utmapp/mesa/tree/68b837cda82b83e4778f60dc40b471b0545ea9c3) 与 [vgpu3d](https://github.com/fastchain/vgpu3d/tree/24abf2cee71fa129d88e71e4e6283c3de156db88) 的干净源码，提交号和关键文件摘要见 [sources.json](../triton/sources.json)。脚本将文件复制到独立目录，校验补丁前后摘要，输出 `vgpu_d3d11.dll` 和真实纹理验证程序 `ddi.exe`。UMD 使用单独的 Triton 补丁，不要向同一目录叠加 ICD 补丁。

完整 Windows 测试还需要现有 WDDM 设备、KMD、DXVK、匹配的 x64 ICD、按测试环境要求签名的驱动包，以及启用 Venus 的 QEMU 和同版本宿主渲染服务。原有 IV42 对照和自动回退还需要 IV42 共享区域、服务和能力协商。以上构建脚本不改动任何正在运行的虚拟机、系统驱动或签名设置。

## 验收顺序

1. 在有真实 D3D11 设备的客体中运行 `ddi.exe submit.bin out.nv12 2`，核对实际纹理子资源、重建和重放结果。此程序直接调用集成时使用的回调，不能代替系统 D3D11 验收。
2. 正式安装实验包后，先用 `evq-venus-formats.exe` 检查绑定能力，用 `evq-venus-surfaces.exe submit.bin reference.sha256` 在真实 D3D11 设备上检查 720p 样片的三次重建和逐帧结果。两者由 Windows 版 `video/guest/venus` 的 CMake 测试构建生成。用普通 FFmpeg 强制 D3D11VA。比较 150 帧以及连续时间戳的 9,000 帧各自的 PTS、字节数和软件解码 MD5。另用旧 ICD 分别验证 `auto` 与 `venus`。
3. 使用独立配置目录运行普通 Edge 网页，保留浏览器默认图形和媒体选项。单独在 `edge://media-internals` 查看解码器、分辨率和平台标记。在宿主按相同时间窗交叉核对渲染进程的 `VIDEO-EVIDENCE`、对应 PID 的 NVDEC 和 IV42 图像请求数。命令计数为稀疏输出，采样无法逐帧证明硬件占用。
4. 首播、同页重播和一分钟连续播放分别与原 Venus 读回和 IV42 交错对照。把[时序诊断](../dxvk/README.md#诊断)与截图检查放在独立轮次。记录页面可见性、播放结束事件、媒体错误、`getVideoPlaybackQuality()`、首个 `requestVideoFrameCallback` 及相邻回调间隔。回调间隔不代表显示器扫描输出时间。失败轮次必须单列，不能记为零丢帧。

```powershell
$env:EVQ_AV1_BACKEND = 'venus'
$env:EVQ_AV1_OUTPUT = 'queued'
.\ffmpeg.exe -nostdin -hide_banner -xerror -y -hwaccel d3d11va -hwaccel_output_format d3d11 -c:v av1 -i .\sample.ivf -map 0:v:0 -vf "hwdownload,format=nv12,format=yuv420p" -fps_mode passthrough -c:v rawvideo -threads:v 1 -f framemd5 .\venus.md5
Remove-Item Env:EVQ_AV1_BACKEND, Env:EVQ_AV1_OUTPUT
```

## 窗口呈现与时钟

在隔离的 Windows KVM 客体上先比较 `-cpu host` 和 `-cpu host,hv-time`。启动器对应选项见 [Ubuntu 启动说明](../../../docs/vgpu3d-backend.md)。先保持 UMD、媒体、显示模式、浏览器参数和虚拟机资源不变。切换 CPU 选项需要关机后重新启动。

在创建目标进程前设置 `EVQ_WINDOW_BLT`。仅影响该进程内使用 x64 Triton 及 DXVK 的兼容窗口 Blt，桌面翻转和 DWM 扫描输出路径不变。下表中的工作项都必须在原始 Windows 回调前完成。现有 KMD 无法在此处等待尚未结束的 CPU 写入。不能把移交线程视为已经消除整个 Present 等待。

| 值 | 行为 |
|---|---|
| 未设置、`original` 或未知值 | 保留原有的自适应双暂存图 |
| `worker` | 当前帧 Map 和复制交给工作线程，DDI 线程锁定目标。首次仍备齐三个目标槽 |
| `reuse` | 工作线程加按需创建目标槽。设备内按相同尺寸和格式复用暂存图 |
| `inline` | 同一线程完成与 `reuse` 相同的资源策略 |
| `reserve` | 工作线程加按需创建目标槽。首次申请在预算内按 64 像素向上对齐，后续同格式的小图可用较大暂存图的左上有效矩形 |

各设备同时最多一个任务、两张缓存纹理，每张最多 2,097,152 个像素。超过预算的图像使用资源自己的暂存图。小于 256 的宽或高不额外向上取整。内层 Map 仅在有效期间读取指针，完成 Unmap 后才归还缓存。不会缓存 Windows 已持有的目标句柄供其他资源使用。诊断时 `blt-map` 包含任务派发和 GPU 等待，`blt-copy` 在目标就绪后开始。`blt-allocate` 的 session 值 2 表示延后分配的输出槽，可能与 Map 重叠。工作线程不可用时同线程完成。检查独立追踪中的线程号和非零序号确认真实路径。

### 复查时间轴

在 Windows 测试环境编译 `video/tools/qpc_cost.c` 及 `video/tools/dwm_timing.c`，后者链接 dwmapi。运行前者采集 10,000 次连续读数差，后者接受采样秒数与 CSV 输出路径。独立诊断中同步启动 45 秒 DWM 采集和带 `viz,media,blink.user_timing` 的 40 秒 Edge 启动追踪。页面在起播前调用 `performance.mark("hold52-1-play")`，播放连续 60 秒的同一 AV1 样片。DDI 事件用 `venus_timeline.py` 导出 CSV。

```bash
python3 video/tools/display_clock.py edge.viz.json dwm.csv driver.avt.csv sources.csv
```

分析器对齐起播后 6 至 30 秒。DWM 的 qpcVBlank 是间断采集的最近刷新记录，不能从采样间隔推导刷新频率，也不能把交换回执当成屏幕显示凭据。正式测量关闭上述追踪、单独记录播放质量和同批宿主解码活动。恢复原路径时移除进程变量，退出对应实例并重新启动浏览器。

## Edge 首播实验入口

在已安装匹配的 12579 WDDM、DXVK 桥接组件并启用 Venus AV1 的测试客体里运行 [edge-video.cmd](edge-video.cmd)。它只为新进程选择 Venus、queued 输出和 reserve 窗口复制，关闭本项目的 AV1 事件采集。浏览器使用单独的本地资料目录 %LOCALAPPDATA%\EasyVulkanQemu\EdgeVideo，重复运行会复用该目录。打开窗口后正常访问视频页。无需修改组策略或更改日常 Edge 的快捷方式。要恢复原行为，关闭这个配置的所有窗口，从原入口打开 Edge。升级或改动参数后，先退出使用这份资料的所有进程。

该脚本在 Edge 158.0.4370.61 上使用两个进程级实验选项。[DirectCompositionSoftwareOverlays](https://github.com/chromium/chromium/blob/main/ui/gl/direct_composition_support.cc) 关闭后，视频走 NV12 平面视图和浏览器合成，减少了启动时的独立视频交换链切换。msEntityExtraction 关闭后，本次样片未再观察到页面实体提取请求引发的同步图像读回。页面内容分析能力可能受影响。该选项属于 Edge 内部实现，版本变化后可能无效。独立资料目录不会自动继承日常登录状态。保留 DirectComposition 和 GPU 加速。NV12 平面转换仍有 GPU 内复制，不属于端到端零拷贝。本次未验证 HDR、受保护内容或其他分辨率。

### 首播调度复查

采集带 media、blink.user_timing、viz、toplevel 和 gpu 类别的 Edge JSON 追踪。在同一次播放时采集 Windows [CSwitch](https://learn.microsoft.com/en-us/windows/win32/etw/cswitch) 和 [ReadyThread](https://learn.microsoft.com/en-us/windows/win32/etw/readythread) 事件。采集器单独运行，浏览器使用普通权限。将切出、就绪、切入按客体 QPC 微秒导出为 CSV，字段至少包含 qpc_us、tid、event、state。event 使用 out、ready、in。out 的 state 是 OldThreadState，其余可填 -1。使用与追踪匹配的页面记录及首播标记 hold52-1-play。对照页面时钟锚点，排除记录器丢事件、追踪截断及浏览器进程重启。

    python3 -B video/tools/edge_wake.py edge.viz.json page.json sched.csv > wake.json

分析器分别输出线程运行、已就绪、等待和无法分类的微秒数。缺失就绪证据的阻塞区间归入未知。仅列出计数增加或相邻回调相隔至少 80 ms 的窗口，同时保留首播对应任务总数与最大耗时，方便复核零丢帧的测试。嵌套调用的时间不能相加。事件重叠仅用于定位，必须通过分开切换两个选项复测因果关系。正式丢帧率使用无追踪的独立播放。

## 12580 首秒实验

新选项需要重新构建并安装匹配的 x64 用户态驱动。默认路径不变。配置仅供启用 Venus AV1 和相应 DXVK 组件的测试客体使用。

| 进程环境 | 行为 |
| --- | --- |
| EVQ_AV1_PLANES=packed | 第一次真正绑定单层 NV12 平面时，为符合预算的解码输出分配一个可采样数组。Y 和 UV 共享层内副本。仍然按层判断是否需要复制。 |
| EVQ_WINDOW_BLT=adaptive | 沿用 reserve 的暂存图和按需分配方式。申请新目标时后台映射与分配重叠。目标已有分配时，调用线程直接映射并复制该帧。 |

可采样数组与解码 DPB 分离。只有偶数宽高且逻辑 NV12 负载不超过 24 MiB 的数组可选择紧凑存储。1280×720×14 的逻辑负载约 18.46 MiB，显存实际占用还取决于驱动布局。一次预留更多层可能增加首次分配延迟和显存占用，尤其是浏览器很快切换到 VideoProcessor 时。仅创建视图但不绑定不会分配。单层首次申请数组失败时回到分层分配。多层视图保留原先的完整数组要求。窗口路径始终在本次提交前完成复制和解映射，不能用旧帧替代本次提交。

### 普通 Edge 启动实验

12580 上的先导轮曾走 IV42。后续在隔离子盘用同一测试账户和原有 Edge 资料复核，普通浏览器入口能继承 Venus 设置，停用后确认用户配置已恢复。12581 至 12583 都存在首播丢帧。提前离屏转换缩短了诊断轮的视频区域首次 Map，首帧成本和实际丢帧仍需分开评估。不要在日常账户上启用这些实验策略。具体测量与边界见 [验收记录](../../../openspec/changes/measure-windowed-video-cadence/results.md#ordinary-edge-and-shared-presentation)。

Edge 可能复用用户会话中的现有进程。仅在启动子进程时传入环境变量，不足以证明已有 GPU 进程选择了 Venus。可以在专用测试账户下使用 [video-profile.cmd](video-profile.cmd)，它只设置驱动环境，不设置 Edge 功能开关、浏览器策略和用户资料。此方式影响该用户后续启动且使用相关驱动的应用，包括浏览器以外的应用。请先保存工作。不要在宿主 Windows 或没有对应驱动的虚拟机里启用。

    video-profile.cmd status
    video-profile.cmd enable

注销测试用户再登录，然后从原快捷方式启动 Edge。可通过宿主渲染进程的解码命令和 NVDEC 采样确认路径。脚本选择 venus、queued、packed、adaptive，关闭 AV1 插桩。若发现现有用户或机器级同名设置，脚本不会覆盖它们。状态命令检查保存的环境配置，不能确认当前进程已继承它。需要恢复时运行以下命令，再注销和登录。已由用户更改的值会保留。

    video-profile.cmd disable

该实验不会关闭 Edge 的软件叠加层或页面实体提取功能。比较浏览器开关时，使用独立资料，保持窗口和视频尺寸一致。普通启动使用原有资料及窗口，热缓存和进程复用可能影响后续结果。应独立报告它的第一次和后续访问。

### 时间和正确性

venus_timeline.py 的每次播放记录会在存在 playMs 的情况下生成 startup，选取从调用 play 到其后 1000 ms 内开始的事件。plane_layers 是每次平面分配的层数，plane_allocate_us 为分配调用耗时之和。map_threads 只将能匹配同一进程内唯一包含区间的映射，按是否与呈现调用同线程归类。无匹配或存在歧义的事件归为 unknown。首秒丢帧使用媒体时钟不超过 1.0 秒的最后一次质量计数，不能用上述驱动耗时窗口代替。

在真实测试客体中选择 packed 后，分别执行 --planes 和 --bound-planes。两次都应验证全部 150 帧 SHA-256，每次回放分配一个 14 层采样数组。性能测试关闭插桩，另用暂停截图核对最终显示。

分析同步时使用 startup.destination。count 与 total_us 统计延迟申请的窗口目标，排除暂存纹理。只有在调用线程上能匹配唯一呈现区间，且进程、资源和序号能对应唯一映射时，才计入 matched。after_map_us 仅统计该组申请在 Map 返回之后仍占用的时间。映射追踪从提交复制前开始，包含工作线程调度和等待。两个耗时存在重叠，不能相加。

## 12581 窗口呈现实验

只有显式选择下列驱动环境时才会改变读取方式。请使用独立的测试机。两项均不改变 Edge 浏览器的启动选项、用户资料或 DirectComposition 功能。首次运行前需确认已有 Edge 进程是否已继承相同的驱动环境。

| EVQ_WINDOW_BLT | 窗口 Blt 的行为 |
| --- | --- |
| adaptive | 12580 的对照组，先同步辅助纹理，再读回 |
| direct | 尺寸和格式相符的单采样私有后缓冲直接复制到暂存图。失败时重新同步辅助纹理，再执行原有读回 |
| submit | 在 direct 的基础上，发出暂存复制后立即 Flush，保持当前帧写入、解映射和提交顺序 |

保留辅助纹理的创建、共享注册和生命周期。没有在不同窗口间复用内核分配。主显示、非 Blt 呈现、多重采样解析等场景仍走兼容路径。没有向浏览器承诺新的硬件叠加能力。

时间线中 backbuffer 为窗口呈现资源创建，可能包含 companion。blt-submit 为命令复制及可选 Flush，blt-lock 为目标锁定，blt-wait 为实际调用 Map 的耗时，blt-map 从发出复制前一直到 Map 返回。blt-source 表示成功交付的读回，session 为 1 表示直接读取私有源。blt-fallback 记录尝试私有读取后发生的失败回退。各项可能嵌套，不能相加。诊断时需要核对执行路径、设备错误、解码命令和截图，正式复测不启用追踪。

### 12582 与 12583 的独立实验

- 12582 起可用 `EVQ_WINDOW_BLT=spare`。它沿用 adaptive 的同步策略，每个支持多线程的内部设备最多保留一张新建、未注册的共享后缓冲候选。仅支持至少 256×256、逻辑负载不超过 8 MiB 的单级单层单采样 RGBA8 或 BGRA8 UNORM。只在描述完全一致时移交所有权，未就绪就按原逻辑创建。spare-prepare 是后台创建，spare-hit 与 spare-miss 是前台获取尝试。预建可能与解码和呈现争用 GPU 队列。
- 12583 可独立设置 `EVQ_AV1_VP_WARM=1`。首次发布受逐图像同步保护的私有 AV1 直写图像后，使用相同内层 VideoProcessor 实现提交一次 16×16 离屏转换。该转换不产生可见帧，不额外调用 Flush 或 Map。vp-warm 的 info 为 HRESULT，耗时只覆盖 CPU 调用。应用仍会执行其全部 VideoProcessor 操作。
- 两项均默认关闭，驱动环境变量只对继承它们的进程有效。不要给普通 Edge 增加临时资料目录或功能开关。验收时使用已有专用本地资料，先完成浏览器首次运行，分别确认无旧进程、测试页在前台、实际后端为 Venus。不要结束用户正在使用的浏览器。

时间线的 startup.transfers.by_size 按提交的实际宽高列出配对结果。submit_us 含可选 Flush，before_map_us 从提交调用结束算至 Map 入口，map_us 为阻塞 Map 的墙钟时间。present_us 包含前述阶段。匹配有歧义时仅累计 unmatched。相同尺寸可能来自不同交换链，独立核对视频显示区域与调用顺序后再解释首个样本。不得从 Map 耗时单独推断 GPU 执行、着色器编译或操作系统调度的占比。

### 12584 独立准备管线与采样数组

这些驱动选项均默认关闭。需要本仓库同版 x64 UMD 与 DXVK，显式选择 Venus 后端和 queued 输出。仅用于隔离的测试系统。无需修改浏览器功能、资料路径或命令行。

| 进程环境变量 | 值 | 行为 |
| --- | --- | --- |
| EVQ_AV1_VP_PREPARE | decoder | 在第一个解码器成功打开时尝试创建 NV12 转换管线 |
| EVQ_AV1_VP_PREPARE | device | 在设备桥接初始化时准备，可能影响不播放视频的设备 |
| EVQ_AV1_VP_PREPARE | off 或未设置 | 保留原延迟创建行为 |
| EVQ_AV1_EARLY_PLANES | 1 | 对符合 packed 约束的读取器提前分配采样数组，仍受 24 MiB 逻辑上限约束 |

指定有效准备时机时，禁用旧的 VP_WARM 额外绘制。无需读解码层，准备失败仍可延迟创建。提前分配数组失败仍可在真实绑定时重试。排查时保持其他参数相同，优先设 EVQ_AV1_PLANES=packed、EVQ_WINDOW_BLT=adaptive、EVQ_AV1_VP_WARM=0。普通网页验证需确认浏览器进程确实继承了这些驱动选项，启动前没有旧进程。默认用户配置脚本没有自动启用实验开关。

vp-prepare 的 seq 取 1 或 2，分别表示设备或解码器时机。info 为 HRESULT，aux 是准备调用耗时，单位微秒。设备时机的报告在解码器打开时发出，事件位置并非准备的实际开始时间。plane-allocate 的 session 为 1 表示读取器构造期的提前分配。

### 独立首播验收

用同一份 1280×720、25 FPS、6 秒的普通页面结果，每次重新启动浏览器。将同一配置下的结果文件逐一传给 tools/edge_startup.py。工具只取首播，拒绝重复轮次、丢失时间样本、插桩锚点、强制绘制和失焦窗口。它使用 requestVideoFrameCallback 提供的时间戳判断首秒相邻回调间隔，包含跨过首秒边界的一对。它不会把起播到首回调的延迟计入间隔。丢帧来自浏览器的视频质量计数。cadence_pass 仅判断至少十轮、总丢帧率低于 1% 且每轮首秒间隔不超过 80 毫秒。实际解码进程、普通启动参数和可见像素还需另验。

时间线的 handoff 取首次视频处理前 40 毫秒至后 80 毫秒，合并同线程的后缓冲创建与呈现区间。12585 增加 window-image、window-export、window-allocate 与 window-resident 诊断，分别记录内部纹理、共享导出、运行时分配和驻留请求。每个阶段的 session 为调用是否成功，seq 为本进程内创建序号。window-image 的 view 为是否复用。额外共享辅助纹理创建会落入未细分时间。仅使用 window_costs 中 matched 为真的分段，不从驻留请求耗时推断 GPU 何时完成工作。

### 共享窗口与复制完成诊断

12587 的 EVQ_WINDOW_BLT 增加以下可选值。对照组用 adaptive，测试前结束已有的测试浏览器进程，保持其他参数一致。去掉该环境变量即可恢复原默认选择。

| 值 | 相对 adaptive 的变化 |
| --- | --- |
| pair | 首次遇到合适的共享描述时，在前台创建前调度另一张纹理。独立两槽，最多各 8 MiB 逻辑像素。 |
| hint | 最多观察 12 次 NV12 亮度平面的裁剪区或视口。从窗口描述推导视频尺寸，一次异步建立两个候选。 |
| fence | 复制后在设备私有时间线上发信号，锁定目标后查一次完成值。 |
| pair-fence | 同时启用 pair 和 fence。 |

仅多线程设备上的单层单采样共享 32 位彩色纹理有资格预建。尺寸提示只用于发起工作，正式取用必须完整匹配。候选尚在准备时不等待，也不回收已交付纹理。预建会增加并发分配和显存压力。

在 DDI 诊断中，window-hint 的 session 为 0、1、2 时分别表示无匹配、裁剪区和视口，info 和 aux 为宽高。blt-signal 的 session 为 1 表示发出成功。blt-poll 的 session 为 0、1、2 时分别表示尚未完成、完成和设备移除。blt-retry 记录非阻塞映射仍忙后进行的常规映射。工具按进程、线程、提交序号、资源和尺寸关联。信号只表明内部复制进度，程序始终在映射成功后读取当帧，解锁后才呈现。

handoff.surfaces 按实际提交的宽高拆分同一呈现线程的切换窗口。每个 Present 只匹配一个 blt-submit，再按进程、资源、序号、尺寸、字节数和时间约束核对映射与复制。工作线程可以不同于提交线程。wait_us 和 copy_us 已包含在 present_us 内，不能累加。跨窗口边界的调用先核对完整子事件，再裁剪时间。covered_us 对创建和呈现取区间并集。出现 unmatched_surfaces 时，不应用分尺寸结果解释整个窗口。
