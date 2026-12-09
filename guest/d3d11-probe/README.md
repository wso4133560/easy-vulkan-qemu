# Windows D3D11 绘制与回读

这个 x64 D3D11 控制台程序通过 D3D11CreateDevice 请求硬件设备，按 11_0、10_1、10_0 的顺序协商功能级别。它用顶点和像素着色器绘制全屏三角形，再将 64 × 48 的 RGBA8 图像复制到 staging 资源。Map 返回后逐行核对 3,072 个像素的四个通道。预期输出为 `pixels=3072 mismatches=0 fnv1a32=aedd17c5 PASS`。程序同时打印 D3D11、DXGI 的 DLL 路径及 DXGI 适配器，任何 API 错误或像素差异都会返回非零退出码。

在装有 MinGW-w64 的 Linux 环境中执行 `make`。使用 MSYS2 UCRT64 的本机 GCC 时可执行 `make CC=gcc`。

在已配置 Easy Vulkan renderer、主机与端口的来宾会话中执行下列命令。使用 DXVK 发布归档中的 x64 目录，ICD 路径应指向实际安装清单。脚本将两个 DLL 和程序复制到独立的临时目录，沿用调用者的传输环境变量，并输出 DXVK 日志目录。

```powershell
.\run-dxvk.ps1 -DxvkX64 C:\test\dxvk-1.5.5\x64 -IcdManifest C:\EasyVulkan\icd.json
```

在 vgpu3d 来宾中把 `-IcdManifest` 改为 virtio 的 Vulkan ICD 清单可复用相同的 DXVK 和程序。直接运行未携带本地 DXVK DLL 的 `draw.exe` 可检查 Windows 默认 D3D11 路径。判断使用的设备时需结合 DXGI 适配器名、日志中的 Vulkan 设备和所选清单。该用例覆盖离屏绘制与回读。

DXVK 版本和驱动功能要求可在上游查阅。[DXVK 1.5.5](https://github.com/doitsujin/dxvk/releases/tag/v1.5.5) · [DXVK 1.10.3](https://github.com/doitsujin/dxvk/releases/tag/v1.10.3) · [DXVK 3.2.1](https://github.com/doitsujin/dxvk/releases/tag/v3.2.1) · [驱动要求](https://github.com/doitsujin/dxvk/wiki/Driver-support)

## Windows 11 实测

同一份 draw.exe 在两个 Windows 来宾中运行。两台虚拟机共用 Ubuntu 宿主的 RTX 3080。Easy 使用原有传输启动选项，桌面回传关闭。vgpu3d 使用设备驱动已注册的 virtio Vulkan ICD。

| 路径 | DXVK 版本 | D3D11 结果 |
|---|---|---|
| Easy 原发行版 | 3.2.1 | DXVK 枚举到 RTX 3080，但拒绝该设备，日志明确要求 Vulkan 1.3。CreateDevice 返回 0x80004005。 |
| Easy 原发行版 | 1.10.3、1.5.5 | DXVK 探测 11_0、10_1、10_0 均失败。CreateDevice 返回 0x80070057。 |
| Easy 综合 V3 | 1.5.5 | FL11_0，3,072 个像素全部一致。宿主 command ring 统计 12 批、53 条命令、1 次 draw。 |
| Easy 综合 Release 6 | 1.5.5 | FL11_0，3,072 个像素全部一致，退出码 0。宿主统计 12 批、54 条命令、1 次 draw，无溢出。 |
| vgpu3d Venus | 3.2.1、1.10.3、1.5.5 | 三个版本均为 FL11_0，各自核对全部像素并返回 0。 |
| vgpu3d 默认 D3D11 | 系统 D3D11、DXGI | FL11_0，适配器为 vgpu VirtIO GPU 3D (WDDM)，1af4:1050，全部像素一致，退出码 0。 |

所有成功用例的回读摘要均为 aedd17c5。V3 的 Windows 串口保留了像素校验、功能级别和宿主命令计数，未采集子进程退出码。Release 6 使用相同探针复测，并明确记录退出码 0。旧版 DXVK 默认会对应用上报 AMD 的 PCI 标识，实际后端以 Vulkan 设备名与宿主 renderer 日志核对。[DXVK 1.5.5 的 DXGI 适配器实现](https://github.com/doitsujin/dxvk/blob/v1.5.5/src/dxgi/dxgi_adapter.cpp)

Easy 综合版包含 `patches/vulkan_remote/dxvk-legacy-d3d11.patch`。补丁将独立的 shaderDrawParameters 特性查询、创建设备时的请求和 Vulkan 1.1 聚合结构内的同一位传给真实驱动。对复制目的为线性图像的操作，在 fence 完成后将目标加入已有的 coherent 回读流程。参考机器上，单独加入特性转发可以创建设备，但读回了 3,072 个全零像素，加上复制目标跟踪后全部通过。Windows 来宾实测两笔 128 MiB 分配使用 native-shadow，回读覆盖了该分支。DXVK 1.10.3 对 hostQueryReset 和 transformFeedback 的功能要求比 1.5.5 更高。综合版此次验证的 DXVK 版本为 1.5.5。[上游 1.10.3 的功能级别检查](https://github.com/doitsujin/dxvk/blob/v1.10.3/src/d3d11/d3d11_device.cpp)

首次实测的 Easy V3 ICD 的 SHA-256 为 `e3dbbcaa40ca41803b293ff1bde6ada222692a092f9ddb551a8eed8ff4a5d7d0`，renderer 为 `68158f730e90b5358a0e2a6d0a62a4d3a1400826d92daf9a11f346adc8017bbb`。程序为 `8199f96712841338bd116de3db33fc7412883f68d74acf4c23928b628f837c59`。

Release 6 另在复制到使用 HOST_VISIBLE 内存的线性 staging 图像后，向真实 command buffer 添加一条 TRANSFER_WRITE → HOST_READ 屏障。Windows 实机 trace 显示旧 DXVK 在该复制后的原始目标阶段没有 HOST，fence 完成仅保证执行顺序。独立 Windows AMD 780M renderer 观测到回读用例新增一条屏障，GPU 内部纹理复制对照用例完成 draw、copy 和 event 等待，新增屏障为零。RTX 3080 来宾的 Release 6 复测对应 ICD SHA-256 `047d6dee2f86ed2aaca88ad0da15ffb14c07741051f4e99731d9068ab5fbb1ef`、renderer `11a5f175edf600937849c89f929dbd7ea50df0baa4fee60633df24a3ba32be63`。[Vulkan fence 和 host 可见性](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-fences-waiting)
