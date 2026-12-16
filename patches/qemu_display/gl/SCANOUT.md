# Windows 最终桌面共享到宿主 GPU

该实验供隔离的 Linux NVIDIA 私有运行时使用，默认关闭。使用 Windows 合成完成的整个主桌面。原有应用窗口传输、解码和视频处理均保持原策略。

```text
Windows DWM → 可共享的线性主表面（必要时由 companion 提供）
            → 本帧 D3D11 完成值 → SET_SCANOUT_BLOB / RESOURCE_FLUSH
宿主         → dma-buf → EGLImage → GL_TEXTURE_EXTERNAL_OES
            → 一次 GPU 采样写入原 A/B → 后台 NVENC → 现有 RFB 发送
```

相比[二维上传双缓冲](UPLOAD.md)，共享模式下的最终桌面不经过 Windows 暂存面读回、FB_PRESENT 像素提交、VirtIO 二维传输和宿主像素上传。测试卡报告线性格式 external-only，不能把外部采样对象当作普通二维编码纹理。仍有一次全屏 GPU 采样，客机可能需要把普通渲染目标转换到线性伴随面。无需新增第三张全屏编码纹理。

## 构建

在项目根目录执行，所有输出目录必须为新的私有目录。QEMU 为已经过现有配方校验的 11.1.4 源码。配套编译工具、NVCodec 头文件和私有模块加载方式见 [UPLOAD.md](UPLOAD.md)。QEMU 可执行文件、egl-headless 和 virtio-gpu-gl 模块须来自同一批次。

```bash
export TZ=CST-8
python3 -B patches/qemu_display/prepare.py "$QEMU_SRC" "$NEW/overlay" \
    --h264 --flow --gl-texture --upload --scanout
python3 -B video/tools/desktop/modules.py "$QEMU_SRC" "$QEMU_BUILD" "$NEW/release" \
    --vnc-release --vnc-overlay "$NEW/overlay" --nvcodec-include "$NVCODEC"
python3 -B patches/qemu_display/gl/build-scanout-umd.py \
    "$MESA" "$VGPU3D" "$DDK" "$VK_INCLUDE" "$NEW/windows"
```

客机工具按 video/guest/triton/sources.json 中的 DXGI 文件散列选择构建配方。仓库基线在 triton-ddi.patch 末尾追加完成检查。构建 76 和 77 实测的现场版本还带有独立的 recycle.patch，完成检查放在该补丁末尾。两者分别校验最终源码散列。仓库基线可独立交叉编译，不能将现场版的播放数据套用到新生成的客机 DLL。它只在临时副本加入 `scanout-gate.patch`，使用本项目既有构建流程校验源文件和最终 tritonDxgi.c。原构建脚本与普通驱动保持原样。使用新 x64 用户态 DLL 重新生成测试包目录、按项目已有测试签名流程验证全部文件，在专用测试盘上安装匹配的驱动包。禁止直接用未签名 DLL 替换运行中的文件。驱动 12624 单独启用 blob 已观察到画面倒退，不能替代本轮带完成检查的构建。

## 启用和验证

1. 限定同一 GPU、主显示、未裁剪的单平面线性 ARGB8888 或 XRGB8888。宽高各不超过 4096，行距至少宽乘 4 字节，且不超过 65536 字节。显卡必须支持显式线性 dma-buf 导入与外部采样着色器。先运行下述实卡验证。
2. 仅在私有 QEMU 的启动环境添加 `EVQ_LINEAR_SCANOUT=1`。使用已有 `-display egl-headless` 环境。保留原 VNC 参数 `evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=on,evq-submit=off,evq-upload=on`，只允许受控客户端连接。正式播放关闭 evq-trace。
3. 在可回退的测试机上记录原 64 位注册表 `HKLM\SOFTWARE\vgpu` 的 `Scanout`。隔离盘中原值缺失，在加载配套驱动前设置为 REG_SZ `blob`。驱动缓存该选择，需重新加载驱动和桌面进程。实验使用从原始基盘新建的测试差分盘。
4. 首次导入的 `EVQ-Scanout active` 仅说明导入成功。连接关闭后核对 `EVQ-Shared frames` 与 `EVQ-GL offered` 一致，`EVQ-Upload` 的 transfers、gathered、uploads、errors 均为零，`EVQ-GL active_reads=0 failures=0`，`EVQ-Async copies=0`，`EVQ-Double handoffs` 与实际编码数一致或至多多一次在途交接。无加速消费者、位图首帧与终端快照不计入活动读回。退出还应核对总导入和采样计数。使用接收端逐帧内容确认方向、颜色、末帧和顺序。
5. 输入在 GPU 绘制完成后才能交还。宿主默认在采样完成处执行 glFinish，随后由原编码线程处理 NVENC。pass_us 涵盖采样及等待，排除 dma-buf 导入、客机等待和 NVENC。发送窗口、画质、码率和线程数均未调整。

