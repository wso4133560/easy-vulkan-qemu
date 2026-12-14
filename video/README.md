# 可选的视频解码模块

这个目录把设备预热、解码会话、帧输出和客体纹理准备分开。只编译通用部分不需要 Qt、显卡或 Windows。根工程的 `EASY_VULKAN_QEMU_BUILD_VIDEO` 默认为 `OFF`，启用后仍须按平台选择后端。工作台不会自动启动服务或安装驱动。

## D3D11 与 Venus Vulkan Video

[Windows D3D11 AV1 入口](guest/venus/README.md)和[两端运行库补丁](../patches/venus_video/README.md)提供按进程选择的实验路径。默认仍使用 IV42。安装匹配的 [DXVK 桥接组件](guest/dxvk/README.md)后，`EVQ_AV1_BACKEND=venus` 配合 `EVQ_AV1_OUTPUT=queued` 可以把解码结果直接写入合格的 D3D11 NV12 数组。其他合格的输出可走一次 GPU 内复制。这里的直接写入只覆盖解码输出到视频处理输入这一段，桌面显示可能仍有读回。

[五种模式的 Edge 实测结果](../openspec/changes/pipeline-d3d11-venus-output/results.md)分别列出首播、同页重播、连续播放及约 6 秒后的丢帧率，另含独立诊断和硬解证据。

## IV42 数据路径

```text
Windows 客体                                           Ubuntu 宿主
Edge / D3D11
    │
已支持 IV42 的 UMD ──── OPEN / PICTURE / CLOSE ───────► 槽与流
    │                                                       │
    │                                              解码器池 ── NVDEC
    │                                                       │
    │                                     ┌──────── 已映射 NV12 帧
    │                                     │                 │
    │                                     │          同步二维拷贝
    ├─ UpdateSubresource ◄─────── IV42 当前槽的输出区 ◄─────────┘
    │                                     │
    └─ DXVK / Venus / WDDM                └─ 宿主独立回放可改走 Vulkan 图像
           │                                       和离屏 GPU 转色
           └─ 显式 Vulkan 层可提前准备尚未交付的图像和专用内存
```

普通网页能使用宿主策略，前提是 Windows 驱动已经会提交 IV42 视频请求。系统自带的任意虚拟显卡不会因此获得 NVDEC。Windows 进程的 NV12 预建层另外启用，不要求页面调用专用 API。现有路径仍有 GPU 到共享内存的拷贝以及 Windows 纹理上传，宿主互操作实验没有改变客体的呈现方式。

| 责任 | 源文件 | 扩展约束 |
|---|---|---|
| 帧布局和输出 | `include/evq/frame.hpp` | 由本次请求提供带容量的目标。拷贝完成后才能返回 |
| 生命周期 | `include/evq/decoder_pool.hpp`、`context_source.hpp` | 工厂只分享设备状态。每份租约独占一个解码器 |
| 能力和内存限额 | `decode_limits.hpp`、`page_budget.hpp` | 以完整宏块和完整系统页计费，数值先检查溢出 |
| AV1 适配 | `src/av1_params.hpp`、`include/evq/surfaces.hpp` | 解析 DXVA，隔离逻辑纹理编号与硬件表面 |
| 硬件和输出端 | `src/nvdec.cpp` | 映射区仅在 `Nv12Sink::consume` 期间有效，异常也要解除映射 |
| IV42 适配 | `src/iv42_bar.cpp`、`src/worker.cpp` | 每槽一条在途请求，完成序号按 release 语义发布 |
| Windows 预建 | `guest/layer.c`、`guest/cache.c` | 通过 Vulkan 加载器分派。只移交未绑定、未导出的新资源 |
| 宿主实验 | `tools/` | CUDA 与 Vulkan 设备 UUID 相同，双向信号量同步 |

## 构建

以下命令在仓库根目录执行。需要 CMake 3.20 以上、C++17 和线程支持。构建目录可以另选。运行测试时请保留 Python 断言。

```sh
cmake -S video -B build/video-core -DCMAKE_BUILD_TYPE=Release
cmake --build build/video-core
ctest --test-dir build/video-core --output-on-failure
```

### Linux 宿主

使用 64 位小端 Linux、Python 3.8 以上、`libatomic.so.1`、nv-codec-headers 和包含 AV1 定义的 MinGW `dxva.h`。从后者生成构建目录内的 ABI 声明。验证环境使用 nv-codec-headers n12.2.72.0 和 MinGW-w64 13 的头文件。运行实际解码时需要 NVIDIA 驱动提供 `libcuda.so.1`、`libnvcuvid.so.1` 和 AV1 硬件支持。

