# 专用 VPN 网页自适应显示

本目录提供独立网关的可选模块，普通工作台和其他项目默认不加载。适用场景是已经运行的 QEMU 只能输出固定质量 H.264，VPN 传输速率随时间变化，暂时无法重新启动客户机。

## 数据流

```text
QEMU H.264 → RFB 消息解析 → NVDEC 更新参考帧 ┬→ 通畅时转发原始 H.264
                                             └→ 拥塞时取最新 CUDA 画面 → NVENC
                                 ↓
                   有界的画面确认窗口 → 原 HTTPS / WSS → noVNC
浏览器键盘及鼠标 → 即时转发到 QEMU
浏览器 EVQ3 确认 → 估算送达速率和等待时间
本地 QEMU 票号 → 解码完成后在下一轮事件循环按序确认
```

- 每个自适应连接使用单独的辅助进程。NVDEC 按源顺序消费所有参考画面。直送时保留原始 AVC 载荷，仍使用显存跟随参考链。降速时从 GPU 上最近的解码画面生成新的参考链，全程不回读未压缩的桌面。转码会有画质损失。
- 只允许一张尚未开始编码的新画面，另有至多一个执行中的编码和四个未完成的输入解码。尚未编码的新画面可以替换旧画面。已经生成的参考画面必须按顺序发送。末帧遇到背压时仍保留，反馈或定时器可重新唤醒发送。
- 自适应窗口同时看最老确认、字节数、在途画面数和 WebSocket 缓冲，最多六张未确认画面。字节水位用于决定是否开始下一帧，单个关键帧可以越过水位。超时或辅助进程异常会关闭本次连接。RFB 确认只能表示浏览器消费进度。
- 按最近确认的载荷选择转码起始档。连续拥塞时限速或降档，稳定后试探恢复。一旦已编码画面进入最低三档，用近期的实际确认数量、典型延迟和尾部延迟判断能否从成批到达的链路中恢复。该分支不会单独改变直送原始视频的选择。目标范围 210–6000 kbit/s，编码器使用固定 30 的内部时间基，按实际目标帧率换算单帧预算。直送时没有 6 Mbit/s 上限。原始流携带 SPS、PPS 和 IDR，且确认恢复后，才允许切回直送。
- 输入保持连接内的按下和释放顺序。视频确认延后一个事件循环，按键或鼠标键状态变化后第一张新画面可提前发送一次，仍受总窗口约束。已经进入 TCP 的字节不能撤回，弱网或目标机停顿仍可能导致长尾。
- RFB 适配限定在已校验的 3.8、32 位像素、单矩形全桌面 AVC、偶数宽高和支持的扩展。尺寸变化采用新代次，旧代次完成时丢弃未发结果。遇到不支持的编码、解码器失败或资源不足，清理本次会话，网页收到指定关闭原因后只重连一次到 paced-v1。

## 构建和测试

本次实测为 Linux x86_64、Node.js 22、FFmpeg 6.1.1、libavcodec.so.60、libavutil.so.58、nv-codec-headers 12.2 以及支持 NVDEC 和 NVENC 的 NVIDIA 驱动。构建目录和驱动版本见交付证据。无需安装到系统目录。头文件版本要匹配目标机运行库，第二个目录应包含 ffnvcodec 子目录。运行时每个活动转码观看者额外使用一个硬件编码会话。

在仓库根目录，设置 FF_INC、NV_INC 指向相应的头文件根目录。以下命令把产物留在项目的临时目录。

```sh
out=$(mktemp -d "$PWD/temp/web-relay-XXXXXXXX")
bash web/adaptive/build.sh "$FF_INC" "$NV_INC" "$out/cuda-relay"
test_script="$PWD/web/adaptive/test_cuda.py"
(cd "$out" && python3 -B "$test_script" gpu-check.json)
(cd web && node --test test/adaptive.test.mjs)
```

完整网页回归可在 web 目录提供 WORKBENCH_AGENT 指向现有私有测试程序，再运行 node --test。硬件测试使用合成画面，验证帧数、解码正确性、尺寸来回切换、码率改变以及中途强制生成的可独立解码关键帧。

## 接入和回退

`adapter.py` 只为这份已校验的专用网关生成适配文件，输入是原始网关目录和另一个已存在的输出目录。对不上指纹会退出。它不复制证书、密钥、授权文件或客户机配置，不操作 QEMU。普通项目需要自己的接入点。

```sh
mkdir "$out/stage"
python3 -B web/adaptive/adapter.py "$ORIGINAL_GATEWAY" "$out/stage"
```

部署时仅替换独立网页服务目录中的 console-bridge.mjs、display-route.mjs、display-control。将本目录四个 mjs 文件及私有可执行文件 cuda-relay 放入该目录的 adaptive 子目录。先备份目标文件及其校验清单，在无观看者时更新并核对清单，只重载独立网页服务。适配器不新增监听器，不变更现有 Host、Origin、网络白名单和 TLS 证书。辅助进程按需启动，断开后退出。默认日志只有连接级计数，临时采样开关 adaptive-sample 用于诊断，不记录画面、键值和坐标。

已经部署过的专用实例可以直接从实例根目录执行以下命令，切换时关闭观看页，保留客户机运行。

```sh
./direct-web/display-control check
./direct-web/display-control adaptive-v1
./direct-web/display-control paced-v1
./direct-web/display-control original
```

后三行是相互独立的选项，分别为 VPN 默认自适应、恢复先前的 VPN 显示默认值、关闭这两种优化。切换只影响后续访问。单次访问可用 `/?display=paced-v1` 或 `/?display=adaptive-v1`，也保留 `/?display=legacy`。原始模式关闭适配。多窗口或分辨率调节的辅助连接不保证启用自适应。地址和最新验收数据见专用实例交付报告。
