// GPU 深度排序插件：计算着色器 bitonic sort（≤2048 元素）。
// 用途：透明物体/粒子的 GPU 端深度键排序原语；GpuTransparentSorter 接入
// Renderer 的透明单元排序服务。
// 生命周期：RHI 资源必须早于 Device 销毁；record 后需 waitIdle 再 readback，
// record/readback 不得并发；sort 内部用 Device::submitCompute 独立提交（不呈现），
// 可在一帧的录制期间调用，但会同步等待 GPU 完成。

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <ow/gfx/renderer.hpp>
#include <ow/rhi/rhi.hpp>

namespace gpu_sort {

class DepthSorter {
public:
    // capacity 向上取整到 2 的幂，最大 2048（16KB shared memory，Vulkan 保底下限）。
    explicit DepthSorter(ow::rhi::Device& device, std::uint32_t capacity = 2048);
    ~DepthSorter();
    DepthSorter(const DepthSorter&) = delete;
    DepthSorter& operator=(const DepthSorter&) = delete;
    DepthSorter(DepthSorter&&) = delete;
    DepthSorter& operator=(DepthSorter&&) = delete;

    // 在已录制的帧内排序（不读回）。depth 数量不得超过 capacity。
    // descending = true 表示 far→near。
    bool record(ow::rhi::CommandList& commands, std::span<const float> depths,
                bool descending);

    // 同步排序（内部 submitCompute 独立提交并等待完成），用于离线/帧外任务。
    bool sort(std::span<const float> depths, bool descending,
              std::vector<std::uint32_t>& out_indices);

    // 读取最近一次 record 的结果（调用前需确保 GPU 已完成并 waitIdle）。
    // 返回原始索引，已剔除补零项。
    bool readback(ow::rhi::Device& device, std::vector<std::uint32_t>& out_indices) const;

    [[nodiscard]] std::uint32_t capacity() const noexcept;
    [[nodiscard]] std::uint32_t lastCount() const noexcept;

private:
    ow::rhi::Device* device_ = nullptr;
    std::unique_ptr<ow::rhi::Buffer> buffer_;
    std::unique_ptr<ow::rhi::Pipeline> pipeline_;
    std::uint32_t capacity_ = 0;
    std::uint32_t last_count_ = 0;
};

// Renderer 透明单元排序服务实现：同步 GPU 排序，单元数超过容量时返回 false
// 让 Renderer 回退 CPU 排序。
class GpuTransparentSorter final : public ow::gfx::Renderer::TransparentSorter {
public:
    explicit GpuTransparentSorter(ow::rhi::Device& device,
                                  std::uint32_t capacity = 2048);

    [[nodiscard]] bool sort(std::span<const float> distances,
                            std::span<std::uint32_t> order) override;

    [[nodiscard]] std::uint32_t capacity() const noexcept { return sorter_.capacity(); }

private:
    DepthSorter sorter_;
    std::vector<std::uint32_t> sorted_;
};

} // namespace gpu_sort
