# Windows 图形后端的性能与功能

easy 的 Vulkan ICD 可以让应用在宿主游戏窗口绘制。工作台的另一个启动选项使用 vgpu3d 的 WDDM 驱动，提供 Windows 系统显卡和来宾桌面。选择后端会同时改变驱动、呈现路径和应用通过系统加载器可用的 API。

## 在同一 RTX 3080 上运行 vkQuake

4 vCPU、8 GiB 的 Windows 11 运行同一份 vkQuake demo1。每种组合三轮，每轮 969 帧。下表的分位数取自应用端相邻成功呈现调用返回的时间间隔。

| Vulkan 交换链 | easy 宿主直显中位 FPS | vgpu3d 桌面中位 FPS | easy P95 / P99（ms） | vgpu3d P95 / P99（ms） |
|---|---:|---:|---:|---:|
| 640×480 | 101.0 | 68.2 | 12.90 / 20.36 | 23.24 / 29.24 |
| 1920×1080 | 83.4 | 21.9 | 15.51 / 21.62 | 69.54 / 88.62 |

1920×1080 时这两条路径的游戏 FPS 相差 3.81 倍。每十帧抽样一次的独立诊断显示，vgpu3d 的单次图形队列提交区间中位数为 0.181 ms。该采样未覆盖整帧的 CPU 等待、呈现或 DWM。把 easy 的最终图像也送回 Windows 窗口，才能测出它为客体桌面显示付出的代价。[配对测试与原始统计口径](windows-vulkan-paired-display.md)

## 实际回传画面

对 release6 的独立 easy 客体，1080p vkQuake 回传轮完成 969 帧，游戏报告 79.5 FPS，Windows 原 HWND 客户区和 Vulkan 交换链均为 1920×1080。QMP 从客体显示设备抓取的画面能辨认武器、场景和 HUD。宿主直显的同机同尺寸对照轮为 80.2 FPS。两项都是单轮带抓图的游戏内计数。当前回传在宿主 GPU 将图像复制到暂存缓冲，经共享 BAR 交给客体，再由 GDI 绘入窗口。吞吐、不同画面的实际更新率和键盘到像素的时延应分别查看。[技术方案](windows-vulkan-desktop-present.md) · [可见帧和输入测试](windows-vulkan-desktop-bench.md)

同一个逐帧同步的标记程序用宿主 RFB 读取原窗口像素。在 640×480，easy 回传和 Venus 分别观测到 227/240、240/240 个不同帧，首次可见更新率分别为 7.79 和 7.85 FPS；在 1080p 分别观测到 221/240、240/240 个不同帧，更新率为 6.94 和 4.73 FPS。两种分辨率各自的 12 次 F8 均传到应用并产生可见变化。这个程序每帧串行等待 fence，RFB 实际采样频率也随显示后端不同，数据描述这一套标记与远程控制台的行为。游戏本身的可见帧率须在游戏输出上独立测量。

## 更换游戏后的结果

vkQuake2 在同一 RTX 3080 和同为 640×480、MAILBOX 的条件下呈现相反排序。三轮完整回放的 easy 中位数为 **44.5 FPS**，vgpu3d 为 **66.6 FPS**。按各轮游戏屏幕更新间隔的分位数取中位数，easy P95/P99 为 **32.47/37.38 ms**，vgpu3d 为 **22.79/28.20 ms**。每轮 633 帧的服务器帧号序列相同。vkQuake 和 vkQuake2 的帧间隔采集点不同，分位数只在同一游戏内作比较。[第二款游戏](windows-vulkan-second-game.md)

easy 的一轮进程从初始化至销毁记录到 781,458 次 draw、2,054,926 条环命令和零次环溢出。考察的 8 次分配均走宿主影子内存，其中一笔 32 MiB 的分配超过直接映射池容量。独立诊断轮测得 easy 的 vkQueueSubmit 客体耗时合计 11.016 ms/帧，每帧约 1.49 次。相同口径下 vgpu3d 的 vkQueueSubmit 为 0.263 ms/帧，较多时间花在 vkQueuePresentKHR。即使游戏没有显式调用 FlushMappedMemoryRanges，easy 的 QueueSubmit 仍会先调用 publish_coherent_mapped()。建议用提交序号关联两端日志，按各端单调时钟分别测量隐式刷新、命令环排空、宿主解码/原生提交、等待回执，再只改变映射池容量复测 32 MiB 分配。

## 普通 D3D11 应用

同一个 Windows x64 程序请求硬件设备与 D3D feature level 11_0，绘制后读回 3,072 个像素。easy 加入设备特性转发和线性图像读回修复后，使用 DXVK 1.5.5 在 RTX 3080 上逐像素通过，FNV-1a 为 `aedd17c5`。宿主 renderer 记录到一次真实 draw。easy 的 Vulkan 路径向应用报告 1.1；在本机，DXVK 3.2.1 因需要 Vulkan 1.3 跳过设备。相同用例通过 vgpu3d 的系统 D3D11、DXVK 1.5.5、1.10.3 和 3.2.1 均获得相同像素。这个用例覆盖单次离屏绘制和读回，游戏性能单独测量。[D3D11 程序、日志与版本矩阵](../guest/d3d11-probe/README.md)

