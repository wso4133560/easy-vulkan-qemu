# 在首张桌面复用后台 GL 编码器

供专用 Linux/NVIDIA 私有运行时选择，默认关闭。用于已经启用 [双缓冲](UPLOAD.md) 和 [主显示器导入能力](SCANOUT.md) 的 QEMU 11.1.4。Windows 当前在用普通二维桌面或共享显示均可。只安装这项 QEMU 补丁无需调整 Windows 驱动。

## 为什么会慢

静态桌面上的整屏订阅通常先由普通位图编码器提供第一张图。用户点播放，新的桌面更新第一次走到 GL 编码器时，还需要另一次初始化，初始化期间的更新会被合并。第一张动态图可能已经跳过片头。让首图与后续动画使用同一个后台会话，可以少开一个编码器，也能避免把首次 GL 初始化推迟到用户点击之后。代价是打开网页等首张桌面的时间可能变长。

## 条件和回退

- 只允许第一块显示器、单个连接、整屏 AVC、24 位深度、尺寸一致且按已有协议协商的连续订阅。保留现有线程、纹理轮换、栅栏、编码参数和发送上限。
- 只把最后完整发布的显示目标交给后台线程。纹理已退役时，允许在加入时把已有的完整桌面快照上传到新建的第一个目标一次。没有新增逐帧复制、额外桌面缓存或单设的预热会话。
- 未提交的二维传输、待回收的忙纹理、未发布的外部缓冲、尺寸不符、上下文切换失败都不得被当成新订阅的完整首图。部分更新、第二个客户端、停用 GL 和不能复用的画面使用原有降级处理。
- noVNC 会先请求完整画面，再完成连续更新协商。符合条件时在原有节拍器保留首次完整请求，协商成功即继续，无回复最长保留 140 ms。若收到有效的探测回复，允许延长一次至首请求后的 240 ms，容纳窄带上排在邀请消息前的指针位图。期间不持有帧额度，不等待 GPU，不暂停输入。协商慢、只有首个回复或拉取式客户端均可继续原来的位图交付。该上限只约束协商保留时间，未计实际编码和网络耗时。

## 构建和验证

使用已有的 QEMU 源码、已构建目录和 NVCodec 头文件。在独立空目录下准备以下产物。

~~~sh
export TZ=CST-8
python3 -B patches/qemu_display/prepare.py "$QEMU_SRC" "$NEW/overlay" \
    --h264 --flow --gl-texture --upload --scanout --first-gl
python3 -B video/tools/desktop/modules.py "$QEMU_SRC" "$QEMU_BUILD" "$NEW/release" \
    --vnc-release --vnc-overlay "$NEW/overlay" --nvcodec-include "$NVCODEC"
gl=patches/qemu_display/gl
python3 -B "$gl/verify_options.py" "$QEMU_SRC"
python3 -B "$gl/verify_2d.py" "$NEW/overlay" --sanitize
python3 -B "$gl/verify_snapshot.py" "$NEW/overlay"
for check in verify verify_pool verify_upload
do
    python3 -B "$gl/$check.py" "$NEW/overlay" --nvcodec-include "$NVCODEC"
done
~~~

三个私有文件 qemu-system-x86_64、ui-egl-headless.so 和 hw-display-virtio-gpu-gl.so 必须来自同一构建。不覆盖系统 QEMU。正在运行的虚拟机无法通过网页刷新更换 QEMU。

在专用启动环境保持已有 EVQ_LINEAR_SCANOUT=1、egl-headless、H.264、流控、GL、后台编码、上传和双缓冲选项。增加 `EVQ_FIRST_GL=1`。原有 evq-submit 与调试配置维持原样。取消该变量或设成 0 可关闭，重新使用旧可执行文件与配套模块也可整体回退。两种方法都在下次启动实例时生效。

用单个本地测试客户连接静态的专用桌面。以下测试需要其独立 Unix 域套接字及对应 QEMU 日志，不能在正在使用的桌面上运行。

~~~sh
python3 -B patches/qemu_display/smoke_first_gl.py "$SOCKET" "$LOG" --expect on
~~~

以同一二进制关闭开关复测，最后一项改为 `--expect off`。开启后查找 `EVQ-First resident=1` 或 `resident=0`。前者代表仍有可用的合成纹理，后者表示从已有完整快照初始化。结合 EVQ-Double、EVQ-GL、EVQ-Async、EVQ-Flow 的连接汇总确认没有增加拷贝，上游未确认峰值不超过 2。EVQ-Upload 与 EVQ-Shared 辨别当前桌面输入路径，仅有 EVQ-Scanout armed 不证明客机持续使用共享桌面。

## 首图和点击的取舍

在 60 Hz、1024×768 的 Windows 断网测试盘上，以同一二进制、12530 驱动进行六对启停比较。首张可用画面平均从约 659 ms 变为 805 ms。点击播放后看到首个运动画面约 515 → 131 ms，按最初 59 个非零内容帧号算，缺失 41.53% → 3.96%。测试等待约 655 ms 才点击，因此同时列出从加载到运动的总时间约 1,829 → 1,591 ms。依赖首张静态画面快速出现的场景可保留默认关闭。不能把启动前移的成本从端到端结果中省略。

静态末帧、慢端、强刷、取消、重连、局部更新、多观看者和尺寸往返分别检查。后续使用测试签名 12676 共享桌面的批次，尺寸往返中三个分辨率阶段均独立解码，但渲染器报描述符池告警，严格检查失败。不要仅凭帧率或可见画面判断发布条件已满足。

## 冷接入首图的时效

同时使用 --first-gl 和 --source-qp 准备的构建，可在保留 EVQ_FIRST_GL=1 及其前提下单独设置 EVQ_FIRST_LATEST=1。未设置时，编码器打开后发送原先交接的完整帧。该选项不改变网页协议和后续画面的传递，不需要把第二个编码器加入链路。运行时是否启用量化调节与该选项相互独立，组合测试使用 EVQ_SOURCE_QP=1。

首个符合条件的任务分两步完成。后台线程先通过原纹理的 GPU 完成检查，再打开编码器，不提交图像。主循环回调检查同一会话是否仍有可用的、尺寸正确且已完成发布的另一面。如有，用原有交接方式让后台等待新面自己的栅栏后编码。没有新面时继续使用已通过检查的原图。整个过程只有一个保留额度、一条任务期限和至多一张输出。停止订阅、撤销、尺寸变化、多观看者和出错复用已有的退出或恢复逻辑。这个选项不会让显卡初始化本身更快。