```sh
cmake -S video -B build/video-host -DCMAKE_BUILD_TYPE=Release \
  -DEVQ_ENABLE_NVDEC=ON \
  -DNV_CODEC_INCLUDE="$NV_CODEC_INCLUDE" \
  -DMINGW_DXVA_HEADER="$MINGW_DXVA_HEADER"
cmake --build build/video-host
ctest --test-dir build/video-host --output-on-failure
```

`NV_CODEC_INCLUDE` 指向包含 `ffnvcodec/` 的目录，`MINGW_DXVA_HEADER` 是 `dxva.h` 的完整路径。头文件安装在标准搜索路径时可省略这两个选项。没有显卡也可以运行主机 CTest。硬件回放是下面单独列出的命令。

### Windows 64 位

使用具备 C11 支持的编译器、Vulkan 头文件及 `vk_layer.h`。示例按 PowerShell 和 Ninja 编写，实测为 MinGW-w64。交叉编译需要配置 Windows 工具链，测试程序要在 Windows 运行。

```powershell
cmake -S video -B build/video-win -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DEVQ_ENABLE_VK_LAYER=ON "-DEVQ_VK_INCLUDE=$env:VULKAN_SDK\Include"
cmake --build build/video-win
ctest --test-dir build/video-win --output-on-failure
```

加入 `-DEVQ_TEST_VK_DEVICE=ON` 可运行真实设备检查，需要 Vulkan 加载器、导入库和 1.2 以上的兼容设备。测试会创建并绑定 14 张 NV12 图像，逐个导出不同的 KMT 句柄，核对自动学习、显式提示、禁用和低预算。没有符合条件的设备时返回 77，在 CTest 中显示跳过。常规测试使用模拟分配器，能覆盖失败与并发退出。

## 运行 IV42 服务

一台虚拟机使用一个独立服务。先用独立文件试运行，不要把已有虚拟机的文件当新文件创建。

```sh
area=$(mktemp -d)
truncate -s 32M "$area/bar0.mem"
build/video-host/evq-video-host --bar "$area/bar0.mem" --initialize
```

正常启动会给每块共享区打印一行 `READY`。服务在前台等待。测试结束且客户端已退出时按 Ctrl+C。一个进程接受 1 至 12 个 `--bar` 参数，每块 32 MiB、两个槽。文件必须已经存在、是普通文件、大小精确且可独占加锁。

- `--initialize` 仅接受全零的新文件。
- `--adopt-idle` 用于接手已初始化的文件。先暂停外部请求、关闭所有播放、确认槽已释放，再停止旧服务。新服务会检查所有共享区的协议、世代号、所有者和请求完成序号。接管保持原有序号和世代号。文件锁无法阻止客体在切换时突然发起请求。
- 回退时同样保持客体静默，等待所有槽空闲，正常停止新进程，以原 IV42 服务的接管模式重新打开相同文件。禁止两个服务同时服务同一映射。

| 参数 | 默认值 | 作用 |
|---|---|---|
| `--profile auto` | 自动 | 有空闲设备时按缓存的硬件能力判断。无结果或不匹配时同步验证 |
| `--profile strict` | 可选 | 首见参数先实际创建成功再应答。可排查设备能力声明与创建行为差异 |
| `--profile WxH` | 可选 | 启动阶段实测该尺寸并释放临时资源。未列出的尺寸仍能按需验证 |
| `--device N` | 0 | 选择 CUDA 可见设备序号。自动模式在首次使用设备时才验证可用性 |
| `--context private` | 默认 | 活跃会话使用独立 CUDA 上下文。`shared` 允许同一服务内多路共享上下文，有尾延迟取舍 |
| `--surfaces compact` | 默认 | AV1 最多八个当前参考加一个写入表面。`identity` 保持原索引并分配 32 个表面 |
| `--output direct` | 默认 | 同步拷贝到当前槽。`staged` 增加宿主暂存与一次内存拷贝，便于对照 |
| `--pin-mib N` | 0 | 仅适用于直接输出。0 至 64 MiB，按服务限制页登记。失败自动回到普通直接输出 |
| `--hint-ms N` | 22000 | 只有客户端映射提示时的空闲保留时间 |
| `--idle-ms N` | 60000 | 播放完成后保留至多一个空闲上下文的时间 |
| `--fresh-ms N` | 1200 | 尚未使用的新解码器在池中的保留时间 |
| `--map-wait-ms N` | 0 | 收到映射提示后延迟准备，实际请求会取消未开始的等待 |
| `--timing NEW.csv` | 未启用 | 记录单调时钟下的取请求、绑定和发布时刻，文件不能已存在 |

提示、空闲、新解码器的期限要大于零。提示和新解码器期限均不能超过空闲期限。最长空闲期为 24 小时，映射延迟必须小于提示期限。

有多个视频同时播放时，`--context shared` 通过设备工厂的弱引用复用上下文，不共享码流、参考帧和输出区。只有仍处于活动期或保留期的对象持有资源。实际解码器的创建仍可能因设备或资源不足而失败。失败后撤销该参数的早期应答，后续未知参数使用同步验证。没有成功的解码和输出就不会发布有效帧长度。