## 可选的纹理复用和局部同步

使用同一批次的私有构建 77，在上面第 2 步的 VNC 参数末尾追加以下两个选项。均默认关闭，依赖 evq-upload=on，仅在共享桌面独占订阅期间应用，首个画面仍走原有冷启动。

- `evq-scan-cache=on` 会按线性 dma-buf 对象和完整布局复用已导入的外部纹理，仍重新绑定并采样最新内容。最多四个槽，每个对象最多 64 MiB。无法固定身份时走原导入。连接退出时清掉缓存，仅保留显示本身仍在用的纹理。
- `evq-scan-fence=on` 会在最后一次读取共享输入后提交 GLsync，利用恢复 GL 状态的时间让 GPU 继续工作，再确认本次读取完成。创建或等待失败、超过 16 ms 时仍用 glFinish 保护输入。该值不限制完整等待的时间。保留原来的 Windows 完成确认和后台编码交接。
- `EVQ-Import` 的 lookups 统计启用连接策略后的有效导入请求。hits 表示复用，lookups 减 hits 为新导入次数，bypass 表示未能缓存的请求。核对退出时 pinned=0、peak 不超过 4。total_us 已包含 hit_us 和 miss_us。
- `EVQ-Sync` 的 total_us 含同步调用时间，fallback 记录完整等待退回次数。这些调用已计入 `EVQ-Shared pass_us`，不要重复相加。导入请求和绘制来自不同的显示回调，计数不保证普遍相等。
- 仅回退这两项时，断开实验连接，改用未追加选项的同批次端点，或显式设置 `evq-scan-cache=off,evq-scan-fence=off` 后重连。无需修改客机。对照方法和结果见[构建 77 验收记录](../../../openspec/changes/share-desktop-reuse/results.md)。

## 测试与回退

```bash
export EVQ_TEST_QEMU_11_1_4="$QEMU_SRC"
export PYTHONPATH="$PWD/video/tools/desktop:$PWD/video/tools:$PWD/patches/qemu_display"
# 在匹配的单张 NVIDIA 显卡上启用实卡测试
EVQ_TEST_LINEAR_NVIDIA=1 python3 -B -m unittest discover -s video/tests -p 'test_desktop*.py'
python3 -B patches/qemu_display/gl/verify_snapshot.py "$NEW/overlay"
```

布局不受支持、EGL 导入失败或着色器不可用时，共享输入会被拒绝。没有冗余的客机二维像素副本可在此时自动接管。应预先保留正常的测试盘或独立控制通道。优先关机后用原测试差分盘及原私有配套构建恢复。若在原测试盘上回退，先还原客机 Scanout 原值并重新加载驱动，确认二维显示和上传恢复，再移除宿主环境开关或恢复原有构建。单独关闭宿主开关不足以回退正在运行的共享客机。

## 帧节奏诊断和显示调度

客机主表面提交的可选采集方法见[时间边界说明](../../../video/tools/desktop/PRESENT-CLOCK.md)。使用原驱动做刷新率及客户端比较。工作台默认立即显示，打开控制台页面时在地址后添加 `?cadence=1` 可试用整屏视频合并调度，移除参数后重新加载即可恢复。浏览器和 noVNC 版本要求、代价与受限场景见[对照记录](../../../openspec/changes/stabilize-desktop-cadence/results.md)。
