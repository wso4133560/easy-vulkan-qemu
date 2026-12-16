# 对 QEMU 11.1.4 的 VNC 按需刷新补丁

默认不启用任何策略。原始子模块、用户现有 VM 和系统安装均无须改写。使用单独的构建目录，先校验并生成与源树分离的三个文件。

```sh
mkdir -p temp
stage=$(mktemp -d "$PWD/temp/vnc.XXXXXXXX")
python3 patches/qemu_display/prepare.py "$src" "$stage/ui"
```

`src` 是具有原版 `ui/vnc.c` 和 `ui/vnc.h` 的 QEMU 11.1.4 目录。要完整构建时，在**另外新建的源码副本**中用生成的三个文件替换或补充对应的 `ui/` 文件，然后按现有配置重新构建整个 QEMU。使用下面的增量方式须已配置、编译过同一版 x86_64 QEMU，启用 VNC 和外部 UI 模块，并保留原编译环境、Ninja 响应文件和 `compile_commands.json`。

```sh
python3 video/tools/desktop/modules.py "$src" "$build" "$stage/runtime" \
  --vnc-release --vnc-overlay "$stage/ui"
"$stage/runtime/qemu-system-x86_64" -vnc help
python3 patches/qemu_display/smoke.py "$stage/runtime/qemu-system-x86_64" \
  --firmware "$src/pc-bios"
```

增量方式只替换同一构建的 VNC 编译单元。该版本仅在 `ui/vnc.c` 分配 VncDisplay，补丁在结构尾部追加状态。更换上游版本、编译参数或结构布局时重新完整构建。不要将观察模式的二进制或共享库混入发布测量。冒烟测试在临时目录启动暂停的无盘、无网络 QEMU，验证请求前静默、慢客户端和快速客户端收到的图像一致、空闲增量请求不返回重复图像。默认用 KVM，可指定 `--accel tcg`。

如果需要对支持的浏览器使用 NVIDIA 硬件编码，请参阅 [H.264 可选构建](h264/README.md)。只构建本页的三个文件时没有 H.264 选项。

## 连续更新

使用 `--flow` 生成独立补丁。需在相同的 QEMU 11.1.4 编译环境中操作。除原有文件外还会校验 `ui/vnc-jobs.c`。下列命令为不含硬件编码的构建，原始源目录与已有运行时保持不变。

```sh
mkdir -p temp
stage=$(mktemp -d "$PWD/temp/flow.XXXXXXXX")
python3 patches/qemu_display/prepare.py "$src" "$stage/ui" --flow
python3 video/tools/desktop/modules.py "$src" "$build" "$stage/runtime" \
  --vnc-release --vnc-overlay "$stage/ui"
qemu="$stage/runtime/qemu-system-x86_64"
python3 patches/qemu_display/smoke_flow.py "$qemu" --firmware "$src/pc-bios" --accel kvm
python3 patches/qemu_display/smoke_damage.py "$qemu" --firmware "$src/pc-bios" --accel kvm
```

需要 H.264 时，请按[编码器构建说明](h264/README.md)准备头文件。在上面的准备命令追加 `--h264`，在编译命令追加 `--nvcodec-include "$headers"`，在可见 NVIDIA 设备的环境下为 `smoke_flow.py` 追加 `--h264`。两种增量构建均重编并替换同一次构建的 `vnc.c` 与 `vnc-jobs.c`。补丁共用两种基础版本上的插入点，行号偏移可能不同。准备工具核对输入及输出的完整 SHA-256。测试只使用私有 Unix 套接字和无磁盘、无网卡的暂停虚拟机。像素测试需要 QEMU 的 x86 ISA VGA 和 qtest 支持。

- 运行时可在已有的 `-vnc` 地址后追加 `,evq-flow=on`，或使用工作台的[按虚拟机设置](../../docs/web-workbench.md#连续更新画面)及 `--vnc-flow`。选项默认关闭。响应速度受调度影响，可配合 `evq-refresh=on`。
- 客户端声明 Fence、ContinuousUpdates 两项能力，回应探测后，服务器发送订阅邀请。未订阅时仍按原方式处理请求。订阅生效后，普通增量请求由脏区驱动替代，显式非增量请求保留。停止订阅时回复结束通知。
- 每条连接最多两个未确认的完整更新，同时仍只允许一个编码任务。只有主循环合入完整数据时才附带回执请求。迟到、重复或无效回执不能释放别的更新。达到上限后保留脏区，恢复时读取最新像素，避免堆积历史快照。已发出的 H.264 参考帧仍按原顺序传输。
- 限额作用于画面更新，不含尺寸、鼠标等控制消息。缩放、区域订阅和桌面切换后需重新确认范围，纯黑新桌面也需发像素。协议回执不能说明浏览器已经绘制。请用[查看端观测](../../video/tools/desktop/README.md#仅测查看端)区分应用丢帧和显示缺帧。

## 使用方式

- 以脚本 `scripts/vgpu3d/workbench-vgpu3d.py` 创建命令或启动时提供 `--vnc-refresh`，对应 QEMU 的 `-vnc unix:/path/vnc.sock,evq-refresh=on`。启动前校验功能，缺失时停止并提示。关闭时不向原版 QEMU 添加新参数。
- 在 [Qt 和 Web 工作台](../../docs/web-workbench.md#vnc-按需刷新)中，按虚拟机设置 `vncRefresh`。开启时只给受管的 VNC 地址追加 `,evq-refresh=on`，无需在附加参数中再指定 `-vnc`。先做 Qt 运行环境检查，再让 Web 代理重载配置。
- 服务端记录有无新损伤。在存在可处理的请求时，损伤或已积累的待交付画面会将下一次刷新提前。2 ms 用于请求提前唤醒的目标间隔，锁竞争重试目标 6 ms。活跃期维持 160 ms，有准备好的请求时将下次轮询间隔限制到 12 ms。没有客户端、没有请求或有输出背压时继续遵守 QEMU 流控。以上是调度参数，不保证实际响应时间。
- `--vnc-bands` 对应独立的 `evq-bands=on`。仅对无损 Tight 增量请求按最多 8 行合并稠密位图，限制每组扩张到原有脏区位数的 1.5 倍以内，保留边缘和填充位。额外编码与收益取决于内容，未纳入推荐配置。
- 提高远程覆盖率需要更多带宽和编码时间。回退时关掉两个选项，或直接使用旧构建。浏览器解码、应用呈现和远程查看端需要[分别验证](../../video/tools/desktop/README.md)。

## EGL 桌面纹理实验

单查看端的 NVIDIA 直读验证和限制见 [纹理输入说明](gl/README.md)。该选项默认关闭。