`--pin-mib` 使用 CUDA 主机内存登记，按系统页向上取整，仅绑定到当前播放槽，关闭时解除。普通文件系统可能不支持登记。日志中 `registration ... bytes=0` 表示该会话没有登记。不要为了开启此选项在线替换共享文件。

## Windows 纹理准备

将 `evq_video.json` 和 `evq_video.dll` 放在同一个目录。在只供测试的非管理员终端设置进程环境，再从该终端启动目标程序。新设置必须由新进程继承。复用已经运行的浏览器进程不会改变它的环境。无需修改注册表。

```powershell
$env:VK_LAYER_PATH = (Resolve-Path .\build\video-win).Path
$env:VK_INSTANCE_LAYERS = 'VK_LAYER_EVQ_video'
$env:EVQ_VIDEO_NV12 = 'auto'
$env:EVQ_VIDEO_BUDGET_MIB = '21'
```

| 环境变量 | 默认 | 行为 |
|---|---|---|
| `EVQ_VIDEO_NV12` | 关闭 | `auto` 观察第一个成功配对，再补本批剩余对象。`1280x720` 等偶数尺寸允许提前准备 |
| `EVQ_VIDEO_BUDGET_MIB` | 21 | 整个进程共享的显式分配额度，范围 1 至 256。计入已准备、创建中和待认领内存。驱动元数据另计 |
| `EVQ_VIDEO_COUNT` | 14 | 目标批量，1 至 32。实际配额还受设备内存要求限制 |
| `EVQ_VIDEO_DELAY_MS` | 1200 | 尺寸提示模式下的准备延迟，0 至 60000。到达第一笔匹配请求时停止新的推测创建 |
| `EVQ_VIDEO_TTL_MS` | 90000 | 未使用资源在预建完成后的回收延迟，100 至 600000 |

只优化已验证的外部 NV12 图像与 KMT 专用分配组合。自定义分配器、其他用途、格式、外部句柄和扩展链仍由下层处理。自动模式不假设显存类型编号和每张图像的字节数。首次真实分配仍由前台完成。当前每个设备只为第一批匹配对象准备一次，后续调用由应用自身的资源管理和下层驱动处理。旧 UMD 的已用纹理复用与这里的新资源预建分开统计。不要把 DLL 已加载等同于每张纹理都命中。

关闭测试应用和临时终端即可撤销本次设置。如果保留同一终端，恢复之前的 `VK_LAYER_PATH` 和 `VK_INSTANCE_LAYERS` 并清除本次设置的 `EVQ_VIDEO_*` 变量。不要把实验层写入系统范围的 Vulkan 配置。

## 回放和核对

`tests/transport.py` 使用私有文件、真实宿主进程和原子控制字。其余硬件测试手工执行，先设置 `HOST=build/video-host/evq-video-host`。下面的每个输入目录必须各有一个 `decode.bin` 和一个 `reference.sha256`。测试数据、虚拟机磁盘和驱动二进制不纳入源码仓库。

```sh
python3 -B video/tests/replay.py "$HOST" "$HD" "$SD" "$WIDE" "$FHD"
python3 -B video/tests/admission.py "$HOST" "$HD" "$SD" "$WIDE" "$FHD"
python3 -B video/tests/contexts.py "$HOST" "$HD" "$HD"
python3 -B video/tests/registration.py "$HOST" "$HD"
TMPDIR=/dev/shm python3 -B video/tests/registration.py "$HOST" "$HD" --require-pin
```

- 建议按 1280×720、640×360、854×480、1920×1080 的次序设置 `HD`、`SD`、`WIDE`、`FHD`。双路共享测试有意重复同一目录。多路显存测试使用 `nvidia-smi` 按服务 PID 取样，确保有足够显存。登记测试使用 720p 或更大的样本。强制要求登记的测试仅在已确认支持的共享内存文件系统上使用。
- 每条输入记录以四个小端 uint32 开头。类型 1 的其余字段为图像参数字节数、图块数和码流总字节数，后面依次是 912 字节 `DXVA_PicParams_AV1`、每块 16 字节 `DXVA_Tile_AV1` 和码流。类型 2 的第二个字段指定展示的逻辑纹理编号，不再附加载荷。每个文件只包含一种编码尺寸。
- 参考文件按**展示顺序**保存无行尾填充 NV12 的 SHA-256，每帧一个十六进制摘要。可用独立软件解码获得，例如 `ffmpeg -c:v libdav1d -i sample.mp4 -pix_fmt nv12 -f framehash -hash sha256 -`，提取非注释行最后一列。不要比较压缩码流哈希或把所有解码提交当作展示帧。
- API 计时从服务获得请求算到发布完成，首个 PICTURE 要单独统计。硬件回放不含网页、合成器和刷新周期。真实浏览器应同时收集播放结束、`getVideoPlaybackQuality()`、视频帧回调、宿主会话计数和同一播放窗口的 NVDEC 采样。

