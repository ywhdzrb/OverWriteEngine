// 静态网格批处理实现。

#include "ow/gfx/mesh_batcher.hpp"

#include <cstdint>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

namespace ow::gfx {

void MeshBatcher::add(const MeshData& mesh, const glm::mat4& transform) {
    if (mesh.vertices_.empty() || mesh.indices_.empty()) {
        return;
    }
    const std::uint32_t base = static_cast<std::uint32_t>(merged_.vertices_.size());
    const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(transform)));

    merged_.vertices_.reserve(merged_.vertices_.size() + mesh.vertices_.size());
    for (const Vertex& source : mesh.vertices_) {
        Vertex vertex;
        vertex.position_ = glm::vec3(transform * glm::vec4(source.position_, 1.0f));
        const glm::vec3 normal = normal_matrix * source.normal_;
        const float length = glm::length(normal);
        vertex.normal_ = length > 1e-6f ? normal / length : glm::vec3{0.0f, 1.0f, 0.0f};
        vertex.uv_ = source.uv_;
        vertex.color_ = source.color_;
        merged_.vertices_.push_back(vertex);
    }

    merged_.indices_.reserve(merged_.indices_.size() + mesh.indices_.size());
    for (const std::uint32_t index : mesh.indices_) {
        merged_.indices_.push_back(base + index);
    }
    ++instance_count_;
}

MeshData MeshBatcher::take() {
    MeshData result = std::move(merged_);
    merged_ = {};
    instance_count_ = 0;
    return result;
}

void MeshBatcher::clear() {
    merged_ = {};
    instance_count_ = 0;
}

} // namespace ow::gfx
