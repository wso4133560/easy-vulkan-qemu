# 桌面纹理后台编码与复测

[可选的 VirtIO 2D 上传端双缓冲](UPLOAD.md) 单独说明配套显卡模块、启用条件、区域更新和回退。

仅用于私有 Linux NVIDIA 运行时。EGL 管理 OpenGL 上下文，NVENC 负责硬件编码，RFB 是 VNC 的帧缓冲传输协议。AV1 内容仍由原有客体路径解码。所有桌面更新共用一条路径。

## 构建、运行与回退

遵循 [构建说明](README.md#构建)。对未修改的 11.1.4 运行 prepare.py，启用 --h264 --flow --gl-texture。依次应用 texture.patch、async.patch、double.patch 和 submit.patch，逐文件校验 13 个输出。未启用 GL 时保持原生成流程。用配套的 modules.py 重链二进制与 ui-egl-headless.so。以下独立测试都使用生成目录，第二项还需要 libepoxy 和 pthread。

```sh
python3 patches/qemu_display/gl/verify.py "$stage/ui" --nvcodec-include "$nvinclude"
python3 patches/qemu_display/gl/verify_pool.py "$stage/ui" --nvcodec-include "$nvinclude"
```

同一私有构建提供两个 Unix 套接字。一次只连接一个，避免触发多客户端兼容路径。

```sh
-vnc unix:/work/vnc.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=off \
-vnc unix:/work/flow.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on
```

默认 evq-async=off。关闭异步后恢复主线程同步 GL。再关闭 evq-gl 切回 CPU 位图输入。恢复旧版本时正常关闭隔离机，按原哈希成对选回旧私有程序与 EGL 模块，保留原 GPU 模块及库，核对实际加载路径后再启动。严禁混装或修改系统 QEMU。保留原工作区，无需重置 Git。

## 当前与后台时序

```mermaid
sequenceDiagram
 participant W as Windows
 participant M as QEMU 主循环
 participant G as EGL 合成
 participant N as NVENC
 participant V as VNC 输出
 participant C as noVNC
 W->>M: 扫描输出更新
 M->>G: blit 与光标混合
 G-->>M: 借用 blit_fb
 M->>N: 注册或映射、提交
 N-->>M: 同步等码流、复制、解锁、解除映射
 M->>V: 持输出锁追加完整更新与 Fence
 V-->>C: 非阻塞写与续写
 C-->>M: Fence 回执
 C->>C: 解码、绘制、画布采样
```

```mermaid
sequenceDiagram
 participant W as Windows
 participant M as QEMU 主循环
 participant G as EGL 生产者
 participant A as 编码线程与共享上下文
 participant N as NVENC
 participant V as VNC 输出
 participant C as noVNC
 W->>M: 桌面更新
 M->>G: 合成并复制到独占槽
 G-->>M: 生产者 GL 栅栏与 flush
 M->>A: 预留一份额度，交接槽位和栅栏
 par 显示继续
 W->>M: 新更新只保留最新脏画面
 and 编码工作
 A->>A: 等栅栏并删除同步对象
 A->>N: 绑定上下文、按需注册、映射与提交
 N-->>A: 取码流、复制、解锁、解除映射
 A-->>M: BH 通知，码流借用至下一项任务
 end
 M->>V: 校验代次，锁内追加更新并换成回执票据
 V-->>C: 原非阻塞写出
 C-->>M: 释放协议额度
 C->>C: 解码、绘制与独立采样
 M-->>A: 断开时撤销所有者，完成后退役
 A->>A: 关闭会话、删除纹理、销毁上下文
```

| 事件 | 能证实的范围 |
|---|---|
| GL 栅栏成功 | 此前的复制已经完成，允许映射。 |
| 取回对应 PTS 并解除映射 | 当前输入不再被本次编码占用。 |
| RFB Fence 回执 | 客户端已推进到对应协议位置。 |
| 绘制后动画回调采样 | 查看端画布观察到了内容。无法推出显示器实际扫描。 |

## 所有权与资源上限

原始 h264/evq_nvenc.c 是 CPU 输入适配器。生成后的 evq_nvenc.c 才有 GL 注册、evq_avc_timed 和 submit_frame。egl_scanout_flush 的合成目标仍由显示线程持有，gl/evq_egl.inc 在其当前上下文建立共享上下文并保留原 FBO、纹理和解包缓冲绑定。只有工作线程使共享上下文当前。采用 GPU 内复制以保留最后合成和回退用快照。直接轮换合成 FBO 可省一次复制，但需重构光标、尺寸变更以及位图恢复的所有权。

槽按 FREE → 主线程复制 → 已提交栅栏 → 工作线程等待与编码 → 解除映射 → 主循环接收 → FREE 轮换。每个槽在首次使用时分配并注册。C4 三个 RGBA8 槽理论用量分别为 9 MiB（1024×768）、23.73 MiB（1080p）、94.92 MiB（4K）。另外有原合成纹理、驱动对齐及内部会话。每提交一帧的逻辑复制量为宽×高×4 字节，不代表总线实测值。当前只允许一次编码，三槽没有三帧排队。双缓冲的两张图已经包括合成目标，在上述尺寸下分别合计约 6、15.82 和 63.28 MiB。

evq_gl_offer 在主循环筛选单个全屏订阅者。vnc_should_update 在原节流上加 reserved 闸门。最多一份正在编码或等待消费的结果，预留加已发布不超过两个。任务队列逻辑上最多一项，单包沿用 16 MiB 上限。忙时保留最新合成和独立强刷请求。完成回调和 Fence 归还都会唤醒最新脏画面。evq_send 在原输出锁下复制整个包再发票据，部分写继续由 vnc_client_write_plain 管理。没有额外已编码队列，也不跳过参考帧。慢客户端无限期不确认时无法保证其显示时延。

普通 vnc_worker 没有为每个连接固定一个上下文，原作业还占用显示锁。仅拆取流涉及同一 GL 会话跨线程。当前方案以单一线程管理整个会话。独立进程需要额外导出、同步和故障协议。依据 [NVIDIA 12.2 编程指南](https://docs.nvidia.com/video-technologies/video-codec-sdk/12.2/nvenc-video-encoder-api-prog-guide/index.html) 和 [13.0 OpenGL 章节](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.0/nvenc-video-encoder-api-prog-guide/index.html)，此处仍使用 Linux 同步输出，工作线程承担等待。

切换区域、编码、客户、尺寸或扫描输出时，evq_gl_leave 先取消 owner，再恢复一次位图，后续新会话首帧带 IDR、SPS、PPS 与 RFB 重置。旧代通知只投递退出信号。1 秒看门狗触发后隔离旧代并退回位图。250 毫秒 GL 栅栏超时单独处理。全局最多两个工作线程，含退役中的线程。驱动若不返回，保留资源到进程结束。原上下文本身失效时，无法保证补图。主线程首次创建共享上下文、提交复制和退出时的补图仍可能产生停顿。

## 诊断

仅诊断套接字增加 evq-trace=on。可附加 evq-delay=40 注入 40 毫秒工作线程延迟，或 evq-fail=5 在第 5 次工作线程调用前模拟失败。正式测试不附加这些参数。每连接最多 4096 条记录，断开后输出 EVQ-T，核对 rows、overflow、frames、ticket 与代次内连续 pts。EVQ-Async 记录 GPU 复制、合并、编码预留期间新合成次数、输出缓冲峰值和实际普通写字节。统计写出包含控制消息与兼容位图。时间戳为宿主单调时钟微秒，零表示未测。

```text
seq slot ticket size depth reset generation pts end offer compose input begin queued wake ready start opened registered mapped submit locked copied unlocked unmapped done consume lock append first last ack
```

seq 是最近一次合成序号，强刷可重复。generation 与 pts 一起标识会话内编码，slot 对应 C4 三槽或双缓冲的合成侧。begin 到 queued 是后台模式下主循环入队前工作，C2 用 begin 到 append。submit 到 locked 是 API 墙钟等待，无法拆成硬件时间与线程等待。first 和 last 依据普通输出字节位置，未测 TLS/SASL。客户端采样沿用 12 次最短往返偏移校准，未校准客体与宿主时钟漂移。不要将分位数相加。若正常网络下输出锁和写入 P99 达 1 毫秒并与反复长间隔重合，再评估独立发送调度。

用项目检查器复核一条诊断连接，输入为按连接分离的 EVQ-T 行和同次 EVQ-GL、EVQ-Trace 汇总，输出文件须为新文件。

```sh
python3 video/tools/desktop/nvenc_stages.py "$run/timing" "$run/encode.log" "$run/phases.csv"
python3 -m unittest discover -s video/tests -p 'test_desktop*.py'
```

失败时保留原始记录。遇到行数不符、溢出、缺失重置或代内 PTS 不连续，不能把该连接用于阶段结论。active_reads 从协议订阅起计数，包含常规位图作业尚未完成的交接窗口。若发生读回，核对首次 GL 票据、位图帧数、snapshots 和 failures，单独复测，不从正式结果中静默剔除。实测和剩余风险见 [本次验收](../../../openspec/changes/async-desktop-nvenc/results.md)。

## 双缓冲直接合成

上述 C4 保留不变。新模式简称 DB，只有显式设置 evq-double=on 才会启用。五项依赖缺失时启动报错。两条端点可以使用同一私有程序和 EGL 模块，一次只接一个查看器。分别测试时仅改变最后一项。

```sh
-vnc unix:/work/vnc.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=off \
-vnc unix:/work/flow.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=on
```

生成时依次应用 texture.patch、async.patch、double.patch、submit.patch，使用前述相同构建命令。verify_pool.py 对两种模式都执行编号像素验证。程序不会按应用、媒体内容、区域或启动时刻选择路径。回退到 C4 时保留 evq-async=on，关闭或省略 evq-double。再停用 evq-async 才恢复 C2。旧二进制不认识新选项，切换前移除该参数。

```mermaid
sequenceDiagram
    participant D as 显示线程
    participant A as 合成目标 A
    participant B as 合成目标 B
    participant W as 后台编码
    participant V as 原 VNC 输出
    D->>A: 合成完整桌面及光标
    D->>W: 交接 A 和 GL 栅栏
    par 合成最新画面
        D->>B: 首次新合成时换面
        D->>B: 忙时重复写 B
    and 读取受保护的 A
        W->>W: 等栅栏，映射 A，取流，解除映射
        W-->>D: 完成通知
    end
    D->>V: 校验所有者并追加完整压缩包
    D->>W: 有新画面且有额度时交接 B
```

evq_pool_handoff 接管现有合成纹理并只增配一个同尺寸目标。两张图只供本代使用。evq_next_target 在下一次实际合成前才交换。没有新画面的强刷沿用最新一侧。退出时若最新一侧还被占用，在空闲侧重新合成以恢复兼容位图。显示线程释放帧缓冲，工作线程释放纹理。原始客体到合成目标的绘制、GL 就绪栅栏、压缩码流复制和退出快照都仍存在。

核对 EVQ-Double handoffs 大于零、EVQ-Async on=1 copies=0、EVQ-GL active_reads=0 failures=0、EVQ-Flow peak 不高于二。连续订阅结束时允许最后一项还未发布，交接数最多比 GL 输出多一。C4 不输出 EVQ-Double，copies 应与 GL 输出相同或多一。阶段检查器按合成序号变化验证双缓冲轮换，同一序号强刷保留槽号。

[双缓冲和 C4 的同条件隔离机对比](../../../openspec/changes/async-desktop-nvenc/double-results.md)

## 合成完成后直接提交

在同一私有程序上只改变 evq-submit，其他选项保持一致，任一时刻只使用一个连接。DB 为原双缓冲，P0 为直接提交。两者均使用双缓冲和同一后台编码线程。示例使用私有目录内的 Unix 套接字。

```sh
-vnc unix:/work/vnc.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=on,evq-submit=off \
-vnc unix:/work/flow.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=on,evq-submit=on
```

回退到 DB 时移除 evq-submit 或设为 off，继续启用 evq-double。要退回三槽 C4 或同步 C2，先移除 evq-submit，再按上节顺序关闭其他选项。旧版程序不识别新选项。二进制和 EGL 模块须同批部署。

单一有效 GL 订阅在合成完成后尝试立即交接。工作线程忙或额度不足时合并更新，完成和回执等事件再触发提交。主循环继续处理设备刷新和 VNC 输出。EVQ-Submit 中 compose、done、ack、force、writable、poll 是各来源成功交接次数，六项之和应等于 EVQ-Double handoffs。bypass 是跳过重复位图检查的刷新次数，不能计为交接。省略开关时不输出该摘要。

限诊断连接使用 evq-trace=on。EVQ-S 记录合成序号、合成起止、到达时刻、实时时钟与校准单调时钟（微秒）。首张图的合成时间可能尚未采集。EVQ-J 是 2 毫秒主循环计时器观察到的相邻回调间隔达到 5 毫秒时的两个单调时刻。连接退役才写日志。上限分别为 8192 个输入、1024 个长回调间隔及 4096 个阶段记录。EVQ-Probe truncated 或 EVQ-Trace overflow 非零时不能当作完整诊断。nvenc_stages.py 同时检查交接计数、截断和输入总数。分段统计以每一条连接为单位。

正式性能组关闭诊断，另用同样的观看端批量采样来核对传输、编码和画布。详见[直接提交与两处帧间隔复核](../../../openspec/changes/async-desktop-nvenc/submit-results.md)。