### CUDA 与 Vulkan 互操作

Linux 构建时同时开启 `EVQ_ENABLE_NVDEC` 和 `EVQ_ENABLE_VK_REPLAY`。还需要 Vulkan 头文件及加载器、CUDA 驱动链接库、OpenSSL Crypto 和 `glslangValidator`。选择相同物理设备的 CUDA 与 Vulkan 实现，需要外部内存和信号量的文件描述符支持。

```sh
EVQ_VK_RECORDS="$NEW_RESULTS" python3 -B video/tests/vulkan_replay.py \
  build/video-host/evq-vk-replay build/video-host/color.spv "$HD" "$SD" "$WIDE" "$FHD"
```

使用空的新目录，输入目录末级名称要各不相同。`verify` 逐帧读回 NV12 和 BGRA，分别核对软件解码摘要和整数转色公式。`render` 在 GPU 上完成转色，没有应用层像素读回。两种模式都需要把解码表面上的 Y 与 UV 复制到两张 GPU 图像，并串行等待同步完成。它们验证的是单机离屏图像路径，不代表 Windows 桌面已经消费宿主图像。

## 离线分析展示时序

`tools/presentation_audit.py` 读取经过时间对齐的事件。它不依赖浏览器实现、分辨率或固定帧率。只使用目标视频流的事件。给每路播放独立的 `stream`，拖动进度或重新开始后换一个编号。时间单位为微秒，`us` 是同一单调时钟上的时间，`pts_us` 是媒体时间戳。例子中第二帧在第一次选帧前已经到达，下一次选帧时播放器跳过了它。

```csv
stream,kind,us,pts_us,duration_us
a,decode,1000,0,
a,decode,2000,40000,
a,select,3000,0,
a,submit,3100,0,
a,pending,3100,,85000
a,decode,36000,80000,
a,select,90000,80000,
a,submit,90200,80000,
```

```sh
python3 -B video/tests/presentation.py
python3 -B video/tools/presentation_audit.py events.csv --windows windows.csv
```

- `decode` 表示可展示的画面到达客户端。只有压缩码流或 IV42 请求次数时无法填这一列。每个时间戳只传一条到达通知，允许解码顺序和展示顺序不同。
- `select` 和 `submit` 表示合成器选帧与提交，同一帧重复展示时使用第一次记录。缺少配套解码通知、提交早于选帧或选帧时间逆序会报错。若没有提交事件，`selected_without_submit` 只表示缺少观测。
- `pending` 可选，记录一次画面提交到收到确认的完整区间。没有这类事件时不能据此判断没有排队。工具只看一次提交与选帧区间的最长交集，分散的短等待不累加。固定窗口另从每次选帧开始算到下一可展示时间戳的间距，检查是否一直有同一笔未完成提交。变帧率输入也按逐帧时间戳计算。
- `outside` 是没有前后两次选帧可供定位的未选中画面。程序只能看见输入中存在的画面，无法发现从未到达客户端的缺帧。若要计算端到端丢帧率，还需要独立的源序列或播放器质量计数。交换确认、回调和物理显示也要分开解释。
- 标准输出给出逐路汇总。`--windows` 只新建明细 CSV，已有文件会保留。原始跟踪可能含有页面元数据，导出时只需要上述五个字段。

### 分别核对资源等待和实际操作

可选的 `--stages` 文件使用相同的流编号和单调时钟。任意有起止时间的事件都能作为一类，例如纹理上传、队列等待、交换、像素读取。同一份跟踪内用 `stage` 区分名称。名称以英文字母开头，后续可有数字、句点、下划线和短横线，最长 64 个字符。下面三行可以搭配前面的示例使用。

```csv
stream,stage,us,duration_us
a,copy,2000,8000
a,copy,4000,3000
a,present,15000,30000
```

```sh
python3 -B video/tools/presentation_audit.py events.csv --stages stages.csv --windows covered.csv
```

- `stage_copy_us` 为两次选帧之间记录到的拷贝时间，示例中是 8,000 微秒。`pending_copy_us` 仅统计同时存在未确认提交的部分，为 6,900 微秒。相同类别内的重叠事件只计一次。跨选帧的事件会在每个区间边界裁剪。
- 所有区间都含起点、不含终点。没有某类记录的播放在对应列留空，若整路都没有提交等待记录，所有 `pending_*` 时长列留空。有观测但在这个区间没有交集时记为零。同类覆盖按并集计算，不影响上面针对单笔提交的连续等待统计。
- 同一时间可以既有拷贝又有等待。不同类别的数值不能直接相加，时钟上的交叠不足以证明因果。要判断某一任务是否必须等待，仍需同一资源或完成信号的编号。

