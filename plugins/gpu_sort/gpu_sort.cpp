// GPU 深度排序插件实现。

#include "gpu_sort.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <stdexcept>

#include <glm/glm.hpp>

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>

namespace gpu_sort {
namespace {

std::vector<std::byte> readBinary(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("读取着色器失败：" + path);
    }
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    std::vector<std::byte> result(bytes.size());
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
}

// IEEE-754 浮点转为可无符号比较的键（负号位反转）
std::uint32_t sortableKey(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x80000000U) != 0U ? ~bits : (bits | 0x80000000U);
}

} // namespace

DepthSorter::DepthSorter(ow::rhi::Device& device, std::uint32_t capacity)
    : device_(&device) {
    capacity_ = 1;
    while (capacity_ < std::min(capacity, 2048U)) {
        capacity_ <<= 1U;
    }
    capacity_ = std::min(capacity_, 2048U);

    ow::rhi::BufferDesc buffer_desc{};
    buffer_desc.usage_ = ow::rhi::BufferUsage::Storage;
    buffer_desc.dynamic_ = true;
    buffer_desc.size_ = capacity_ * static_cast<std::uint32_t>(sizeof(glm::uvec2));
    std::vector<std::byte> initial(buffer_desc.size_, std::byte{0});
    buffer_desc.data_ = initial;
    buffer_ = device.createBuffer(buffer_desc);

    const std::vector<std::byte> shader =
        readBinary(std::format("{}/gpu_sort.comp.spv", OW_SHADER_DIR));
    ow::rhi::ComputePipelineDesc pipeline_desc{};
    pipeline_desc.computeShader_ = shader;
    pipeline_desc.storage_buffer_count_ = 1;
    pipeline_desc.max_descriptor_sets_ = 1;
    pipeline_desc.pushConstantSize_ = 8;
    pipeline_ = device.createComputePipeline(pipeline_desc);
}

DepthSorter::~DepthSorter() = default;

bool DepthSorter::record(ow::rhi::CommandList& commands, std::span<const float> depths,
                         bool descending) {
    if (depths.empty() || depths.size() > capacity_) {
        return false;
    }
    const std::uint32_t padded = [&] {
        std::uint32_t size = 1;
        while (size < depths.size()) {
            size <<= 1U;
        }
        return size;
    }();
    std::vector<glm::uvec2> keys(padded, glm::uvec2{0U, 0xFFFFFFFFU});
    for (std::size_t index = 0; index < depths.size(); ++index) {
        keys[index] = glm::uvec2{sortableKey(depths[index]), static_cast<std::uint32_t>(index)};
    }
    // 降序时补零放在最小键，升序时放在最大键
    const std::uint32_t padding_key = descending ? 0U : 0xFFFFFFFFU;
    for (std::size_t index = depths.size(); index < padded; ++index) {
        keys[index].x = padding_key;
    }
    buffer_->update(std::as_bytes(std::span(keys)));

    struct PushConstants {
        std::uint32_t count_;
        std::uint32_t descending_;
    } push{padded, descending ? 1U : 0U};

    commands.bindComputePipeline(*pipeline_);
    commands.bindComputeStorageBuffer(*buffer_, 0);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    commands.dispatch(1, 1, 1);
    commands.computeBarrier();
    last_count_ = static_cast<std::uint32_t>(depths.size());
    return true;
}

bool DepthSorter::sort(std::span<const float> depths, bool descending,
                       std::vector<std::uint32_t>& out_indices) {
    if (depths.empty() || depths.size() > capacity_) {
        return false;
    }
    bool recorded = false;
    // 独立提交（不获取交换链图像、不呈现），返回时 GPU 已完成，可立即读回
    device_->submitCompute([&](ow::rhi::CommandList& commands) {
        recorded = record(commands, depths, descending);
    });
    return recorded && readback(*device_, out_indices);
}

bool DepthSorter::readback(ow::rhi::Device& device, std::vector<std::uint32_t>& out_indices) const {
    (void)device;
    if (last_count_ == 0) {
        return false;
    }
    std::vector<glm::uvec2> keys(capacity_);
    buffer_->readRange(std::as_writable_bytes(std::span(keys)), 0);
    out_indices.clear();
    out_indices.reserve(last_count_);
    for (std::uint32_t index = 0; index < capacity_ && out_indices.size() < last_count_; ++index) {
        if (keys[index].y < last_count_) {
            out_indices.push_back(keys[index].y);
        }
    }
    return out_indices.size() == last_count_;
}

std::uint32_t DepthSorter::capacity() const noexcept {
    return capacity_;
}

std::uint32_t DepthSorter::lastCount() const noexcept {
    return last_count_;
}

GpuTransparentSorter::GpuTransparentSorter(ow::rhi::Device& device,
                                           std::uint32_t capacity)
    : sorter_(device, capacity) {}

bool GpuTransparentSorter::sort(std::span<const float> distances,
                                std::span<std::uint32_t> order) {
    if (distances.size() != order.size() || distances.size() > sorter_.capacity()) {
        return false;
    }
    if (!sorter_.sort(distances, /*descending=*/true, sorted_) ||
        sorted_.size() != order.size()) {
        return false;
    }
    std::copy(sorted_.begin(), sorted_.end(), order.begin());
    return true;
}

} // namespace gpu_sort

namespace {

struct GpuSortModule final : ow::plugin::Module {};

} // namespace

OW_PLUGIN(gpu_sort, GpuSortModule);
