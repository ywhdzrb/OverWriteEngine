// 网格实现：RHI 缓冲上传与内置几何数据。

#include "ow/gfx/mesh.hpp"

#include <memory>
#include <stdexcept>
#include <vector>

#include "ow/log.hpp"

namespace ow::gfx {

Mesh::Mesh(rhi::Device& device, std::span<const Vertex> vertices,
           std::span<const std::uint32_t> indices, bool dynamic) {
    if (vertices.empty() || indices.empty()) {
        throw std::runtime_error("网格数据不能为空");
    }

    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(vertices);
    vertex_desc.dynamic_ = dynamic;
    vertex_buffer_ = device.createBuffer(vertex_desc);

    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.data_ = std::as_bytes(indices);
    index_buffer_ = device.createBuffer(index_desc);

    index_count_ = static_cast<std::uint32_t>(indices.size());
    vertex_count_ = static_cast<std::uint32_t>(vertices.size());
    vertex_capacity_ = vertex_count_;
    index_capacity_ = index_count_;
    dynamic_ = dynamic;
    OW_LOG_INFO("网格已上传：{} 顶点，{} 索引{}", vertices.size(), indices.size(),
                dynamic ? "（动态）" : "");
}

Mesh::~Mesh() = default;

std::shared_ptr<Mesh> Mesh::createTriangle(rhi::Device& device) {
    const Vertex vertices[] = {
        {{0.0f, -0.5f, 0.0f}, {1.0f, 0.2f, 0.2f}},
        {{0.5f, 0.5f, 0.0f}, {0.2f, 1.0f, 0.2f}},
        {{-0.5f, 0.5f, 0.0f}, {0.2f, 0.2f, 1.0f}},
    };
    const std::uint32_t indices[] = {0, 1, 2};
    return std::make_shared<Mesh>(device, vertices, indices);
}

std::shared_ptr<Mesh> Mesh::createCube(rhi::Device& device) {
    constexpr float half = 0.5f;
    // 每面 4 顶点，按"从面外侧看逆时针"排列；每面一色
    const Vertex vertices[] = {
        // +Z 面（红）
        {{-half, -half, half}, {1.0f, 0.3f, 0.3f}},
        {{half, -half, half}, {1.0f, 0.3f, 0.3f}},
        {{half, half, half}, {1.0f, 0.3f, 0.3f}},
        {{-half, half, half}, {1.0f, 0.3f, 0.3f}},
        // -Z 面（绿）
        {{half, -half, -half}, {0.3f, 1.0f, 0.3f}},
        {{-half, -half, -half}, {0.3f, 1.0f, 0.3f}},
        {{-half, half, -half}, {0.3f, 1.0f, 0.3f}},
        {{half, half, -half}, {0.3f, 1.0f, 0.3f}},
        // +X 面（蓝）
        {{half, -half, half}, {0.3f, 0.3f, 1.0f}},
        {{half, -half, -half}, {0.3f, 0.3f, 1.0f}},
        {{half, half, -half}, {0.3f, 0.3f, 1.0f}},
        {{half, half, half}, {0.3f, 0.3f, 1.0f}},
        // -X 面（黄）
        {{-half, -half, -half}, {1.0f, 1.0f, 0.3f}},
        {{-half, -half, half}, {1.0f, 1.0f, 0.3f}},
        {{-half, half, half}, {1.0f, 1.0f, 0.3f}},
        {{-half, half, -half}, {1.0f, 1.0f, 0.3f}},
        // +Y 面（青）
        {{-half, half, half}, {0.3f, 1.0f, 1.0f}},
        {{half, half, half}, {0.3f, 1.0f, 1.0f}},
        {{half, half, -half}, {0.3f, 1.0f, 1.0f}},
        {{-half, half, -half}, {0.3f, 1.0f, 1.0f}},
        // -Y 面（品红）
        {{-half, -half, -half}, {1.0f, 0.3f, 1.0f}},
        {{half, -half, -half}, {1.0f, 0.3f, 1.0f}},
        {{half, -half, half}, {1.0f, 0.3f, 1.0f}},
        {{-half, -half, half}, {1.0f, 0.3f, 1.0f}},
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

            const std::uint32_t base = static_cast<std::uint32_t>(vertices.size());
            // 从 +Y 上方俯视，绕序与立方体 +Y 面一致：左+z → 右+z → 右-z → 左-z
            vertices.push_back({{x0, 0.0f, z1}, color});
            vertices.push_back({{x1, 0.0f, z1}, color});
            vertices.push_back({{x1, 0.0f, z0}, color});
            vertices.push_back({{x0, 0.0f, z0}, color});
            indices.insert(indices.end(),
                           {base, base + 1, base + 2, base, base + 2, base + 3});
        }
    }
    return std::make_shared<Mesh>(device, vertices, indices);
}

rhi::Buffer& Mesh::vertexBuffer() noexcept {
    return *vertex_buffer_;
}

rhi::Buffer& Mesh::indexBuffer() noexcept {
    return *index_buffer_;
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
}

} // namespace ow::gfx
