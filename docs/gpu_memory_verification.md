# GPU 显存验证

引擎内部有 `rhi::Device::allocatedMemoryBytes()`，统计所有显式
`vkAllocateMemory` 的存活字节（缓冲/纹理/离屏目标/交换链深度/MSAA）。
它**不包含**驱动内部缓存（命令缓冲池、描述符池、驱动分配的隐式内存等）。

本机（Arch + NVIDIA RTX 4060 Laptop，nvidia-open 615）不支持
`VK_EXT_device_memory_report`（vulkaninfo 确认），因此无法在进程内获得
驱动侧显存明细。

## 外部实测（2026-12-05）

方法：12000 帧 `test_gpu_soak`，进程外每 200ms 采样整卡显存：

```bash
OW_HIDDEN=1 OW_SOAK_FRAMES=12000 ./build/test_gpu_soak &
while kill -0 $!; do
  nvidia-smi --query-gpu=memory.used --format=csv,noheader,nounits
  sleep 0.2
done
```

结果：

| 指标 | 数值 |
| --- | --- |
| 运行前整卡显存 | 6144 MB |
| 运行中采样峰值 | 6345 MB（较基线 +201 MB） |
| 运行中采样最低 | 6137 MB |
| 退出后整卡显存 | 6102 MB（回到基线） |
| 引擎显式分配（12000 帧） | 78.1 MB → 78.1 MB（零增长） |
| 帧时中位（前/后 50 帧） | 1.70 ms / 2.18 ms |

结论：显式分配记账稳定；外部整卡采样显示进程总占用（含驱动内部缓存）
峰值约 +200 MB，退出后完全归还，12000 帧无增长。驱动内部明细仍无法
按分配类别拆解，但总量层面的泄漏已排除。

## RenderDoc（按帧拆解，可选）

```bash
renderdoccmd capture ./build/ow_forest_demo --frames 60
```

打开捕获，查看 Resource Inspector / Memory 面板的显存占用。
注意：捕获会在 GPU 热点路径注入开销，不适合长时 soak，只用于单帧快照。

## 结论

- 引擎侧显存记账（`allocatedMemoryBytes`）已在 ctest 中断言稳定
  （gpu_soak、forest_stream_soak 等）。
- 驱动内部缓存在进程内不可见；已用外部采样确认总量有界且退出后归还。
