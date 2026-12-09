# Windows Vulkan 控制开销与并发深度探针

`control-depth.c` 使用普通 Vulkan 1.1 接口和 Windows QPC。每个在途槽独立拥有 1 MiB 映射、描述符、命令缓冲区和 fence。每次完成按不同种子核对全部 262,144 个字。输出每次提交到应用首次读数的延迟、各 API 区间的均值和整个循环的吞吐。

在 MSYS2 UCRT64 环境编译探针及 shader（需要 GCC、Vulkan 开发包与 glslangValidator）：

```sh
gcc -std=c11 -O3 -Wall -Wextra -Werror -static control-depth.c -o probe.exe -l:libvulkan-1.dll.a
glslangValidator -V ../vk-readback.comp -o r256.spv
sed 's/round < 256/round < 16384/' ../vk-readback.comp > r16384.comp
glslangValidator -V r16384.comp -o r16384.spv
glslangValidator -V dense256.comp -o dense256.spv
```

从已配置 Vulkan ICD 的 Windows 入口运行。参数依次为 shader、最短秒数、shader 轮数、在途深度（1、2、4）、输入模式（clean、write、dense）、最少派发数。固定工作量测试将秒数设为 0，最后一个参数设为相同值；各深度先预热两倍槽数，计时包括最后一批的等待及全量核验。

```cmd
probe.exe r256.spv 0 256 1 clean 192
probe.exe r16384.spv 0 16384 2 clean 192
probe.exe dense256.spv 0 256 4 dense 192
```

`MEAN_US` 给出 begin、record_body、end、submit、wait、reset、submit_to_read 的微秒均值。`LAT_US` 为每次 submit_to_read 微秒数，其中包含应用轮到该槽之前处理其他槽的时间。吞吐使用 `PASS` 行的 dispatch_per_s。三个录制区间包含客体包装和时钟读取开销。多个在途提交的延迟区间可以重叠。

## 深度 2 时合并 fence 重置

最后一个可选参数指定回收方式。默认 `rolling` 在一个槽完成后重置该 fence 并立即补充提交；`group-single` 等待并逐一校验一组槽后分别重置；`group-batch` 采用相同的成组回收顺序，通过一次 vkResetFences 重置整组。末尾不足一组时只重置本次实际等待成功的 fence。`RESET_CALLS` 统计正式测量区间内的 Vulkan 重置调用。用相同的 shader、深度与派发数对比三种模式。

```cmd
probe.exe r16384.spv 0 16384 2 clean 128 group-batch
```

## 成组等待和提交

同一队列上的独立命令可使用以下回收方式。每个槽的输出、种子与完整性校验仍然独立。

| 模式 | 提交与完成通知 |
|---|---|
| `group-wait` | 每槽立即提交，使用各自的 fence。整组用一次 wait-all 等待，逐槽读取，再一次重置整组 fence。 |
| `split-submit` | 先录完整组，再按序分别提交。仅在最后一次提交挂上覆盖该组的 fence，随后等待并重置一次。 |
| `group-submit` | 先录完整组，一次提交多个命令缓冲区。整组共用一个 fence，随后等待并重置一次。 |

`API_CALLS` 统计正式窗口的提交、等待、重置 API 调用。`READY_TO_READ_US` 从该命令录制完毕计至客体首次读取，包含凑批时间。`LAT_US` 从实际提交开始计时。深度 2 时可取每对中第一条记录来评估首个结果延迟。共享调用的耗时只计一次，`MEAN_US` 按派发数摊销，wait 统计实际等待调用的耗时。

```cmd
probe.exe r256.spv 0 256 2 clean 128 group-wait
probe.exe r256.spv 0 256 2 clean 128 split-submit
probe.exe r256.spv 0 256 2 clean 128 group-submit
```

## 备用 fence 和轻载预录

`defer-single` 与 `defer-batch` 使用滚动回收、在途深度加四个 fence。每四个成功等待的 fence 各自重置或一次批量重置，结束前处理余数。`param-record` 和 `param-reuse` 沿用成组提交，并使用每槽独立的参数缓冲区。前者每次录制，后者在该槽第一次使用时录制，等待前一次使用结束后即可改变种子并复用命令。参数模式使用带 `SLOT_PARAMETERS` 的 shader。

```sh
glslangValidator -V -DSLOT_PARAMETERS=1 ../vk-readback.comp -o param.spv
```

```cmd
probe.exe r16384.spv 0 16384 2 clean 128 defer-single
probe.exe r16384.spv 0 16384 2 clean 128 defer-batch
probe.exe param.spv 0 256 2 clean 128 param-record
probe.exe param.spv 0 256 2 clean 128 param-reuse
```

`WARM_RECORDS` 和 `RECORD_CALLS` 分别在预热结束和正式窗口结束时读取累计录制次数，两者之差是正式窗口录制次数。`PREP_TO_READ_US` 从当次准备输入参数前开始计时；预录模式的 `READY_TO_READ_US` 从本次更新参数完成算起。每次派发仍使用不同种子并验证全部输出。
