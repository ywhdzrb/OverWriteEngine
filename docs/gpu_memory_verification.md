# GPU 显存验证（已知限制）

引擎内部有 `rhi::Device::allocatedMemoryBytes()`，统计所有显式
`vkAllocateMemory` 的存活字节（缓冲/纹理/离屏目标/交换链深度/MSAA）。
它**不包含**驱动内部缓存（命令缓冲池、描述符池、驱动分配的隐式内存等）。

本机（Arch + NVIDIA RTX 4060 Laptop，nvidia-open 615）不支持
`VK_EXT_device_memory_report`（vulkaninfo 确认），因此无法在进程内获得
驱动侧显存明细。外部工具方案：

## RenderDoc

```bash
# 图形界面：捕获一帧
renderdoccmd capture ./build/ow_forest_demo --frames 60
# 打开捕获，查看 Resource Inspector / Memory 面板的显存占用
```
注意：RenderDoc 需要 Vulkan 层支持；捕获会在 GPU 热点路径注入开销，
不适合长时 soak，只用于单帧快照。

## NVIDIA 系统工具

```bash
nvidia-smi --query-gpu=memory.used,memory.total --format=csv -l 1
```
在运行 demo/soak 时采样，观察整卡显存变化（含其他进程）。

## 结论

- 引擎侧显存记账（`allocatedMemoryBytes`）已在 ctest 中断言稳定
  （gpu_soak、forest_stream_soak 等）。
- 驱动内部缓存无法在进程内验证，属已知限制；需要外部工具在同一机器上
  复核。
