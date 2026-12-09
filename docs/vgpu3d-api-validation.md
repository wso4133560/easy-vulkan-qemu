# Windows 客户机 vgpu3d API 验证

2026-12-09，Windows 11 build 26100 在 QEMU 11.1.4 和 NVIDIA GeForce RTX 3080 上通过 **23/23 项**。x64 与 WOW64 x86 两套系统图形入口均完成正确性读回。D3D12 报告 FL 12_1、Shader Model 6.6 和 DXR 1.1；OpenGL 为 4.6，OpenCL 为 3.0。宿主和来宾物理设备都报告 **Vulkan 1.3.289**，此配置的验证上限为 1.3。宿主 Vulkan 加载器报告的实例版本为 1.4.363。

驱动版本为 `1.0.26340.12530`。该版本为 x64 Windows 11 提供 WDDM 显示及渲染驱动，同一客户机中的 x86 程序使用 WOW64 用户态驱动。核心 API 验证使用 Windows 的系统入口，并读回像素、张量或着色器输出。每个探针都保存 stdout、stderr、退出码和可执行文件 SHA-256。[上游固定版本](https://github.com/fastchain/vgpu3d/tree/24abf2cee71fa129d88e71e4e6283c3de156db88)

## 范围

| 功能 | 进程位宽 | 验证内容 |
|---|---|---|
| D3D9 | x64、x86 | HAL 设备，渲染目标色及桌面窗口像素，Present |
| D3D10 | x64、x86 | D3D10CreateDevice、硬件适配器、ClearRenderTargetView、32×32 RGBA staging 全量读回 |
| D3D11 | x64、x86 | 编译顶点、像素着色器，绘制三角形，核对中心与背景色 |
| D3D12 | x64、x86 | DXGI 默认适配器、命令列表、fence、读回像素及 flip Present，独立枚举 FL、Shader Model、DXR tier |
| DXR | x64、x86 | BLAS/TLAS，DispatchRays 和 DXR 1.1 inline RayQuery 各核对 4,096 条射线 |
| OpenGL | x64、x86 | 系统 opengl32/WGL，输出 vendor、renderer、GL_VERSION，绘制、读回和 SwapBuffers |
| Vulkan | x64、x86 | 首设备名称及版本，执行 1,048,576 个整数的 compute，核对全部结果、fence 及 timeline 提交 |
| Vulkan RT | x64、x86 | 光追管线及 ray query 各核对 4,096 条射线 |
| OpenCL | x64 | 系统 OpenCL.dll、实际 GPU 的 CL_DEVICE_VERSION，编译核函数，核对 1,048,576 个 float，加上 map、fill、copy、sub-buffer 路径 |
| DirectML | x64 | 系统 DirectML.dll 在 D3D12 设备上执行 65,536 项浮点张量加法，核对所有元素 |
| DWM | x64 桌面 | 获取 DWM 帧计数，用 12 次颜色切换检查实际桌面像素，记录同一交互会话 DWM 的 vgpu3d/DXVK 模块 |
| 显示器唤醒 | x64 桌面 | 观察 Windows 电源通知的显示关闭及打开，随后再次验证 DWM 合成 |

上游只为 x64 提供 OpenCL 和 DirectML。成功的合成计数与像素可以证明桌面刷新。要把合成归因到 vgpu3d，还应核对 DWM 进程的驱动模块或按进程 GPU 证据。显示器电源通知覆盖显示熄屏和再次点亮。S3、S4、宿主休眠恢复属于独立场景。上游对这个版本要求关闭 Fast Startup 及休眠。[上游安装说明和支持范围](https://github.com/fastchain/vgpu3d/blob/24abf2cee71fa129d88e71e4e6283c3de156db88/README.md)

## 构建与执行

在 Linux 准备 MinGW-w64 x86_64 和 i686 的 POSIX GCC、x64 G++、支持 ID3D12Device7 的 MinGW-w64 头文件、Vulkan-Headers 1.3 或更新版本及 Windows SDK 的 DirectML.h。Windows SDK 10.0.26100.0 用于本次构建。可选环境变量 `DXR_INCLUDE` 仅为 DXR 构建补充较新的 MinGW-w64 头文件。构建脚本固定上游提交，检查上游测试源码是否已修改，要求目标目录为空。产物采用系统 API 的导入库或 LoadLibrary，测试包不附带 DLL。

```sh
git -C /path/to/vgpu3d checkout --detach 24abf2cee71fa129d88e71e4e6283c3de156db88
guest/vgpu3d-smoke/build.sh /path/to/vgpu3d temp/vgpu3d-suite \
  /path/to/WindowsSDK/Include/10.0.26100.0/um /path/to/Vulkan-Headers/include
```

将整个输出目录放到客户端。在来宾的交互桌面运行 x64 PowerShell，管理员权限可提高 DWM 模块信息的可见性。使用新的结果目录，保持桌面解锁。桌面检查会显示测试窗口，`-DisplayWake` 会在这个来宾中请求短暂熄屏。

```powershell
.\run.ps1 -OutputDirectory C:\vgpu3d-results -DisplayWake
```

`results.json` 及每项探针日志保存在所给目录，`run.log` 记录 WDDM 设备及错误码、两套 ICD 注册信息和系统 Vulkan/OpenCL/DirectML DLL。可用 `-SerialPort COM1` 同步输出至专用串口。测试检测到进程中的 Vulkan 驱动选择覆盖变量时会中止。退出码 0 表示本次全部选中项目通过，1 表示至少一项失败，2 表示套件未能执行。未运行的项目保留为未验证。

## 实测记录

历史安装镜像曾在签名驱动已进入 DriverStore 后，因旧的 Vulkan remoting 注册项导致显存检测报错。历史 vkQuake 运行显式设置过 Vulkan ICD 环境变量，只可作为该 Vulkan 路径的单项记录。全套验证使用独立磁盘 overlay、独立 OVMF 变量以及安装介质中的官方 NSIS。官方驱动安装程序 SHA-256 为 `a097a2435b6e1f79027de87d02cdadcb314170568535a51b621ebb41ad2e8020`，配套 LunarG 运行时安装程序为 `3f03bda2522d1d10d05461ce8a47364f9af6f5dc8642b7c45e43943dba164303`。[驱动介质清单](../guest/vgpu3d/release.json)


本次宿主能力检查通过。QEMU 11.1.4 与 `/usr/lib/virgl_render_server` 在 `/dev/dri/renderD128` 识别到 NVIDIA GeForce RTX 3080。来宾为 Windows 11 build 26100，使用独立 qcow2 子盘、独立 OVMF 变量和 QMP/VNC/串口。组合测试盘 SHA-256 为 `640c2739df1bafb25e264ca14e7051c844face65ee115c7b46a972ac928497d2`，其中的产品安装文件来自 `driver-release.iso`，该 ISO 的 SHA-256 为 `de81f67c585af098246ac62b19f467115ac81f956d2a3c98633d969ed19a88da`。

安装前，当前设备为 `PCI\VEN_1AF4&DEV_1050`，WDDM 版本 1.0.26340.12530、设备码 0、oem4.inf。来宾本地计算机的 My、Root、TrustedPublisher 均存在同一个测试证书。两种位宽都已有 Vulkan/OpenCL/DirectML 运行时，Secure Boot 状态为 0，休眠文件不存在。旧 remoting Vulkan 清单处于启用状态。该子盘可测重新安装及旧清单迁移。全新安装应另取起始即为 Basic Display 且无驱动证书的来宾。

首次运行的产品包装脚本在 NSIS 执行后查询不存在的 RunOnce 值时报错。修复后的产品 ISO SHA-256 为 `d785da657a0c34476213d31b20a37cea28414559228f464cb6adae821af4a1d1`。在同一独立子盘中，夹具将已知旧 ICD 的 DWORD 恢复为原始值 0。第二次运行未修改的 NSIS 及修复后的公共入口，记录切换为 1、WDDM 设备状态 0、驱动版本 1.0.26340.12530，安装进程退出 0。两种位宽的 Vulkan 加载器已存在，本次未触发 LunarG 安装分支。组合复测盘 SHA-256 为 `16229fe9b525be559e562e3269dbc8b232c2745d68afdf42b8cd2dbad17d45b1`。随后 Windows 正常关机，QEMU 进程退出，再从同一私有子盘冷启动。


### 读回与执行证据

| 检查 | 实测结果 |
|---|---|
| D3D9、D3D10、D3D11 | 两种位宽的 D3D9 渲染目标和上屏窗口像素通过。D3D10 各读回 1,024 像素、0 处误差。D3D11 均读到正确的橙色三角形和蓝色背景。 |
| D3D12、DXR | 两种位宽均读回 RGBA (64,127,191,255)，落在探针允许的 UNORM 量化误差内，且成功 Present。DXR pipeline、inline RayQuery、压缩 BLAS 和扩展后的 state object 每条路径均为 4,096/4,096。 |
| Vulkan | RTX 3080 的 Venus ICD 在两种位宽均完成 1,048,576 个整数计算并全部正确。光追管线及 ray query 各 4,096/4,096，其中预期命中 2,012、未命中 2,084。 |
| OpenGL | 两种位宽均报告 Mesa 27.0.0-devel 的 Zink、4.6 Compatibility Profile 和 Virtio-GPU Venus (NVIDIA GeForce RTX 3080)，三角形像素和背景像素通过。 |
| OpenCL、DirectML | x64 CLVK 报告 OpenCL 3.0，向量加法的 1,048,576 个 float 全部正确，map、fill、copy、sub-buffer 一致性检查通过。系统 DirectML 1.15.5 在 D3D12 上计算 65,536 个 float，0 处误差。 |
| 桌面与唤醒 | DWM 实际载入 DriverStore 中的 vgpu_d3d11.dll、dxvk_d3d11.dll、vulkan_virtio.dll。同一 DWM PID 1152 的 3D 引擎 RunningTime 原始计数增加 3,856,858。12/12 次桌面像素和帧推进通过。显示电源通知依次为 1、0、1，唤醒后再次通过 12/12。 |

原始套件 ZIP 是在来宾内部生成的，包含 48 个文件。将其还原到宿主后核对 SHA-256 为 `4e015400df3f0b30907468fd984c5cc5a3fb9e825dfa67f317d3d4423a97a0d6`。逐项将 results.json 中运行时校验的 23 个 SHA-256 与 21 个 PE 的清单比对，全部一致。没有设置 VK_DRIVER_FILES 或 VK_ICD_FILENAMES。WOW64 的 Vulkan、D3D、OpenGL 注册路径和探针结果均单独保存在日志中。

按宿主时钟，测试程序运行于 17:26:35 至 17:29:38（UTC+8）。用 QEMU PID 1763761 的动态子进程树过滤 NVIDIA pmon，在 52 个采样秒内得到 71 条 SM 利用率大于零的进程记录，单进程单次最高 36%。记录覆盖这一组正确性测试，采样粒度不足以给每一条短指令单独归因。该时段宿主也运行了独立的 Linux 功能测试，套件日志中的毫秒数仅用于诊断。

### 工作区产物

- `temp/vgpu3d-api-hvv8Agdm/vgpu3d-smoke.zip` 包含 21 个 PE、PowerShell 入口和 SHA256SUMS。
- `temp/vgpu3d-api-hvv8Agdm/vgpu3d-api-evidence.zip` 包含来宾结果、串口、各阶段安装清单、宿主 Vulkan 版本、仅属本 VM 的 NVIDIA 采样和按宿主时间标注的用例起止点。
- `temp/vgpu3d-hxD21l/api-vm-f840Ep/` 保存可检查的独立 overlay、私有固件变量、安装介质和原始采集数据。

覆盖范围限于这台 NVIDIA 宿主、Windows 构建、驱动版本和已列路径；AMD、Intel、WHQL 认证、长期稳定性、系统挂起恢复，以及完整 API 一致性套件仍未经本次验证。
