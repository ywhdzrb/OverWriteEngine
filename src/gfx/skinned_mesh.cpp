// 蒙皮网格 GPU 资源实现：顶点/索引缓冲上传与包围球计算。

#include "ow/gfx/skinned_mesh.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

#include "ow/log.hpp"

namespace ow::gfx {

SkinnedMesh::SkinnedMesh(rhi::Device& device, std::span<const SkinnedVertex> vertices,
                         std::span<const std::uint32_t> indices) {
    if (vertices.empty() || indices.empty()) {
        throw std::runtime_error("蒙皮网格数据不能为空");
    }
    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(vertices);
    vertex_buffer_ = device.createBuffer(vertex_desc);

    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.data_ = std::as_bytes(indices);
    index_buffer_ = device.createBuffer(index_desc);

    index_count_ = static_cast<std::uint32_t>(indices.size());

    glm::vec3 min(std::numeric_limits<float>::max());
    glm::vec3 max(std::numeric_limits<float>::lowest());
    for (const SkinnedVertex& vertex : vertices) {
        min = glm::min(min, vertex.position_);
        max = glm::max(max, vertex.position_);
    }
    bounds_center_ = (min + max) * 0.5f;
    float radius = 0.0f;
    for (const SkinnedVertex& vertex : vertices) {
        radius = std::max(radius, glm::length(vertex.position_ - bounds_center_));
    }
    bounds_radius_ = radius;
    OW_LOG_INFO("蒙皮网格已上传：{} 顶点，{} 索引", vertices.size(), indices.size());
}

SkinnedMesh::~SkinnedMesh() = default;

std::shared_ptr<SkinnedMesh> SkinnedMesh::create(rhi::Device& device, const SkinnedPart& part) {
    return std::make_shared<SkinnedMesh>(device, part.vertices_, part.indices_);
}

rhi::Buffer& SkinnedMesh::vertexBuffer() noexcept {
    return *vertex_buffer_;
}

rhi::Buffer& SkinnedMesh::indexBuffer() noexcept {
    return *index_buffer_;
}

std::uint32_t SkinnedMesh::indexCount() const noexcept {
    return index_count_;
}

const glm::vec3& SkinnedMesh::boundsCenter() const noexcept {
    return bounds_center_;
}

float SkinnedMesh::boundsRadius() const noexcept {
    return bounds_radius_;
}

} // namespace ow::gfx
