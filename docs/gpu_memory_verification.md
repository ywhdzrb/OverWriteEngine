# GPU 显存验证

引擎内部有 `rhi::Device::allocatedMemoryBytes()`，统计所有显式 `vkAllocateMemory` 的存活字节（缓冲/纹理/离屏目标/交换链深度/MSAA）。它不包含驱动内部缓存（命令缓冲池、描述符池、驱动分配的隐式内存等）。

进程内记账只覆盖引擎自己分配的部分。要确认整卡占用有界，用外部工具按固定间隔采样。

## 外部采样

运行长时间 soak 测试，进程外按固定间隔采样整卡显存。以 NVIDIA 为例：

```bash
OW_HIDDEN=1 OW_SOAK_FRAMES=12000 ./build/test_gpu_soak &
pid=$!
while kill -0 "$pid"; do
  nvidia-smi --query-gpu=memory.used --format=csv,noheader,nounits
  sleep 0.2
done
```

AMD 用 `rocm-smi --showmeminfo vram`，其他平台用对应厂商工具。判断标准：

- 运行期间 `allocatedMemoryBytes()` 不增长；
- 整卡采样峰值有界，不随帧数上升；
- 退出后回落到启动前水平。

## RenderDoc（按帧拆解）

```bash
renderdoccmd capture ./build/ow_forest_demo --frames 60
```

打开捕获，查看 Resource Inspector / Memory 面板。捕获会在 GPU 热点路径注入开销，只用于单帧快照，不适合长时 soak。

## 结论

- 引擎侧显存记账可以在 ctest 中断言（gpu_soak、forest_stream_soak 等）。
- 驱动内部缓存在进程内不可见，用外部采样确认总量有界且退出后归还。
