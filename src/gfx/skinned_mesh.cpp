// 蒙皮网格 GPU 资源实现：顶点/索引缓冲上传与包围球计算。

#include "ow/gfx/skinned_mesh.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <limits>
#include <stdexcept>
#include <string>

#include "morph_weights.hpp"

#include "ow/log.hpp"

namespace ow::gfx {

SkinnedMesh::SkinnedMesh(rhi::Device& device, std::span<const SkinnedVertex> vertices,
                         std::span<const std::uint32_t> indices)
    : SkinnedMesh(device, vertices, indices, std::span<const MorphTarget>{}) {}

SkinnedMesh::SkinnedMesh(rhi::Device& device, std::span<const SkinnedVertex> vertices,
                         std::span<const std::uint32_t> indices,
                         std::span<const MorphTarget> morphs) {
    if (vertices.empty() || indices.empty()) {
        throw std::runtime_error("蒙皮网格数据不能为空");
    }
    for (const MorphTarget& target : morphs) {
        if (target.position_deltas_.size() != vertices.size() ||
            (!target.normal_deltas_.empty() &&
             target.normal_deltas_.size() != vertices.size())) {
            throw std::runtime_error("蒙皮形态键增量数量与顶点数不一致");
        }
    }
    base_vertices_.assign(vertices.begin(), vertices.end());
    morph_targets_.assign(morphs.begin(), morphs.end());
    morph_weights_.assign(morph_targets_.size(), 0.0f);
    detail::buildMorphChannels(morph_targets_, morph_channels_);
    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(vertices);
    vertex_desc.dynamic_ = !morph_targets_.empty();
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
    OW_LOG_INFO("蒙皮网格已上传：{} 顶点，{} 索引{}", vertices.size(), indices.size(),
                morph_targets_.empty() ? "" : "（形态键）");
}

SkinnedMesh::~SkinnedMesh() = default;

std::shared_ptr<SkinnedMesh> SkinnedMesh::create(rhi::Device& device, const SkinnedPart& part) {
    return std::make_shared<SkinnedMesh>(device, part.vertices_, part.indices_, part.morphs_);
}

void SkinnedMesh::setMorphWeights(std::span<const float> weights) {
    if (morph_targets_.empty()) {
        throw std::runtime_error("蒙皮网格没有形态键");
    }
    if (weights.size() > morph_targets_.size()) {
        throw std::runtime_error("形态键权重数量超过目标数");
    }
    for (float weight : weights) {
        if (!std::isfinite(weight)) {
            throw std::runtime_error("形态键权重必须是有限值");
        }
    }
    morph_weights_.assign(morph_targets_.size(), 0.0f);
    std::copy(weights.begin(), weights.end(), morph_weights_.begin());
    applyMorphWeights();
}

void SkinnedMesh::setMorphChannelWeights(std::span<const float> weights) {
    if (morph_targets_.empty()) {
        throw std::runtime_error("蒙皮网格没有形态键");
    }
    if (weights.size() > morph_channels_.size()) {
        throw std::runtime_error("形态键通道权重数量超过通道数");
    }
    for (float weight : weights) {
        if (!std::isfinite(weight)) {
            throw std::runtime_error("形态键通道权重必须是有限值");
        }
    }
    detail::computeMorphChannelWeights(morph_targets_, morph_channels_, weights,
                                       morph_weights_);
    applyMorphWeights();
}

void SkinnedMesh::applyMorphWeights() {
    std::vector<SkinnedVertex> deformed = base_vertices_;
    for (std::size_t target = 0; target < morph_targets_.size(); ++target) {
        const float weight = morph_weights_[target];
        if (weight == 0.0f) {
            continue;
        }
        const MorphTarget& morph = morph_targets_[target];
        for (std::size_t i = 0; i < deformed.size(); ++i) {
            deformed[i].position_ += morph.position_deltas_[i] * weight;
            if (!morph.normal_deltas_.empty()) {
                deformed[i].normal_ += morph.normal_deltas_[i] * weight;
            }
        }
    }
    for (SkinnedVertex& vertex : deformed) {
        if (glm::length(vertex.normal_) > 1e-6f) {
            vertex.normal_ = glm::normalize(vertex.normal_);
        }
    }
    vertex_buffer_->update(std::as_bytes(std::span<const SkinnedVertex>(deformed)));

    glm::vec3 min(std::numeric_limits<float>::max());
    glm::vec3 max(std::numeric_limits<float>::lowest());
    for (const SkinnedVertex& vertex : deformed) {
        min = glm::min(min, vertex.position_);
        max = glm::max(max, vertex.position_);
    }
    bounds_center_ = (min + max) * 0.5f;
    float radius = 0.0f;
    for (const SkinnedVertex& vertex : deformed) {
        radius = std::max(radius, glm::length(vertex.position_ - bounds_center_));
    }
    bounds_radius_ = radius;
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
