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

## 代码与生命周期

- [Triton 补丁](../triton/triton-ddi.patch)在设备初始化时接入视频 DDI，并在释放 DXVK 设备前清理缓存。[视频入口](../triton/vgpu_av1_video.c)处理能力、解码器、输出视图、`BeginFrame`、两个 `SubmitBuffers` 版本和 `EndFrame`。
- [参数转换](params.c)校验 DXVA ABI、格式、分块和码流范围，区分逻辑纹理号与 9 层参考图像缓冲区。提交成功后才更新参考表。序列头和颜色配置保存在解码对象内。
- [Vulkan 后端](av1.c)尽量借用同一 DXVK 设备公开的 `VkInstance` 和 `VkPhysicalDevice`。拿不到互操作接口时才独立枚举 Venus 适配器。解码器持有私有逻辑设备、队列、视频会话和资源。没有导入 DXVK 逻辑设备或合成纹理。
- 每个 D3D11 设备最多缓存一份已完成的 1280×720 解码器，采用原子交接。重开时清空参考历史，下次提交重置视频编码状态并丢弃旧 DPB 内容。未分配、出错或仍在途的资源不进入缓存。设备销毁时释放空闲对象。保留缓存会占用显存。
- 当前输出由 `vkCmdCopyImageToBuffer` 读回两个平面，等待本次提交的 fence 后，`EndFrame` 用 `UpdateSubresource` 上传到调用方指定的 NV12 子资源。720p 每张 NV12 为 1,382,400 字节。这里仍有读回、同步等待和重新上传，未实现解码纹理到合成器的零拷贝。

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
2. 正式安装实验包后，用普通 FFmpeg 强制 D3D11VA。比较 150 帧以及连续时间戳的 9,000 帧各自的 PTS、字节数和软件解码 MD5。另用旧 ICD 分别验证 `auto` 与 `venus`。
3. 使用独立配置目录运行普通 Edge 网页，保留浏览器默认图形和媒体选项。单独在 `edge://media-internals` 查看解码器、分辨率和平台标记。在宿主按相同时间窗交叉核对渲染进程的 `VIDEO-EVIDENCE`、对应 PID 的 NVDEC 和 IV42 图像请求数。命令计数为稀疏输出，采样无法逐帧证明硬件占用。
4. 首播、同页重播和一分钟连续播放分别与 IV42 交错对照。记录页面可见性、播放结束事件、媒体错误、`getVideoPlaybackQuality()`、首个 `requestVideoFrameCallback` 及相邻回调间隔。回调间隔不代表显示器扫描输出时间。失败轮次必须单列，不能记为零丢帧。

```powershell
$env:EVQ_AV1_BACKEND = 'venus'
.\ffmpeg.exe -nostdin -hide_banner -xerror -y -hwaccel d3d11va -hwaccel_output_format d3d11 -c:v av1 -i .\sample.ivf -map 0:v:0 -vf "hwdownload,format=nv12,format=yuv420p" -fps_mode passthrough -c:v rawvideo -threads:v 1 -f framemd5 .\venus.md5
Remove-Item Env:EVQ_AV1_BACKEND
```
