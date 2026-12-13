# 可选的视频解码模块

这个目录把设备预热、解码会话、帧输出和客体纹理准备分开。只编译通用部分不需要 Qt、显卡或 Windows。根工程的 `EASY_VULKAN_QEMU_BUILD_VIDEO` 默认为 `OFF`，启用后仍须按平台选择后端。工作台不会自动启动服务或安装驱动。

## D3D11 与 Venus Vulkan Video

新增可选的 [Windows D3D11 AV1 解码入口](guest/venus/README.md)和[两端运行库补丁](../patches/venus_video/README.md)。实验驱动可按进程选择 Venus 或自动回退，默认仍使用 IV42。新路径已通过样片逐帧校验，当前仍会读回并重新上传 NV12，播放丢帧需单独衡量。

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
