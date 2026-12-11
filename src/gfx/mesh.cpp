// 网格实现：RHI 缓冲上传与内置几何数据。
// 模型文件加载（OBJ/glTF/GLB/FBX）委托给 mesh_loader（纯 CPU 解析）。

#include "ow/gfx/mesh.hpp"

#include "ow/gfx/streamed_mesh_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "ow/gfx/mesh_loader.hpp"

#include "morph_weights.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
Mesh::Mesh(rhi::Device& device, std::span<const Vertex> vertices,
           std::span<const std::uint32_t> indices, bool dynamic)
    : Mesh(device, vertices, indices, std::span<const MorphTarget>{}, dynamic) {}

Mesh::Mesh(rhi::Device& device, std::span<const Vertex> vertices,
           std::span<const std::uint32_t> indices,
           std::span<const MorphTarget> morph_targets, bool dynamic) {
    if (vertices.empty() || indices.empty()) {
        throw std::runtime_error("网格数据不能为空");
    }
    for (const MorphTarget& target : morph_targets) {
        if (target.position_deltas_.size() != vertices.size() ||
            (!target.normal_deltas_.empty() &&
             target.normal_deltas_.size() != vertices.size())) {
            throw std::runtime_error("形态键增量数量与顶点数不一致");
        }
    }
    const bool morph_dynamic = !morph_targets.empty();
    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(vertices);
    vertex_desc.dynamic_ = dynamic || morph_dynamic;
    vertex_buffer_ = device.createBuffer(vertex_desc);

    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.data_ = std::as_bytes(indices);
    index_desc.dynamic_ = dynamic;  // 动态几何的索引数每帧可变（等值面提取）
    index_buffer_ = device.createBuffer(index_desc);

    index_count_ = static_cast<std::uint32_t>(indices.size());
    vertex_count_ = static_cast<std::uint32_t>(vertices.size());
    vertex_capacity_ = vertex_count_;
    index_capacity_ = index_count_;
    dynamic_ = dynamic || morph_dynamic;
    // CPU 副本：SDF/导航等 CPU 处理需要与 GPU 一致的几何
    cpu_vertices_.assign(vertices.begin(), vertices.end());
    cpu_indices_.assign(indices.begin(), indices.end());
    if (morph_dynamic) {
        base_vertices_ = cpu_vertices_;
        morph_targets_.assign(morph_targets.begin(), morph_targets.end());
        morph_weights_.assign(morph_targets_.size(), 0.0f);
        detail::buildMorphChannels(morph_targets_, morph_channels_);
    }
    ++revision_;
    recomputeBounds(vertices);
    OW_LOG_INFO("网格已上传：{} 顶点，{} 索引{}{}", vertices.size(), indices.size(),
                dynamic ? "（动态）" : "",
                morph_dynamic ? "（形态键）" : "");
}

Mesh::~Mesh() = default;

const glm::vec3& Mesh::boundsCenter() const noexcept {
    return bounds_center_;
}

float Mesh::boundsRadius() const noexcept {
    return bounds_radius_;
}

void Mesh::recomputeBounds(std::span<const Vertex> vertices) noexcept {
    if (vertices.empty()) {
        bounds_center_ = glm::vec3(0.0f);
        bounds_radius_ = 0.0f;
        return;
    }
    glm::vec3 min(std::numeric_limits<float>::max());
    glm::vec3 max(std::numeric_limits<float>::lowest());
    for (const Vertex& vertex : vertices) {
        min = glm::min(min, vertex.position_);
        max = glm::max(max, vertex.position_);
    }
    bounds_center_ = (min + max) * 0.5f;
    float radius = 0.0f;
    for (const Vertex& vertex : vertices) {
        radius = std::max(radius, glm::length(vertex.position_ - bounds_center_));
    }
    bounds_radius_ = radius;
}

