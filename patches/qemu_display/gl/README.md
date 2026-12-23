# QEMU 合成纹理直送 NVENC 的最小验证

[Windows 共享桌面实验](SCANOUT.md) 说明如何用线性主表面取代桌面暂存读回和二维上传。

[可选的 VirtIO 2D 上传端双缓冲](UPLOAD.md) 单独说明配套显卡模块、启用条件、区域更新和回退。

此功能只供隔离的 Linux NVIDIA 测试运行时使用，默认关闭。构建针对 QEMU 11.1.4。保留原有 WDDM、Venus、Edge、RFB 编码 50、WebCodecs 和流控。更改位于 egl-headless 合成之后，远程传输仍是 H.264，AV1 是客体网页播放的素材。

[首张静态桌面复用后台编码器](FIRST.md) 说明如何避免点击后再次初始化 GL 编码器，以及首次出图和订阅协商的代价。

## 工作方式

1. `egl_scanout_flush` 完成整桌面 blit 和可用的光标混合。满足条件时，EGL 层把当前 `blit_fb.texture` 借给 VNC，跳过这次 `egl_fb_read`。CPU 侧不建立新桌面副本。
2. VNC 刷新回调仍受原有请求、输出节流和最多两个未确认更新的限制。背压期间只保留最新合成纹理。该路径跳过原来的 CPU 像素差分，静止内容如果仍被刷新，可能多发重复画面。
3. evq-async 关闭时，编码在 QEMU 显示线程同步完成。恢复纹理所属的 EGL 上下文，用 OpenGL 会话注册一个 GL_TEXTURE_2D，按 ABGR 输入，每次映射、提交、取回对应时间戳的压缩码流、解除映射。输出继续使用相同 NVENC P2、QP、单切片和低延迟设置。支持首帧和主动请求 IDR。
4. 结束订阅、改变像素格式或编码、加入第二个客户端、换表面或停用 GL 扫描输出时，先释放注册，再用最后的桌面补一张 CPU 快照，恢复常规位图刷新。初始化或提交失败时，当前连接退回 CPU 路径。若 EGL 上下文本身已失效，无法保证补图或释放注册，需丢弃该次测试并重新启动隔离进程。

## 构建

为已有的相同源码和编译配置准备私有输出目录。按 [NVENC 构建说明](../h264/README.md) 准备头文件。`nvinclude` 指向包含 `ffnvcodec/` 的目录。需要 NVIDIA EGL 桌面 OpenGL、NVENC、KVM，以及原有 QEMU 模块和运行时库。

```sh
stage=$(mktemp -d)
python3 patches/qemu_display/prepare.py "$src" "$stage/ui" --h264 --flow --gl-texture
python3 patches/qemu_display/gl/verify.py "$stage/ui" --nvcodec-include "$nvinclude"
python3 video/tools/desktop/modules.py "$src" "$build" "$stage/runtime" \
  --vnc-release --vnc-overlay "$stage/ui" --nvcodec-include "$nvinclude"
```

在私有目录中，必须配套加载生成的 `qemu-system-x86_64` 和 `ui-egl-headless.so`。第二个文件引用第一个文件导出的接口。不要覆盖系统 QEMU。独立验证程序用同一张 GL 纹理循环绘制四种颜色，强制一次额外的 IDR，验证 181 帧的顺序、方向和通道。该检查不代表 Windows 桌面已正常工作。

## 对照

沿用原有 `-display egl-headless,rendernode=...` 和图形设备，添加两个私有 Unix 监听地址，同一时刻只连接一个全桌面查看端。旧客户端、部分区域订阅、多个客户端、未就绪的流控或不支持的尺寸均保持原路径。

```sh
-vnc unix:/work/vnc.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=off \
-vnc unix:/work/flow.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on
```

在断开时检查 `EVQ-GL` 的每连接统计。打开后，`offered` 是跳过 CPU 桌面读回的合成次数，`frames` 是成功发送到 RFB 输出队列的 GPU 编码数，`active_reads` 是连续订阅期间走常规读回的次数。`snapshots` 单列交接快照，`failures` 非零需排查。首次协商可以用已有的 CPU 位图编码一张关键帧，此时不要将该连接计为所有阶段零拷贝。`EVQ-Flow` 记录流控，`EVQ-NVENC` 记录使用 CPU 输入的编码会话。普通路径和直读路径均应核对 RTX 3080 上对应进程的编码、解码采样。

## 边界

- 只验证专用 egl-headless、单画面、单个 H.264 客户端。活动期间 CPU DisplaySurface 可能过期，不能同时依赖 QMP 截屏、录屏或其他读取该位图的非 VNC 显示监听器。桌面上游的客体传输及合成仍然存在，CPU 仍参与码流和网络处理。
- 同步路径的编码和取码流会占用显示线程。后台模式用独立持有的纹理、GPU 栅栏及受限队列隔离等待，详见下文。不要把同一纹理的裸句柄交给后台线程同时覆盖。
- 比较画面时，使用 [画布测量工具](../../../video/tools/desktop/README.md) 获取两遍原始结果。针对本次 1024×768 桌面、左上角 (12,88) 的 960×540 画面和 360 帧参考，运行 `PYTHONPATH=video/tools/desktop python3 patches/qemu_display/gl/compare60.py "$experiment"`。目录需有 `ref709.bgra`、`raw/<id>/valid`、`client/desktop-web.bin` 和 compare.py 生成的统计。输出在 `audit/<id>`。保留原先的绝对距离阈值测量用于检查。逐帧复核要求两份互不重叠的交错像素分别识别出相同帧号，整体 RGB 均方根误差不超过 22，且与每个竞争帧的均方误差之差至少达到两个参考帧均方差的 40%。无时间先验，无帧号插值。此指标反映画布采样，不反映物理屏幕实际扫描。


[720p60 交错对照结果](results.md)

后台线程、诊断参数及回退步骤见 [异步编码说明](ASYNC.md)。

## 双缓冲直接合成

同一私有构建可通过 evq-double=on 在后台编码模式下省去额外全屏复制，默认关闭。见 [运行和复核说明](ASYNC.md#双缓冲直接合成)。

## 合成后直接提交

双缓冲之上显式开启 evq-submit=on，可在合成完成时检查额度并直接交给同一后台线程。默认关闭。配置、计数器、诊断和回退见[直接提交说明](ASYNC.md#合成完成后直接提交)。

## 可选的源头质量反馈

在单个受信任的本机网关、双缓冲和后台编码条件下，网关可以观察拥塞并请求原编码器调整质量，静止时再恢复。构建和两个运行时开关默认均关闭。见[验证、使用及回退说明](SOURCE-QP.md)。
