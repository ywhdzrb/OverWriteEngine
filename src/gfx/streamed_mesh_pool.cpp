// 流式网格缓冲池实现。

#include "ow/gfx/streamed_mesh_pool.hpp"

#include <cstddef>
#include <format>
#include <vector>
#include <stdexcept>

namespace ow::gfx {

struct StreamedMeshPool::Lease {
    StreamedMeshPool* pool_ = nullptr;
    Class* entry_class_ = nullptr;
    std::size_t entry_index_ = 0;

    ~Lease() {
        if (pool_ != nullptr) {
            pool_->release(entry_class_, entry_index_);
        }
    }
};

StreamedMeshPool::StreamedMeshPool(rhi::Device& device, Config config)
    : device_(device),
      vertex_classes_(makeClasses(rhi::BufferUsage::Vertex, config.vertex_class_bytes_)),
      index_classes_(makeClasses(rhi::BufferUsage::Index, config.index_class_bytes_)) {
    // 预热：完整触碰每个容量类（把 device-local 首次访问/页表成本移到启动），
    // 再预热异步暂存环，避免分块上传帧承担一次性尖峰。
    const auto touch_class = [this](Class& entry_class) {
        for (Entry& entry : entry_class.entries_) {
            std::vector<std::byte> zeros(entry_class.bytes_, std::byte{0});
            device_.uploadBufferRange(*entry.buffer_, zeros, 0);
        }
    };
    for (Class& entry_class : vertex_classes_) {
        touch_class(entry_class);
    }
    for (Class& entry_class : index_classes_) {
        touch_class(entry_class);
    }
    if (!vertex_classes_.empty() && !vertex_classes_[0].entries_.empty()) {
        const std::uint32_t zero = 0U;
        (void)device_.uploadBufferRangeAsync(*vertex_classes_[0].entries_[0].buffer_,
                                             std::as_bytes(std::span(&zero, 1)), 0);
        device_.waitUploads();
    }
}

StreamedMeshPool::~StreamedMeshPool() = default;

std::vector<StreamedMeshPool::Class> StreamedMeshPool::makeClasses(
    rhi::BufferUsage usage, const std::vector<std::uint32_t>& bytes) {
    std::vector<Class> classes;
    classes.reserve(bytes.size());
    for (const std::uint32_t size : bytes) {
        if (size == 0) {
            throw std::invalid_argument("流式缓冲类大小必须为正");
        }
        Class entry_class;
        entry_class.bytes_ = size;
        rhi::BufferDesc desc{};
        desc.usage_ = usage;
        desc.size_ = size;  // 未初始化的 device-local 缓冲
        desc.dynamic_ = false;
        entry_class.entries_.push_back({device_.createBuffer(desc), false});
        classes.push_back(std::move(entry_class));
    }
    return classes;
}

std::shared_ptr<rhi::Buffer> StreamedMeshPool::acquire(rhi::BufferUsage usage,
                                                       std::uint32_t bytes) {
    // 释放前等待在途上传完成，避免缓冲仍被命令缓冲引用时被回收
    device_.waitUploads();
    std::vector<Class>& classes =
        usage == rhi::BufferUsage::Index ? index_classes_ : vertex_classes_;
    for (Class& entry_class : classes) {
        if (entry_class.bytes_ < bytes) {
            continue;
        }
        for (std::size_t entry_index = 0; entry_index < entry_class.entries_.size();
             ++entry_index) {
            Entry& entry = entry_class.entries_[entry_index];
            if (entry.in_use_) {
                continue;
            }
            entry.in_use_ = true;
            auto lease = std::make_shared<Lease>();
            lease->pool_ = this;
            lease->entry_class_ = &entry_class;
            lease->entry_index_ = entry_index;
            // aliasing：控制块持有 Lease，归还时由 Lease 析构标记空闲
            return std::shared_ptr<rhi::Buffer>(lease, entry.buffer_.get());
        }
    }
    throw std::runtime_error(std::format("流式缓冲池容量耗尽：请求 {} 字节", bytes));
}

} // namespace ow::gfx
