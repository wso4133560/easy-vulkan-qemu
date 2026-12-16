# VirtIO 2D 直接上传到双缓冲编码纹理

这个实验只用于 Linux NVIDIA 私有 QEMU 11.1.4。编译和运行都有独立开关，均默认关闭。阶梯回退见下文。性能记录见 [本次实测](../../../openspec/changes/async-desktop-nvenc/upload-results.md)。

## 数据流与所有权

| 阶段 | 原双缓冲 DB | 上传双缓冲 UP |
| --- | --- | --- |
| 客机提交二维变化 | virgl 收集散布的像素，写入扫描输出纹理 G | QEMU 在 TRANSFER 有效期内，按原行距把本次写入收集到可复用的主机像素区 |
| RESOURCE_FLUSH | EGL 将 G 整屏绘制到当前可写的 A 或 B | 直接对本次目标做一次缺失区上传。没有变化时无需上传 |
| 交接 | GPU 栅栏和纹理编号 | 同 DB，保留原刷新与额度判断 |
| 编码和发送 | 后台等待栅栏、映射、NVENC 取流与解除映射，主循环消费结果并走已有 RFB 输出 | 同 DB。编码器参数、强刷、流控、输出和客户端均未调整 |

`evq_2d_transfer` 在原 virgl 写入之前取得资源，先核对格式、尺寸、方向、原纹理名和独占性。只有完整主扫描输出、单一订阅、普通 B8G8R8X8 或 B8G8R8A8、顶行在上、边长不超过 4096，且有可信的首次整屏传输时才允许接管。多段映射或需要行翻转的桌面 GL Core 配置原本就要收集像素。单段兼容配置沿用旧路径。禁止用刷新通知的矩形代替实际 TRANSFER 的写入范围。

`evq_gather` 先检查整段可读性，再逐行跨 IOV 边界读取。只读客机本次授权的像素。主循环持有可复用的像素区，大小为宽 × 高 × 4 字节，1024×768 时占 3 MiB。每次接收扩大 A、B 各自的待补矩形。多个写入可以合并。两个相距很远的更新会扩大外接框，最坏需要上传整屏。原来的整屏传输仍会收集整屏像素，未再复制第二遍。不会向编码线程传递客机地址。

`evq_next_target` 保留已有的写面轮换。只有在成功交接后才切换。首次写入目标必须完整初始化。以后由 `evq_upload_paint` 按实际纹理名查表，只补齐本面缺失区。GL 行距来自完整像素区，提交后恢复绑定、PBO 和解包状态。未提交的另一侧持续积累变化。编码线程不访问正在写的纹理。主循环没有增加逐帧的 NVENC 等待。

开始接管前的局部更新、未满足资格的资源和需要 EGL 光标叠加的画面仍使用原合成。原 G 保留分配，正常直传时停止逐帧写入。在资源转作他用、解除绑定、切换扫描输出或退出直传时，`evq_upload_release` 按 G 的行序重新上传一次，释放主机像素区。恢复可能按行发起多次 GL 调用。退出直读仍可发生一次快照，忙碌时允许在空闲面重新合成。上下文不能重新绑定时作废旧资源标识。一个已挂接 3D 上下文的对象不再重新取得二维独占资格。多客户端、退订和不兼容输出沿用 VNC 的兼容路径。

若退出时编码器仍占用最近交接的面，且暂存区已有尚未 FLUSH 的写入，不能从已恢复的 G 重画退出快照。此时只登记一次退役回调。主循环收到编码完成通知后、允许工作线程销毁纹理前，从最后交接的面读取快照。新 FLUSH、表面或扫描纹理换代、停用及显示销毁会撤销旧回调。编码线程不解引用显示指针。若回调发生前已有普通显示消费者，它可能暂时看到前一份位图，随后收到刷新。整个过程不会等待编码线程。

## 构建

沿用原有 [私有构建条件](README.md)。需要未修改的 QEMU 11.1.4、配套编译目录、与运行时一致的 ABI 和包含 ffnvcodec 子目录的头文件目录。以下路径由调用者指定，两个输出目录必须尚不存在。

```sh
export TZ=CST-8
python3 -B patches/qemu_display/prepare.py "$src" "$stage/ui" \
  --h264 --flow --gl-texture --upload
python3 -B video/tools/desktop/modules.py "$src" "$build" "$stage/release" \
  --vnc-release --vnc-overlay "$stage/ui" --nvcodec-include "$nvinclude"
```

成套使用本次生成的 `qemu-system-x86_64`、`hw-display-virtio-gpu-gl.so` 和 `ui-egl-headless.so`。只挂载到隔离机私有运行时。检查模块确实从该位置加载。未传 `--upload` 时，原有显示构建不引入显卡模块补丁。

## 切换和回退

同一构建可以启动两个独立的 Unix 端点，测试时一次只连接一个。以下仅列出需要追加给私有 QEMU 的参数。

```sh
-vnc unix:/work/vnc.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=on,evq-submit=off,evq-upload=off \
-vnc unix:/work/flow.sock,evq-refresh=on,evq-h264=on,evq-flow=on,evq-gl=on,evq-async=on,evq-double=on,evq-submit=off,evq-upload=on
```

关闭 `evq-upload` 或选择预置的 DB 端点即可回退到同构建合成端双缓冲。关闭双缓冲前要同时关闭依赖它的选项。若模块不匹配，正常退出隔离机，成套恢复先前的私有程序与模块。不要将实验模块装入系统 QEMU。组合开启 `evq-submit` 不属于本次同条件验收。

## 检查

```sh
export EVQ_TEST_QEMU_11_1_4="$src" PYTHONPATH="$PWD/video/tools:$PWD/video/tools/desktop:$PWD/patches/qemu_display"
python3 -B -m unittest discover -s video/tests -p 'test_desktop*.py'
python3 -B patches/qemu_display/gl/verify_2d.py "$stage/ui" --sanitize
python3 -B patches/qemu_display/gl/verify_snapshot.py "$stage/ui"
python3 -B patches/qemu_display/gl/verify_upload.py "$stage/ui" --nvcodec-include "$nvinclude"
```

第一项覆盖原桌面回归和独立选项依赖。第二项提取本次生成的显卡接收函数，用可控的资源查询、GL 环境和归还回调验证资格与失效。第三项在真实 GL 上控制解绑时序，检查退出快照选择和取消。第四项在真实 GL 和 NVENC 上检查跨段读取、交替更新、编码前像素、编码顺序、强刷和 G 的恢复方向。仅离线验证会逐帧读回图像做比对。

断开后按每条连接的 `EVQ-Upload` 检查。接管次数由 sessions 给出，transfers、full、multi、gathered 记录成功接收的次数、整屏次数、多段次数和有效字节。uploads 和 uploaded 是实际目标上传次数及矩形字节，不含退出恢复，不等于物理总线流量。draws 包含取得订阅时的原合成，idle 是无须更新像素的发布，bypass 为未接管的候选传输，restores 是归还次数，errors 表示异常。draws 不统计退出时为位图消费者做的特殊快照合成。一次正常订阅应满足 uploads + idle + draws = offered。另核对 copies、active_reads、failures、ACK 深度与驱动引擎占用。