std::shared_ptr<Mesh> Mesh::createTriangle(rhi::Device& device) {
    const Vertex vertices[] = {
        {{0.0f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.5f, 1.0f}, {1.0f, 0.2f, 0.2f}},
        {{0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {0.2f, 1.0f, 0.2f}},
        {{-0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {0.2f, 0.2f, 1.0f}},
    };
    const std::uint32_t indices[] = {0, 1, 2};
    return std::make_shared<Mesh>(device, vertices, indices);
}

std::shared_ptr<Mesh> Mesh::createCube(rhi::Device& device) {
    constexpr float half = 0.5f;
    // 每面 4 顶点，按"从面外侧看逆时针"排列；顶点色白色，材质与光照负责观感
    const glm::vec3 white{1.0f};
    const Vertex vertices[] = {
        // +Z
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, white},
        // -Z
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, white},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, white},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, white},
        // +X
        {{half, -half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{half, half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        // -X
        {{-half, -half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{-half, half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        // +Y
        {{-half, half, half}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, white},
        // -Y
        {{-half, -half, -half}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, -half, half}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}, white},
    };
    const std::uint32_t indices[] = {
        0,  1,  2,  0,  2,  3,    // +Z
        4,  5,  6,  4,  6,  7,    // -Z
        8,  9,  10, 8,  10, 11,   // +X
        12, 13, 14, 12, 14, 15,   // -X
        16, 17, 18, 16, 18, 19,   // +Y
        20, 21, 22, 20, 22, 23,   // -Y
    };
    return std::make_shared<Mesh>(device, vertices, indices);
}

std::shared_ptr<Mesh> Mesh::createCheckerboard(rhi::Device& device, float size, int cells) {
    if (cells < 1) {
        throw std::runtime_error("棋盘格 cells 必须大于 0");
    }
    const float half = size * 0.5f;
    const float step = size / static_cast<float>(cells);

    // 每格独立 4 顶点（相邻格异色，不能共享角点）
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve(static_cast<std::size_t>(cells) * static_cast<std::size_t>(cells) * 4U);
    indices.reserve(static_cast<std::size_t>(cells) * static_cast<std::size_t>(cells) * 6U);

    for (int z = 0; z < cells; ++z) {
        for (int x = 0; x < cells; ++x) {
            const bool even = ((x + z) % 2) == 0;
            const glm::vec3 color = even ? glm::vec3{0.22f, 0.24f, 0.30f}
                                         : glm::vec3{0.30f, 0.32f, 0.40f};
            const float x0 = -half + static_cast<float>(x) * step;
            const float x1 = x0 + step;
            const float z0 = -half + static_cast<float>(z) * step;
            const float z1 = z0 + step;
            // UV 覆盖整块地面：cell 坐标归一化，纹理按 tiles 平铺由调用方决定
            const float u0 = static_cast<float>(x) / static_cast<float>(cells);
            const float u1 = static_cast<float>(x + 1) / static_cast<float>(cells);
            const float v0 = static_cast<float>(z) / static_cast<float>(cells);
            const float v1 = static_cast<float>(z + 1) / static_cast<float>(cells);
            const glm::vec3 normal{0.0f, 1.0f, 0.0f};

            const std::uint32_t base = static_cast<std::uint32_t>(vertices.size());
            // 从 +Y 上方俯视，绕序与立方体 +Y 面一致：左+z → 右+z → 右-z → 左-z
            vertices.push_back({{x0, 0.0f, z1}, normal, {u0, v1}, color});
            vertices.push_back({{x1, 0.0f, z1}, normal, {u1, v1}, color});
            vertices.push_back({{x1, 0.0f, z0}, normal, {u1, v0}, color});
            vertices.push_back({{x0, 0.0f, z0}, normal, {u0, v0}, color});
            indices.insert(indices.end(),
                           {base, base + 1, base + 2, base, base + 2, base + 3});
        }
    }
    return std::make_shared<Mesh>(device, vertices, indices);
}

std::shared_ptr<Mesh> Mesh::createPlane(rhi::Device& device, float size) {
    const float half = size * 0.5f;
    const glm::vec3 normal{0.0f, 1.0f, 0.0f};
    const glm::vec3 white{1.0f};
    // 从 +Y 上方俯视逆时针（与立方体 +Y 面相同的绕序约定）
    const Vertex vertices[] = {
        {{-half, 0.0f, half}, normal, {0.0f, 1.0f}, white},
        {{half, 0.0f, half}, normal, {1.0f, 1.0f}, white},
        {{half, 0.0f, -half}, normal, {1.0f, 0.0f}, white},
        {{-half, 0.0f, -half}, normal, {0.0f, 0.0f}, white},
    };
    const std::uint32_t indices[] = {0, 1, 2, 0, 2, 3};
    return std::make_shared<Mesh>(device, vertices, indices);
}

std::shared_ptr<Mesh> Mesh::createSphere(rhi::Device& device, float radius,
                                         std::uint32_t segments, std::uint32_t rings) {
    if (segments < 3 || rings < 2) {
        throw std::runtime_error("球体细分不足：segments >= 3，rings >= 2");
    }
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve(static_cast<std::size_t>(rings + 1) * (segments + 1));

    constexpr float pi = 3.14159265358979323846f;
    for (std::uint32_t ring = 0; ring <= rings; ++ring) {
        const float theta = pi * static_cast<float>(ring) / static_cast<float>(rings);
        const float sin_theta = std::sin(theta);
        const float cos_theta = std::cos(theta);
        for (std::uint32_t segment = 0; segment <= segments; ++segment) {
            const float phi = 2.0f * pi * static_cast<float>(segment) /
                              static_cast<float>(segments);
            const glm::vec3 normal{sin_theta * std::cos(phi), cos_theta,
                                   sin_theta * std::sin(phi)};
            Vertex vertex;
            vertex.position_ = normal * radius;
            vertex.normal_ = normal;
            vertex.uv_ = {static_cast<float>(segment) / static_cast<float>(segments),
                          1.0f - static_cast<float>(ring) / static_cast<float>(rings)};
            vertices.push_back(vertex);
        }
    }

    // 从球外看逆时针：a(i,j) → b(i,j+1) → c(i+1,j+1) → d(i+1,j)
    const std::uint32_t stride = segments + 1;
    for (std::uint32_t ring = 0; ring < rings; ++ring) {
        for (std::uint32_t segment = 0; segment < segments; ++segment) {
            const std::uint32_t a = ring * stride + segment;
            const std::uint32_t b = a + 1;
            const std::uint32_t d = a + stride;
            const std::uint32_t c = d + 1;
            indices.insert(indices.end(), {a, b, c, a, c, d});
        }
    }
    return std::make_shared<Mesh>(device, vertices, indices);
}

std::shared_ptr<Mesh> Mesh::loadObj(rhi::Device& device, std::string_view path) {
    MeshData data = loadObjData(path);
    return std::make_shared<Mesh>(device, data.vertices_, data.indices_);
}

std::shared_ptr<Mesh> Mesh::load(rhi::Device& device, std::string_view path) {
    MeshData data = loadMeshData(path);
    return std::make_shared<Mesh>(device, data.vertices_, data.indices_, data.morphs_);
}

rhi::Buffer& Mesh::vertexBuffer() noexcept {
    return pooled_vertex_buffer_ != nullptr ? *pooled_vertex_buffer_ : *vertex_buffer_;
}

rhi::Buffer& Mesh::indexBuffer() noexcept {
    return pooled_index_buffer_ != nullptr ? *pooled_index_buffer_ : *index_buffer_;
}

std::uint32_t Mesh::indexCount() const noexcept {
    return index_count_;
}

std::shared_ptr<Mesh> Mesh::createDynamic(rhi::Device& device,
                                          std::span<const Vertex> vertices,
                                          std::span<const std::uint32_t> indices) {
    return std::make_shared<Mesh>(device, vertices, indices, /*dynamic=*/true);
}

void Mesh::updateVertices(std::span<const Vertex> vertices) {
    if (!dynamic_) {
        throw std::runtime_error("非动态网格不支持更新顶点");
    }
    if (vertices.size() != vertex_count_) {
        throw std::runtime_error("更新顶点数必须与创建时一致");
    }
    vertex_buffer_->update(std::as_bytes(vertices));
    std::copy(vertices.begin(), vertices.end(), cpu_vertices_.begin());
    ++revision_;
    recomputeBounds(vertices);
}

void Mesh::setMorphWeights(std::span<const float> weights) {
    if (morph_targets_.empty()) {
        throw std::runtime_error("网格没有形态键");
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

void Mesh::setMorphChannelWeights(std::span<const float> weights) {
    if (morph_targets_.empty()) {
        throw std::runtime_error("网格没有形态键");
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

void Mesh::applyMorphWeights() {
    std::vector<Vertex> deformed = base_vertices_;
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
    for (Vertex& vertex : deformed) {
        if (glm::length(vertex.normal_) > 1e-6f) {
            vertex.normal_ = glm::normalize(vertex.normal_);
        }
    }
    updateVertices(deformed);
}

std::shared_ptr<Mesh> Mesh::createDynamicGeometry(rhi::Device& device,
                                                  std::uint32_t max_vertex_count,
                                                  std::uint32_t max_index_count) {
    // 零填充的容量缓冲（内容随后由 updateGeometry 写入）
    std::vector<Vertex> vertices(max_vertex_count);
    std::vector<std::uint32_t> indices(max_index_count, 0);
    auto mesh = std::make_shared<Mesh>(device, vertices, indices, /*dynamic=*/true);
    mesh->index_count_ = 0;  // 初始无有效索引
    return mesh;
}

Mesh::Mesh(rhi::Device& device, std::uint32_t max_vertex_count,
           std::uint32_t max_index_count, StreamedTag) {
    if (max_vertex_count == 0 || max_index_count == 0) {
        throw std::runtime_error("流式网格容量不能为零");
    }
    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.size_ = max_vertex_count * static_cast<std::uint32_t>(sizeof(Vertex));
    vertex_desc.dynamic_ = true;
    vertex_buffer_ = device.createBuffer(vertex_desc);
    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.size_ = max_index_count * static_cast<std::uint32_t>(sizeof(std::uint32_t));
    index_desc.dynamic_ = true;
    index_buffer_ = device.createBuffer(index_desc);
    vertex_capacity_ = max_vertex_count;
    index_capacity_ = max_index_count;
    dynamic_ = true;
    cpu_vertices_.resize(max_vertex_count);
    cpu_indices_.resize(max_index_count);
}

Mesh::Mesh(rhi::Device& device, std::shared_ptr<rhi::Buffer> vertex_buffer,
           std::shared_ptr<rhi::Buffer> index_buffer, PooledTag)
    : pooled_vertex_buffer_(std::move(vertex_buffer)),
      pooled_index_buffer_(std::move(index_buffer)), stream_device_(&device) {
    vertex_capacity_ = pooled_vertex_buffer_->size() / static_cast<std::uint32_t>(sizeof(Vertex));
    index_capacity_ = pooled_index_buffer_->size() / static_cast<std::uint32_t>(sizeof(std::uint32_t));
    dynamic_ = true;
    cpu_vertices_.resize(vertex_capacity_);
    cpu_indices_.resize(index_capacity_);
}

std::shared_ptr<Mesh> Mesh::createStreamed(rhi::Device& device, StreamedMeshPool& pool,
                                           std::uint32_t max_vertex_count,
                                           std::uint32_t max_index_count) {
    auto vertex = pool.acquire(rhi::BufferUsage::Vertex,
                               max_vertex_count * static_cast<std::uint32_t>(sizeof(Vertex)));
    auto index = pool.acquire(rhi::BufferUsage::Index,
                              max_index_count * static_cast<std::uint32_t>(sizeof(std::uint32_t)));
    return std::shared_ptr<Mesh>(
        new Mesh(device, std::move(vertex), std::move(index), PooledTag{}));
}

std::shared_ptr<Mesh> Mesh::createStreamed(rhi::Device& device, std::uint32_t max_vertex_count,
                                           std::uint32_t max_index_count) {
    return std::shared_ptr<Mesh>(new Mesh(device, max_vertex_count, max_index_count,
                                          StreamedTag{}));
}

bool Mesh::uploadVertexRange(std::uint32_t offset, std::span<const Vertex> vertices) {
    if (!dynamic_ || offset + vertices.size() > vertex_capacity_) {
        throw std::runtime_error("流式顶点上传越界或非动态网格");
    }
    if (pooled_vertex_buffer_ != nullptr) {
        if (!stream_device_->uploadBufferRangeAsync(
                *pooled_vertex_buffer_, std::as_bytes(vertices),
                offset * static_cast<std::uint32_t>(sizeof(Vertex)))) {
            return false;
        }
    } else {
        vertex_buffer_->updateRange(std::as_bytes(vertices),
                                    offset * static_cast<std::uint32_t>(sizeof(Vertex)));
    }
    std::copy(vertices.begin(), vertices.end(), cpu_vertices_.begin() + offset);
    ++revision_;
    return true;
}

bool Mesh::uploadIndexRange(std::uint32_t offset, std::span<const std::uint32_t> indices) {
    if (!dynamic_ || offset + indices.size() > index_capacity_) {
        throw std::runtime_error("流式索引上传越界或非动态网格");
    }
    if (pooled_index_buffer_ != nullptr) {
        if (!stream_device_->uploadBufferRangeAsync(
                *pooled_index_buffer_, std::as_bytes(indices),
                offset * static_cast<std::uint32_t>(sizeof(std::uint32_t)))) {
            return false;
        }
    } else {
        index_buffer_->updateRange(std::as_bytes(indices),
                                   offset * static_cast<std::uint32_t>(sizeof(std::uint32_t)));
    }
    std::copy(indices.begin(), indices.end(), cpu_indices_.begin() + offset);
    ++revision_;
    return true;
}

void Mesh::finalizeStreamed(std::uint32_t vertex_count, std::uint32_t index_count) {
    if (vertex_count > vertex_capacity_ || index_count > index_capacity_) {
        throw std::runtime_error("流式网格 finalize 超出容量");
    }
    vertex_count_ = vertex_count;
    index_count_ = index_count;
    ++revision_;
    // 包围盒只统计被索引引用的顶点：未引用顶点不参与绘制，
    // 也避免大网格 finalize 时对全部顶点做 O(N) 扫描。
    glm::vec3 min_position(std::numeric_limits<float>::max());
    glm::vec3 max_position(-std::numeric_limits<float>::max());
    for (std::uint32_t i = 0; i < index_count_; ++i) {
        const std::uint32_t index = cpu_indices_[i];
        if (index >= vertex_count_) {
            continue;
        }
        const glm::vec3& position = cpu_vertices_[index].position_;
        min_position = glm::min(min_position, position);
        max_position = glm::max(max_position, position);
    }
    if (index_count_ == 0 || min_position.x > max_position.x) {
        bounds_center_ = glm::vec3(0.0f);
        bounds_radius_ = 0.0f;
    } else {
        bounds_center_ = (min_position + max_position) * 0.5f;
        bounds_radius_ = glm::length(max_position - bounds_center_);
    }
}

void Mesh::updateGeometry(std::span<const Vertex> vertices,
                          std::span<const std::uint32_t> indices) {
    if (!dynamic_) {
        throw std::runtime_error("非动态网格不支持更新几何");
    }
    if (vertices.size() > vertex_capacity_ || indices.size() > index_capacity_) {
        throw std::runtime_error("动态几何更新超出创建容量");
    }
    vertex_buffer_->update(std::as_bytes(vertices));
    index_buffer_->update(std::as_bytes(indices));
    vertex_count_ = static_cast<std::uint32_t>(vertices.size());
    index_count_ = static_cast<std::uint32_t>(indices.size());
    cpu_vertices_.assign(vertices.begin(), vertices.end());
    cpu_indices_.assign(indices.begin(), indices.end());
    ++revision_;
    recomputeBounds(vertices);
}

} // namespace ow::gfx
