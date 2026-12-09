# Windows Vulkan ICD 的 IVSHMEM 回读

Windows 11 测试副本上的普通 Vulkan 程序可通过 vulkan_remote ICD 使用共享页回读。应用继续使用 vkMapMemory、vkQueueSubmit 和 vkWaitForFences。当前版本用 CPU 将完成的 GPU 结果写入共享区，并在客体合并进应用映射。数据上传、Vulkan 命令、状态及同步消息仍走 TCP。

## 在已部署的测试副本运行

在 Windows 测试副本（VNC 5931）的普通命令提示符运行以下命令，把路径替换为自己的程序和参数。

~~~bat
"%LOCALAPPDATA%\EasyVulkan\IVSHMEM\run-vulkan.cmd" "C:\path\to\application.exe"
~~~

该入口仅为当前进程树设置 ICD、共享回读和实验性 coherent 映射开关。宿主发布构建在 127.0.0.1:24690 监听，Windows 通过 QEMU 用户网络 10.0.2.2 访问。原测试环境的 5930 虚拟机和 24683 服务继续使用原有配置。测试副本重启时要使用带 IVSHMEM 的 QEMU 启动参数。宿主重启后 /dev/shm 的文件需要重新创建，启动示例见下文。

## 构建与配置

在 vulkan_remote 的 411bfb824cf7537bfa72992d7b0d724352a4ce6d 基线上，先应用本项目 patches/vulkan_remote/411bfb82-mapped-readback.patch，再应用同目录的 411bfb82-ivshmem-readback.patch。两端各自以 Release 配置构建。Ubuntu 目标为 vulkan_remoting_server，Windows x64 目标为 vulkan_remoting_icd。Windows 清单的 library_path 指向同目录的 ICD DLL，启动器使用绝对清单路径。本次构建使用 Ubuntu GCC 和 Windows MSYS2 UCRT64。

每台受信任的测试 VM 使用一份私有 IVSHMEM 文件。以下命令创建新的 8 MiB 文件并写入用于匹配设备与服务端的标记。初始化一次，再启动 QEMU 和渲染服务。

~~~bash
shm=$(mktemp /dev/shm/evq-icd-XXXXXXXX)
truncate -s 8M "$shm"
python3 - "$shm" <<'PY'
import secrets
import sys
with open(sys.argv[1], "r+b") as f:
    f.write(b"EVQBAR01" + secrets.token_bytes(16))
PY
~~~

在 QEMU 上添加以下参数。如果使用 bubblewrap，应将同一文件绑定进 QEMU 的命名空间。

~~~bash
-object memory-backend-file,id=ivm,size=8M,share=on,mem-path="$shm" \
-device ivshmem-plain,memdev=ivm
~~~

Windows 需要已安装的 IVSHMEM 设备驱动。Ubuntu 用下面的环境启动渲染服务，实际 GPU 清单路径可随机器调整。

~~~bash
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json
export VK_ICD_FILENAMES="$VK_DRIVER_FILES"
export VK_REMOTING_EXPERIMENTAL_COHERENT=1
export VK_REMOTING_IVSHMEM_FILE="$shm"
./vulkan_remoting_server --address 127.0.0.1 --port 24690
~~~

Windows 设置 VK_REMOTING_IVSHMEM=1 时尝试协商，设为 0 时使用 TCP。服务端会核对私有文件权限、长度和设备标记。同一文件最多由一个连接持有共享槽位，其他连接继续走 TCP。持有者断开后可重新获取。该设计适用于同一信任域内的宿主和客体，BAR 对有驱动访问权的客体进程可见。

## 数据路径

每次回读最多使用共享区 1 MiB，大范围分块。服务端在 Vulkan 映射可读后，把数据复制到 BAR 偏移 1 MiB 处，发送包含偏移和长度的回复。客体只接受既定位置和本次请求的精确长度，然后将结果交给已有的映射合并逻辑。对于 coherent 映射，客体保存提交后写入的本地字节，并更新比较基线。对于显式 invalidate，按请求范围更新应用映射。共享槽位互斥锁覆盖整个请求和读取过程。

## RTX 3080 对照结果

