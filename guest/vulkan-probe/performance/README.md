# Windows Vulkan 控制开销与并发深度探针

`control-depth.c` 使用普通 Vulkan 1.1 接口和 Windows QPC。每个在途槽独立拥有 1 MiB 映射、描述符、命令缓冲区和 fence。每次完成按不同种子核对全部 262,144 个字。输出每次提交到应用首次读数的延迟、各 API 区间的均值和整个循环的吞吐。

在 MSYS2 UCRT64 环境编译探针及 shader（需要 GCC、Vulkan 开发包与 glslangValidator）：

```sh
gcc -std=c11 -O3 -Wall -Wextra -Werror -static control-depth.c -o probe.exe -lvulkan-1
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
