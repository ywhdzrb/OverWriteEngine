// 流式网格缓冲池：预分配 device-local 固定容量缓冲类，按需借出/归还。
// 目的：消除流送分块加载时的大容量缓冲分配尖峰，并支持分帧上传。
// 约束：主线程使用；池必须晚于所有借出的网格销毁；容量耗尽时抛异常。

#pragma once

#include <cstdint>
#include <span>
#include <memory>
#include <vector>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class StreamedMeshPool {
public:
    struct Config {
        // 顶点/索引容量类（字节，升序）；借出时选 ≥ 请求的最小类
        std::vector<std::uint32_t> vertex_class_bytes_{1U << 20, 8U << 20};
        std::vector<std::uint32_t> index_class_bytes_{64U << 10};
    };

    StreamedMeshPool(rhi::Device& device, Config config);
    ~StreamedMeshPool();
    StreamedMeshPool(const StreamedMeshPool&) = delete;
    StreamedMeshPool& operator=(const StreamedMeshPool&) = delete;
    StreamedMeshPool(StreamedMeshPool&&) = delete;
    StreamedMeshPool& operator=(StreamedMeshPool&&) = delete;

    // 借出 ≥ bytes 的最小类缓冲；归还发生在返回的 shared_ptr 析构时
    [[nodiscard]] std::shared_ptr<rhi::Buffer> acquire(rhi::BufferUsage usage,
                                                       std::uint32_t bytes);

private:
    struct Entry {
        std::shared_ptr<rhi::Buffer> buffer_;
        bool in_use_ = false;
    };
    struct Class {
        std::uint32_t bytes_ = 0;
        std::vector<Entry> entries_;
    };
    struct Lease;

    [[nodiscard]] std::vector<Class> makeClasses(rhi::BufferUsage usage,
                                                 const std::vector<std::uint32_t>& bytes);
    void release(Class* entry_class, std::size_t entry_index) noexcept {
        entry_class->entries_[entry_index].in_use_ = false;
    }

    rhi::Device& device_;
    std::vector<Class> vertex_classes_;
    std::vector<Class> index_classes_;
};

} // namespace ow::gfx
