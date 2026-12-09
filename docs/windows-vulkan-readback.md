# Windows 客体的 Vulkan 映射内存回读

Ubuntu 宿主的 NVIDIA GPU 通过 vulkan_remote 为 Windows x64 客体执行 Vulkan 工作。该补丁优化持续映射缓冲区的回读。应用仍可在成功等待 fence 后读取结果。两端继续使用上游的实验性一致性映射模式。

## 构建

在上游仓库的独立检出中应用本项目的补丁。固定基线为 411bfb824cf7537bfa72992d7b0d724352a4ce6d。补丁适用于该基线，不需要更新 QEMU 子模块。[上游源码](https://github.com/water-chika/vulkan_remote/tree/411bfb824cf7537bfa72992d7b0d724352a4ce6d)

在 Linux 和 Windows 的构建机上分别准备同一份打过补丁的源代码。以下示例在 Linux 的上游仓库根目录执行，PATCH 指向 easy-vulkan-qemu 仓库中的文件。

~~~bash
git checkout --detach 411bfb824cf7537bfa72992d7b0d724352a4ce6d
git apply --check "$PATCH"
git apply "$PATCH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target vulkan_remoting_server
~~~

补丁位置为 patches/vulkan_remote/411bfb82-mapped-readback.patch。Windows x64 使用相同的 CMake 配置并构建 vulkan_remoting_icd 目标。本次使用 MSYS2 UCRT64 GCC、Ninja 和 Vulkan 开发头文件。部署前关闭使用旧 ICD 的测试程序，在渲染进程没有活动连接时切换服务端，备份旧的服务端与 Windows ICD，再部署两端的新文件。继续使用现有的 Vulkan 注册表清单、仅回环监听的服务地址和两端的 VK_REMOTING_EXPERIMENTAL_COHERENT=1 设置。

## 路径与正确性

宿主直接将读取的字节写入有长度前缀的协议回复。在具备 SSE4.1 的 x86-64 GCC/Clang 构建上，对较大的非主机缓存映射使用对齐的流式读取。普通缓存内存、小块和其他构建路径使用 memcpy。客体直接读取已经校验长度的回复，保留对本地写入的逐字节合并，并批量更新其基准副本。映射、解除映射、Vulkan fence 以及回传字节范围保持原有语义。

## RTX 3080 实测

Windows 11 运行同一个可执行文件和着色器，输出为持续映射的 1 MiB 缓冲区。每次派发独立提交并等待。新旧服务使用同一宿主、GPU、网络和相同的 Release 编译优化，以相反次序交替运行。表中数字为各轮派发速率的算术平均。

| 每线程计算轮数 | 旧版派发/秒 | 新版派发/秒 | 吞吐提升 | 每版重复数 |
|---:|---:|---:|---:|---:|
| 256 | 35.2 | 51.2 | 45.6% | 4 |
| 16,384 | 22.2 | 29.7 | 33.7% | 2 |

轻负载另有两轮稳态整卡采样，旧版均值为 3.1%，新版为 3.8%，两组范围重叠。单独的立即回读测试连续等待六个 fence，每次分别以 CPU 参考值校验全部 262,144 个字。上游 coherent_memory 用例还覆盖了两轮 CPU 写入、GPU 拷贝和 CPU 读取。默认安装路径完成相同回归。此次测量范围为 Vulkan 计算回读。

宿主原版诊断构建对 192 次 1 MiB 请求的累计均值约为映射 0.8 微秒、读取和形成中间缓冲 6.2 毫秒、解除映射 0.4 微秒。客体记录到下载请求往返约 18.9 毫秒，该时间已包含宿主处理，不应相加。客体解码和合并另外约 3.2 毫秒。

上游 pnext 测试在 Release 模式下将带副作用的 assert 表达式编译掉，原版和补丁版的测试均异常退出。使用启用断言的测试程序链接补丁版 Release 库可通过该用例。
