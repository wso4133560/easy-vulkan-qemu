# 12597 窗口读回与呈现

这里是 x64 实验补丁。主线构建不会自动应用它们。两项实验独立开关，均默认关闭。内核驱动、当前帧所有权和正常安装包保持原样。

## 构建

使用 [12594 读回诊断](../../tools/copy_clock/README.md) 的 Triton 暂存源码，沿用 12592 的 DXVK，关闭管线预热。这里没有叠加 12596 定时器补丁。准备三个独立副本，分别指向 video 源码、已经准备好的 Triton stage 和 x64 Windows Venus 的 Mesa 源码。先核实 hashes.json 中各输入文件的第一个摘要，补丁后核实第二个摘要。摘要计算前先将文本换行归一成 LF。

~~~sh
set -eu
S="$VIDEO/guest/window_submit"
apply_window_patch() {
  patch -d "$1" -p1 --fuzz=0 --dry-run < "$S/$2.patch"
  patch -d "$1" -p1 --fuzz=0 < "$S/$2.patch"
}
apply_window_patch "$VIDEO" planes-submit
cp "$S/video_submit.inc" "$VIDEO/guest/triton/"
apply_window_patch "$STAGE" staged-submit
apply_window_patch "$WINMESA" feedback
cp "$S/evq_feedback_wait.h" "$WINMESA/src/virtio/vulkan/"
~~~

从已打补丁的副本编译 vgpu_av1_video.c、tritonState.c、tritonDxgi.c，链接 x64 vgpu_d3d11.dll。切勿在编译前重新准备 stage 而丢弃补丁。重编 Mesa 的 vn_common.c 和 x64 vulkan_virtio.dll。验证目录中的签名、文件摘要、实际设备版本后在隔离机运行。各模式必须新建进程。硬件配置、样片和浏览器启动命令不变。

| 开关 | 值 1 的行为 | 限制 |
|---|---|---|
| EVQ_VIDEO_SUBMIT | 像素着色器绑定新的有效视频平面后，第一个绘制调用结束时执行一次 Flush | 同次绘制的多个平面合并。只看到绑定关系，无法确认该着色器一定取样。未使用的绑定最多多提交一次 |
| EVQ_VN_FEEDBACK | 对围栏和信号量的初期等待缩短休眠请求。第 16 到 63 次上限 64 微秒，第 64 到 127 次上限 160 微秒 | 保留原有短等待、长等待、设备丢失和超时处理。只限定请求时长，操作系统实际唤醒时间可能更长。不开启忙轮询 |

## 交付约束

绘制后提早提交允许后续 CPU 工作与 GPU 工作并行。立即上下文仍由原来的线程操作。窗口 Blt 中的 Map、逐行写入和 Unlock 成功后才能把本帧的 coherent allocation 交给 pfnPresentCb。内层 D3D11Fence 没有传到 KMD 的这次复制。主表面 flip gate 没有提供这种依赖。提前返回、拿上一帧顶替或仅增加缓冲数均不能保证正确性。若要进一步异步化，必须先让消费者识别具体缓冲区及代次的完成信号，覆盖延迟生产、重用、取消和设备移除，并保留同步回退。

## 计时与检查

- 事件 82 是新绑定后首次绘制末尾的区间，session 为 1 表示执行了 Flush，0 表示对照。仅在采集开启时记录。
- 事件 83 记录获取 kmCtxLock 的等待。事件 84 从调用 pfnPresentCb 之前持续到释放锁之后，session 为 1 表示成功。该区间不含随后异步处理或实际扫描输出。早期未初始化锁的直接回调路径不产生这两条记录。
- 事件 16 止于 UMD 完成呈现准备。Map、CPU 复制与 Unmap 包含在其中。阶段 28 还包含 Unmap。不要相加嵌套的墙钟时间。
- 诊断使用单独的带时间戳渲染服务、EVQ_COPY_CLOCK=1 和 EVQ_AV1_TRACE=1。正式统计恢复不带标记的宿主服务并关闭客体计时。截图和暂停校验另开进程。浏览器命令行仅有程序路径和本地网址。
- 运行 video_window_submit 系列测试检查缺省、非法值、禁用、启用、多平面和重绑定。video_window_feedback 核对等待范围。video_edge_window 核对线程归属、重复和错序、嵌套计时和回调配对。真实图像另行校验。

edge_window 还核对同进程、线程、表面、尺寸和序号的成功 blt-lock 与 blt-source。before_write_us 由锁返回计至 CPU 行复制开始，cpu_copy_us 覆盖行复制与 Unmap，after_copy_us 由此计至成功 Unlock 后发布。三者之和为 release_us。该值衡量当前路径的生产时间，不能据此承诺采用异步方案可节约同样长的时间。