## 支持边界和后续扩展

- 当前 IV42 数据面和 NVDEC 后端仅处理 AV1 Profile 0、8 位 4:2:0、NV12 输出，偶数宽高范围 128×128 至 1920×1088，实际还受设备能力限制。胶片颗粒、超分辨率、单色和 10 位流不在当前范围内。布局库的 P010、BGRA8 支持可供后续后端使用。
- 解码器不持有槽地址。新增硬件后端要提供独立的设备工厂、完整的兼容键、`prepare`、`clear` 和同步帧输出。异步消费必须先明确所有权和完成信号，不能在 `consume` 返回后继续借用映射。
- 紧凑 AV1 映射依赖当前画面在下一次提交前已交付，重复展示使用客体自己的纹理。采用延后取帧、跨设备或跨虚拟机共享时需要另外管理寿命、资源代次、同步和故障回退。
- [Windows Edge 实测与分析](../openspec/changes/optimize-vgpu-video-pipeline/results.md)记录了普通页面、同页重播、连续播放、显存与图形等待的测量条件和局限。
- 设计与验收清单见 [OpenSpec 变更](../openspec/changes/optimize-vgpu-video-pipeline/design.md)。接口依据可查阅 [NVIDIA NVDEC 编程指南](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.0/nvdec-video-decoder-api-prog-guide/index.html)、[CUDA 主机内存登记](https://docs.nvidia.com/cuda/cuda-driver-api/group__CUDA__MEM.html)、[CUDA 外部资源互操作](https://docs.nvidia.com/cuda/cuda-driver-api/group__CUDA__EXTRES__INTEROP.html)和 [Vulkan 同步规范](https://docs.vulkan.org/spec/latest/chapters/synchronization.html)。

### 定位 25 fps Edge 样片跳帧

在项目目录中运行 `python3 -B video/tools/edge_selection.py trace.json page.json driver.avt --numeric timing.json`。支持本项目同一份 6 秒、150 帧短片的 hold52 标记、网页 QPC 锚点和可选的 Triton 事件。缺少驱动追踪时省略最后一个输入，相关占用字段留空。保存的 timing.json 仅含白名单事件和数值信息，可代替原始浏览器追踪重复计算。首播和同页复播分别报告，正式丢帧率始终采用无追踪轮次。

工具在同一播放器内查找相邻选帧时间戳前进 120 ms 的候选，复核 Render、丢帧通知和两张缺失图像到达时间。另列出每次页面分析读回的起止时间与 GPU 主线程活动。上下文栏保留丢帧通知前 200 ms 内各类任务中与最近选帧区间重叠最长的一次，重叠相同时取总时长较长者。重叠只用于定位，不单独证明因果。

`tools/venus_placement.py` 只用于实验。由调用端确认隔离 QEMU 身份、渲染子进程、原始亲和性和组间恢复，调用 `gpu_layout` 计算同节点物理核，`plan` 按 KVM 线程编号分配，`apply` 执行并在异常时恢复已调整的线程。该实验不绑定内存。默认启动不改变调度。NVIDIA 缓存可通过[宿主启动器](../docs/vgpu3d-backend.md)单独启用。

### 分解 Edge 页面像素读回的等待

在独立诊断构建中按 [读回计时与单次预创建](tools/copy_clock/README.md) 启用 Triton 事件 77 至 81 和宿主校准标记。在项目根目录运行 `python3 -B video/tools/edge_readback.py timing.json page.json driver.avt run.clock render.srv`。同一轮需要保留页面、GPU 主线程、虚拟显卡与宿主四处证据。工具输出 Map 内的六个互斥区间和独立的创建、映射后访问耗时。实验性暂存纹理预创建仅在打补丁的隔离副本中可用，常规构建没有启用该路径。

### 分解窗口 Map 和 DirectComposition

[窗口实验说明](guest/window_submit/README.md) 给出 x64 可选补丁、开关、呈现约束和独立复测方式。edge_window 使用 edge_selection 的数字事件、同次页面 JSON、客体 AVT、双时钟采样和宿主服务日志。默认按 960×540 拆分，另可指定 1024×736 或 1024×720。命令在项目根目录执行。

~~~sh
python3 -B video/tools/edge_window.py events.json page.json bar0.avt clock.csv server.log
python3 -B video/tools/edge_window.py events.json page.json bar0.avt clock.csv server.log --width 1024 --height 736
python3 -B video/tools/edge_window.py events.json page.json bar0.avt --commits
~~~

分段以微秒计，检查同进程、资源、序号、线程和校准标记。rejected 行不参与分段分位数。--commits 只用前三个文件计算每次播放首秒与六秒内的交集。仅统计 GPU 主线程提交，工作线程的读回须落在唯一的 Present 内。输出为截到边界的时间并集，不直接表示错过刷新或呈现期限的原因。

### 窗口 Blt 的逐缓冲区完成信号

实验开关 `EVQ_WINDOW_BLT=buffer` 仅影响新进程的窗口 Blt。与 `adaptive` 对照时其余设置保持一致。未设置时继续使用既有默认路径。每个 coherent 槽拥有独立的工作项、GPU 围栏和 CPU 回执。工作线程 Map 与调用线程的分配和锁定可重叠。DDI 线程必须收到匹配资源流、槽位及 64 位代次的写入回执，并成功解锁后才交付当前缓冲区。设备移除、超时和错误回执均不能触发旧帧发布。此阶段没有提前返回到内核，也没有修改主表面翻转逻辑。

在项目根目录检查从进程启动前开始、无缺失的独立 AVT 诊断轮。

~~~sh
python3 -B video/tools/window_receipts.py diagnostic.avt > receipts.json
python3 -B video/tests/test_window_receipts.py
~~~

检查器匹配事件 85–88 与同一 Blt 的提交、锁定、Map、复制和交付记录。事件 89、回退、代次缺口、重复记录和不完整的交付会使校验失败。诊断代次只记录低 32 位，适用于短时采集。`fence_ready` 表示工作线程首次查询时已完成。`wait_us` 是目标锁定后调用方等待写入回执的时间，与 Map 和行复制存在重叠。正式播放关闭追踪，截图和诊断数据单独保存。

检查器另将每次等待区间切为六段，字段依次为 `wait_before_map_us`、`wait_map_us`、`wait_before_copy_us`、`wait_copy_us`、`wait_after_copy_us`、`wait_resume_us`。六项之和等于 `wait_us`。Map 若在调用方开始等待前已经结束，该次重叠记为零。恢复段从生产者记录完成到调用方记录等待结束，包含事件通知和恢复调度开销。

### WDDM 内核消费回执

[内核窗口实验](guest/window_present/README.md) 提供按槽位检查写入代次、消费回执和失败状态的配对驱动及复测方法。EVQ_WINDOW_BLT=queue 只让内核提前接收私有复制请求。系统实际读取窗口的路径尚未证实受同一信号约束，当前在回执和解锁之后交付。保留现有默认路径。

### 同尺寸窗口目标池

[设备级复用与系统跟踪](guest/window_present/README.md#device-local-reuse-and-system-tracing) 提供可选的 pool、pool-queue、pool-delay 实验、双窗口 D3D11 帧序检查和 Windows 图形事件采集。池仅面向适用的窗口 Blt，按设备和资源描述符管理，默认关闭。回执只覆盖私有复制，无法作为系统读取完成的证明。

[WDDM 交付与实际桌面验证](guest/triton/window_diagnostics.md) 说明如何在隔离测试构建中检查 Redirected Flip 和 DirectComposition。两种原生路径在限定更新矩形后均通过有等待与无等待对照。实验中的等待只约束同一上下文后续提交，不能阻止改写已经可见的区域。普通构建仍保留同步读回。

### GPU producer and redirected windows

在新进程中设置 `EVQ_WINDOW_BLT=gpu-sync` 或 `gpu-wait` 可以比较两种共享源交付方式。两者都要求窗口直接交付单平面、单采样、默认用法的 BGRA8 或 RGBA8 共享纹理。前者在提交线程等真实 D3D11 生产围栏，后者在同一 WDDM 上下文的 Present 回调前排入等待，工作线程观察到生产围栏后通知 WDDM。未配置时保留原有行为。仅限隔离测试，结束后清除进程环境变量并重启应用。

每设备最多六个在途槽。每槽持有独立的生产围栏、代次和源纹理引用。按内层图像或内核分配匹配重叠区域，缺少脏矩形时保守覆盖整个资源。在复用前等待该槽的回调结束及通知完成。发布后不会由工作线程再写源图像。该保护只管理本驱动的生产与通知，不能替代 Windows 对读者的所有权管理。未承诺 DWM 已读完，也不允许据此提前覆写。设备移除、等待超时或通知失败不得伪造成功，已排队的等待仍依赖系统恢复。

诊断时启用 `EVQ_AV1_TRACE=1`，使用 `python tools/window_producer.py trace.avt route.csv --csv chain.csv`。省略 ETW 文件时只检查驱动代次和完成顺序。124 记录排入生产信号，125 区分 CPU 同步、排队等待及已就绪，126 记录观察到完成的时刻，127 记录 WDDM 通知调用区间，128 记录回调区间，130 记录回退或失败，131 和 132 记录更新范围、脏矩形数和冲突数。126 不是 GPU 硬件时间戳。禁止将没有表面标识的 Composition 记录绑定到时间最近的 DWM 事件。

`video_window_visual flip --stress` 和 `video_window_visual surface --stress` 使用两个窗口、连续的半幅更新、交换链调整或合成表面替换检查最终像素。常规模式另外检查未更新窗口、连续采样和早期读数。正式播放计时必须关闭跟踪和截图暂停。

### First plane bind and window bursts

12609 新增两个进程级实验选项，默认关闭。复现前关闭已打开的测试进程，在新进程的环境中分别设置下表选项。取消变量并重新启动进程即可恢复。普通视频配置和工作台不会自动启用。

| 设置 | 条件和行为 |
|---|---|
| `EVQ_AV1_EARLY_PLANES=view` | 仅用于 Venus queued、packed 及支持多线程的设备。首次创建有效平面视图时提交一次后台分配。只创建空白 NV12 采样数组，不提前读解码数据，也不操作立即上下文。沿用每个读取器 24 MiB 的逻辑载荷上限。 |
| `EVQ_WINDOW_REFILL=1` | 仅用于 `EVQ_WINDOW_BLT=gpu-sync` 或 `gpu-wait`。在共享窗口纹理注册成功后异步准备同描述的新纹理。每设备至多保留一张，逻辑载荷上限 8 MiB。只在完整描述一致且准备完毕时使用，未命中仍按原流程创建。 |

创建视图时的锁只保护调度与关闭。首次绑定和最后一个引用释放时先关闭调度，取消未运行的工作，等待已经开始的工作。失败或取消时原来的延迟创建仍有效。注册成功的纹理不放回预建槽。两项都不依赖进程名、样片或桌面尺寸。创建了平面视图但不绑定的应用可能产生额外分配，驱动内部开销不计入上述逻辑上限。

诊断命令为 `python tools/edge_producer.py trace.json page.json driver.avt [--route route.csv]`。浏览器跟踪可先由 `edge_selection.py --numeric` 导出仅含时序的文件。工具同时核对首播与复播，记录同一播放、进程和线程上的连续三次选帧。每段的成本为区间并集，独立列不应相加。事件 36 的 session 为 0、1、2 时分别代表首次绑定、读取器创建、视图触发。lead_us 表示首次绑定开始时间减去分配结束时间，正值表示提前完成。未观察到分配时不推断命中。正式计时应关闭跟踪和抓图。

### Viz deadlines and the media clock

使用 `python3 -B video/tools/edge_deadlines.py trace.json page.json [driver.avt] --numeric timing.json` 处理带有浏览器和页面时钟锚点的独立诊断。重放时用 timing.json 替换 trace.json。工具不需要附加到浏览器进程。适用范围为 25 fps、1 倍速、每遍 6 秒的现有测试页。跟踪需要 media、viz、gpu、toplevel 和 blink.user_timing 事件，正式播放计时单独关闭跟踪。

`ack_us` 是 Viz 发出交换到收到回执的时间，包含排队及多项工作。`no_begin` 统计其中没有直接发出 BeginFrame 的垂直同步任务。`dispatch_us` 是同帧 Viz 事件至视频线程 BeginFrame 调用的间隔。`estimate.next_drift_us` 估算期限起点离下一顺序帧的显示区间有多远。`overlap_us` 列出从下一顺序帧开始四帧各自与目标窗口的交集。没有唯一帧时钟匹配、缺少媒体时间插值或实际速度偏离过大时保留空值。结果不代表 DWM 扫描时刻或浏览器内部日志。

### Unpublished successors and event completion

以下为独立的 WDDM 用户态驱动实验开关。在启动目标应用前设置，清除并重启该进程即可恢复。都无需修改浏览器命令行。

| 条件 | 开关 | 行为 |
| --- | --- | --- |
| EVQ_WINDOW_BLT=gpu-sync 或 gpu-wait | EVQ_WINDOW_REFILL=pool | 每设备两个槽，每种完整描述符至多一个尚未发布的后继纹理 |
| EVQ_WINDOW_BLT=gpu-sync | EVQ_WINDOW_COMPLETION=event | 在当前提交上使用 Flush1 完成事件，等待并检查设备状态后交付 |

两项均默认关闭，EVQ_WINDOW_REFILL=1 保留单槽策略。资源准备只处理没有初始数据的单层单采样共享显示纹理，限多线程设备、默认用途、无 CPU 访问、普通 BGRA8 或 RGBA8。宽高分别至少 256，每槽不超过 2,097,152 像素。两槽合计最多 16 MiB 的逻辑像素，不含分配器开销及已经移交的资源。工作线程只准备空白纹理，资源注册和驻留仍在调用线程。已登记的分配不回收给其他窗口。

事件路径只适用于已验证的直接同步交付条件。每槽一次只允许一个在途代次，成功消费后才能复用事件。事件创建失败沿用围栏。等待上限两秒，超时或设备移除时拒绝该帧。销毁时若仍有未送达的事件，为避免迟到的 SetEvent 命中已复用句柄，将该句柄保留到进程退出。普通成功路径会关闭事件。异步 GPU 等待和 CPU 兼容读回不受此开关影响。

诊断事件 133 与 124、125、126、128 使用相同的进程、发布槽、提交序号和代次。info 为是否收到通知，aux 为是否完成且设备正常。事件 133 包含在 126 与 125 中，三段耗时不可相加。用 `python3 -B video/tools/window_producer.py trace.avt --csv frames.csv` 校验并导出 flush_event、wait_us 和 polls。纹理命中看同一 windowId 的事件 49 的 view 字段，事件 44 只表示后台创建。使用独立关闭跟踪的播放轮次统计丢帧。

### 对齐虚拟显示时钟与浏览器选帧

隔离测试用相同的系统盘分别启动两次。scripts/vgpu3d/workbench-vgpu3d.py 的 --hv-time 仅提供参考时钟。新增的 --hv-stimer 同时启用 hv-time、hv-vpindex、hv-synic 和 hv-stimer。两者均为可选项。切换后必须冷启动客体，并核对显示驱动版本、ActivePhaseLockedVSync 和刷新率。此选项仅改变 QEMU 提供的能力，不能据此断定 Windows 每一次唤醒都经过合成定时器。依赖关系见 [QEMU Hyper-V 文档](https://www.qemu.org/docs/master/system/i386/hyperv.html)。

使用包含 guest/window_present/timing57.patch 的诊断驱动和相位锁定模式。MinGW 测试构建提供 video_window_clock.exe。只在单次诊断期间打开指定的时钟提供者，结束后停止采集，再读已关闭的 ETL。ETL 与 Edge 记录必须来自同一次开机。

~~~bat
logman start EvqDisplayClock -p "{412fcf7b-9668-4820-b9a3-f1c38cf94773}" 0x1 5 -ct perf -bs 64 -nb 4 18 -o ticks.etl -ets
rem 在此处运行带 Edge 跟踪和 AVT 的诊断回放
logman stop EvqDisplayClock -ets
video_window_clock.exe ticks.etl ticks.csv 2>ticks.log
~~~

~~~sh
python tools/edge_deadlines.py edge.json page.json capture.avt --numeric filtered.json > decisions.json
python tools/window_clock.py ticks.csv ticks.log filtered.json decisions.json > selection.json
python tools/window_export.py capture.avt > exports.json
~~~

时间单位为微秒。按 ETL 的 QPC 频率换算原始计数，target 来自同次中断时间与 QPC 的采样。timer 为从实际目标到定时器回调的差，wake 为回调到显示线程醒来的间隔，flip 为该线程醒来到通知前的处理。sample 为 Viz 使用的帧时间相对前一条通知入口的差，viz 为从该帧时间到 OnBeginFrame 事件的间隔，select 为该事件到选帧动作的间隔。lo 为视频选择窗口下界。只有半个刷新周期以内的唯一匹配才参与差分，无法匹配的选择保留 matched=false。跨层没有共同的帧标识。不能将配对结果当作物理扫描或 DWM 消费回执。页面丢帧计数也不等同于能够关联的选帧跳变数。

### 拆分共享窗口导出与驻留

| 环境变量 | 行为 |
| --- | --- |
| EVQ_WINDOW_REFILL=defer | 在双槽模式下等当前窗口纹理注册成功后再补充未发布的后继纹理 |
| EVQ_WINDOW_REFILL=layout | 在 defer 基础上为后继纹理提前取得线性布局。仅在同一纹理移交时消费一次。失配、未命中和查询失败走原路径 |

沿用 pool 的设备和描述符限制。开关默认关闭。后台任务不负责 WDDM 注册、驻留或提交完成。任何已交付纹理均不得根据尺寸或 GPU 写完信号回收。正式测量前关闭 ETW、AVT、浏览器跟踪和暂停截图。

| AVT 编号 | 测量区间 | 归属 |
| --- | --- | --- |
| 134–138 | 取共享句柄、查资源、打开、查询资源信息、关闭 | 导出 50 内的五个区间 |
| 139、140 | 前台获取布局、其中的 vkGetImageSubresourceLayout | 140 包含于 139，139 包含于 50 |
| 51、52 | 创建 WDDM 分配、确保驻留 | 与 50 顺序执行 |
| 141、142 | 驻留请求、请求返回待处理时的分页等待 | 两者包含于 52 |
| 143、144 | 后台查询、前台命中 | 以进程和工作序号配对。144 代替 139，后台时间不能加进前台 |

窗口序号在同一进程内关联。前台调用包含客户机调度、Venus 主命令环的提交与等待以及服务端工作，不能只凭该区间推断宿主 GPU 实际运行时长。预取命中只能证明本次前台省去一次同步查询。复测还需核对未命中、后台竞争、画面和整段丢帧。