## Windows 默认驱动实测

固定版 vgpu3d 在两块独立 Windows 11 测试盘各通过一次完整冷启动验证。一块用于已装驱动的升级，另一块从 Microsoft 基本显示驱动、无 vgpu3d INF 和测试证书开始首次安装。首次安装使用测试签名模式，通过标准 VGA 预置后切换为单个 Venus 适配器。两块盘的 WDDM 设备状态均为 0，系统默认入口各自通过 23/23 项验证，覆盖 x64 和 x86 的 D3D9/10/11/12、Vulkan、OpenGL、DXR 及 Vulkan 光追，还包括 x64 OpenCL 和 DirectML。这个宿主向来宾实际提供 Vulkan 1.3.289、OpenGL 4.6、D3D feature level 12_1 和 Shader Model 6.6。DWM 进程载入相应驱动，3D 引擎计数前进；Windows 熄屏、唤醒后重新采集的 12 个桌面颜色全部正确。[各 API 的验证口径与证据](vgpu3d-api-validation.md)

同一轮实验里的另一块旧 Venus 基准盘在 vkQuake2 截图轮结束后出现 QEMU 控制台没有活动显示，无法继续测可见帧。对照改用刚完成冷启动和 23 项验证的独立产品盘。旧盘已经正常关机，根因仍待复现。后续应分开验证驱动主动熄屏唤醒、长时间空闲后的唤醒及应用退出后三种情形。

## 两种后端各自已覆盖的能力

| 场景 | easy 自有 Vulkan 路径 | 工作台选择 vgpu3d/Venus |
|---|---|---|
| Windows 桌面 | 可把受支持 Vulkan 窗口的图像回传给 GDI；系统桌面仍由原来的显示驱动管理 | WDDM 设备直接管理 Windows 桌面，已验证 DWM 使用其 3D 引擎 |
| 常规 Windows 游戏 | 两款 x64 Vulkan 游戏有固定回放；D3D11 经 DXVK 1.5.5 已验证绘制和读回。当前 Vulkan 1.1 能力限制了新版 DXVK | 系统 D3D9–12 和 DXVK 3.2.1 已有用例通过。完整 D3D11 游戏回放仍待验证 |
| 应用兼容性 | 现有实测集中在 x64 Vulkan 和旧版 DXVK。x86、OpenGL、OpenCL、DirectML、光追仍缺少同等覆盖 | 本机 x86/x64 图形、光追，以及 x64 OpenCL 和 DirectML 的用例已通过 |
| 长时间运行与其他显卡 | 需要真实游戏的帧送达统计、切窗和长时间空闲复测 | 单台 RTX 3080 已验证系统 API；旧测试盘丢失活动显示的条件及其他 GPU 的兼容性仍待验证 |

## 接下来最值得做的对照

1. 在 vkQuake2 的同一段回放，按提交序号统计隐式刷新扫描和实际上传字节、命令环冲刷用时、宿主原生提交及回执等待。用关闭诊断的三次回放复核总 FPS 和 P95/P99，保留固定帧图像。
2. 在真实游戏的一小块画面写入帧编号，对照开关前后的游戏时间，先量出插桩开销。保持桌面分辨率、刷新率和观测方法一致，统计宿主直显、easy 回传及 Venus 实际交付过的游戏帧和 F8 到像素响应。标记探针与真实游戏的提交频率已有数量级差异。
3. 用一款带固定回放的 D3D11 游戏验证工作台，两条路径分别使用 easy 已通过的 DXVK 版本和 vgpu3d 默认驱动。在同一 Windows 桌面尺寸上记录实际画面、帧时间及输入延迟，检查窗口切换和分辨率切换。

## 选用与验证

| 需要回答的问题 | 验证方法 |
|---|---|
| 游戏实际显示多流畅，按键后何时变化 | 对 easy 宿主直显和客体桌面分别编码帧号、采集可见像素，报告唯一帧率、遗漏帧数、P95 可见帧间隔及输入至首次可见变化的时间。[测量工具](windows-vulkan-desktop-bench.md) |
| vkQuake 的优势是否也出现在不同游戏 | 使用 vkQuake2 的公开试玩回放，核对固定帧号、准确截图和多轮帧时间，并记录 Vulkan 主机内存和 fence 路径。[第二款游戏](windows-vulkan-second-game.md) |
| 普通 Windows 应用能否自动调用硬件 | 在独立系统盘安装驱动、重启，用系统加载器分别跑 x64/x86 图形和计算用例，核对适配器、像素或计算结果。[安装](vgpu3d-backend.md) · [验证矩阵](vgpu3d-api-validation.md) |

vgpu3d 的上游实现涵盖 WDDM 显示与 DWM、Vulkan、D3D9–12、OpenGL 以及 x64 OpenCL 和 DirectML。工作台集成这套驱动后，操作系统的默认图形路径和 easy 的专用 Vulkan 传输各自保留。某个驱动版本接受哪些普通应用，仍由对应加载路径、位数和实机结果决定。[上游驱动与 API 表](https://github.com/fastchain/vgpu3d/blob/24abf2cee71fa129d88e71e4e6283c3de156db88/README.md#-supported-apis-and-engines)