Windows 测试程序以普通权限运行。吞吐使用原有、SHA-256 相同的 bench.exe，每种负载按 TCP、共享、共享、TCP 的顺序分别跑四个 4 秒窗口，表中为每种模式两次派发率的平均数。延迟使用由同一基准源码添加 QPC 计时的独立程序，按相反顺序运行。每次从调用 vkQueueSubmit 前计时，到 vkWaitForFences 成功返回后读取映射区第一个字为止。合并两次运行的逐派发样本计算 P50 和 P95，预热派发不计入。每次派发都等待 fence，输出缓冲区为 1 MiB。各轮完成后用 CPU 参考结果核对全部 262,144 个字。

| 每线程轮数 | 回读方式 | 派发/秒 | 提交至可读 P50 | P95 | 延迟样本数 |
|---:|---|---:|---:|---:|---:|
| 256 | TCP | 49.3 | 14.96 ms | 18.29 ms | 396 |
| 256 | 共享页 | 78.4 | 7.25 ms | 9.15 ms | 620 |
| 16384 | TCP | 34.3 | 22.62 ms | 28.02 ms | 271 |
| 16384 | 共享页 | 46.1 | 13.52 ms | 15.47 ms | 371 |

六次即时 fence 验证外加初始化回读，共七次。TCP 模式的实际结果载荷为 7,340,032 B，共享模式为 0 B。宿主 Linux TCP_INFO 记录两次连接分别发送 7,345,121 B 和 5,145 B，其中包括所有 Vulkan 回复和协议开销。两种模式下 Windows 均通过六次逐字校验。启动和同步仍需要 TCP，上传方向也可传输结果区以外的数据。

另已验证两轮 CPU 写入与 GPU 拷贝、提交后写入互不重叠字节的保留、显式非 coherent 范围操作，以及 3 MiB 加 256 B 的跨槽位分块回读。未配置共享文件的新版服务、仅支持 TCP 的旧版服务均可运行原程序。测试副本上安装的用户级启动入口通过六次即时 fence 校验。

## 剩余拷贝的决定

在独立的轻负载计时构建中，Windows ICD 分别记录请求往返与合并映射的耗时。共享模式每 1 MiB 平均请求 1.628 ms、合并 2.585 ms，共 606 次。TCP 模式对应 10.687 ms 和 1.480 ms，共 400 次。这组计时只用于分解开销，未计入上表的吞吐。

保留共享中转以及当前应用映射的合并语义。宿主复制和客体合并仍有成本。向普通应用直接暴露 GPU 导入页需要另一套可持续的所有权与同步机制，特别是长期映射、多个在途提交和 CPU 局部写入。专用实验通过每轮释放导入内存完成交接。当前结果支持部署可选的共享回读，并将客体合并作为后续优化的独立测量对象。[Vulkan 主机指针导入规则](https://docs.vulkan.org/spec/latest/chapters/memory.html)

本次指标限于单个 Windows 客体上的同步 Vulkan 计算回读。图形呈现、游戏 FPS、多应用共享槽位时的综合吞吐和 GPU 占用率没有在本轮测量。

## 回归与复测证据

在未提升权限的 Windows 账户上实测，两个模式共享同一份 bench.exe 及发布版测试 ICD。首次试运行也观察到两档吞吐改善，绝对吞吐随轮次变化。上表只使用最终版本的同期配对数据。

槽位协议回归覆盖文件标记错误、短请求、重复申请、并发连接争用、断开后的重新申请和禁用共享文件。Windows 另测了在共享协商时主动断开连接，应用在创建 Vulkan 实例时收到失败。Linux 回归运行包含 wire、samples、sessions 和 shared_readback。Ubuntu 22.04 的旧版 loader 选择测试 ICD 时需要同时设置 VK_ICD_FILENAMES 和 VK_DRIVER_FILES，测试脚本已补齐。图形呈现及 Wayland 代理测试的运行状态见 evidence/regression.log。

宿主 192.168.100.198 上，本次可重启的发布服务入口是项目内 temp/icd-bar-lMvCpqHs/start-renderer。测试用 Windows 副本的启动入口是 temp/ivshmem-0nmpAepN/boot。若要在宿主重新开机后使用这些已有入口，应在启动 VM 前恢复对应私有共享文件及头部。报告中的通用构建方法也可使用新文件部署。
