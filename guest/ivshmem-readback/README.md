# Windows IVSHMEM 计算回读实验

Windows x64 测试程序发起一次计算，Ubuntu 上的 Vulkan worker 使用仓库的 vk-readback.comp，在 RTX 3080 上执行 4,096 × 64 个 invocation。结果为 1 MiB，每个 32 位字由本轮 Windows 随机种子及下标决定。此程序使用专用协议。普通 Windows Vulkan 应用仍通过已部署的 vulkan_remote ICD 运行。

## 共享内存与同步

QEMU 以 ivshmem-plain 暴露一个 8 MiB 私有 tmpfs 文件。Windows 用签名 IVSHMEM 驱动把 PCI BAR2 映射到用户地址空间。前 16 字节存放本次运行的控制连接令牌，偏移 1 MiB 开始的 1 MiB 存放计算结果。此实验面向单一受信任的测试 VM 和单一客户端。

1. Windows 在共享结果区逐字写入种子的反码，执行内存屏障，然后向宿主提交含种子的 32 字节请求。
2. 宿主验证所有标记，使用 VK_EXT_external_memory_host 将同一文件区域导入 storage buffer。计算着色器直接写入该 buffer，之后执行 shader-write → host-read 屏障，宿主等待 fence。
3. 宿主释放本轮导入的 Vulkan 内存，核验结果，然后发送 16 字节完成回复。客体在收到回复之前不会访问该结果区。双方按次交接访问权。[Vulkan 内存导入与主机映射规则](https://docs.vulkan.org/spec/latest/chapters/memory.html)
4. 共享模式在 Windows 直接扫描和验证 BAR。TCP 对照模式使用同一 GPU worker，另外将 1 MiB 经同一 TCP 连接发回，Windows 扫描并验证接收区。每轮都核对全部 262,144 个字，八轮完成后另发一次四字节 DONE。

## 在独立测试副本复现

在 Ubuntu 仓库根目录运行。需要 C 编译器、Vulkan 开发包、支持该扩展的 GPU 驱动、MinGW-w64 x64、glslangValidator、Python 3 和 iproute2。

~~~bash
work=$(mktemp -d)
shm=$(mktemp /dev/shm/evq-ivshmem-XXXXXXXX)
truncate -s 8M "$shm"
cc -std=c11 -O2 -DEVQ_IVSHMEM guest/vulkan-probe/vk-readback.c -lvulkan -o "$work/worker"
x86_64-w64-mingw32-gcc -std=c11 -O2 -static guest/ivshmem-readback/windows.c \
    -lsetupapi -lws2_32 -lbcrypt -o "$work/probe.exe"
glslangValidator -V guest/vulkan-probe/vk-readback.comp -o "$work/readback.spv"
~~~

启动测试副本时加上以下 QEMU 参数。使用 bubblewrap 时，将同一文件绑定进 QEMU 的命名空间，mem-path 使用绑定后的绝对路径。使用默认 QEMU 用户网络以便从 Windows 访问 10.0.2.2。

~~~bash
-object memory-backend-file,id=ivm,size=8M,share=on,mem-path="$shm" \
-device ivshmem-plain,memdev=ivm
~~~

Windows 测试副本已安装 Looking Glass B7 安装包附带的 IVSHMEM 驱动，设备管理器状态为 OK，Secure Boot 开启。测试使用的安装参数为 /S /driver /noservice。以管理员身份运行 probe.exe。先在宿主启动一次性控制服务，将驱动清单路径调整为本机的硬件 ICD。[Looking Glass Host 安装包](https://looking-glass.io/artifact/B7/host)

~~~bash
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json
export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
python3 guest/ivshmem-readback/serve.py "$work/worker" "$work/readback.spv" "$shm"
~~~

服务仅监听宿主回环 24686，每次运行接收一个连接、执行八轮测试后退出。复测时使用同一运行中 VM 的共享文件，重新启动服务，再次运行 probe.exe。

## RTX 3080 实测

Windows 11 24H2 测试副本的 BAR 为 8,388,608 字节。驱动版本 100.10.100.10000，签名者 Microsoft Windows Hardware Compatibility Publisher。两次完整运行累计 8 次共享回读和 8 次 TCP 对照，均通过全量校验。宿主和客体的每轮种子、校验和一致。第二次运行的计时如下，每种模式四次。

| 指标 | 共享页 | TCP 对照 |
|---|---:|---:|
| 每轮通过 TCP 返回的结果数据 | 0 B | 1,048,576 B |
| 从收到完成回复到扫描完 1 MiB，中位数 | 0.424 ms | 18.925 ms |
| 从发出请求到结果可读，中位数 | 617.1 ms | 715.4 ms |

宿主 Linux TCP 计数器记录这一次连接共发出并确认 4,194,432 字节，恰好为四份 1 MiB 的对照数据和八份 16 字节的回复。两种模式的请求均为 32 字节。回读计时含 Windows 线性扫描，TCP 组还包含接收数据。逐字重算参考值在计时之外。每轮都重建设备、管线并执行宿主校验，请求总耗时随运行波动。本实验测量共享页回读，不提供普通 ICD 的稳态派发吞吐、图形帧率或 GPU 利用率数据。
