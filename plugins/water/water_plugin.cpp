// 水体模拟插件：SPH 粒子流体（PBF）+ Surface Nets 等值面渲染。
// 组件：water_plugin::Water（见 water_component.hpp）。
// 物理（每固定子步）：外力 → 预测 → 邻域 → 密度约束（λ 迭代）→ 速度 → XSPH 粘性
//                      → 位置分离 → 地面/边界
// 渲染：从粒子密度场用 Surface Nets 提取连续水面网格（每步重建，容量固定缓冲）。
// 参考：Macklin & Müller, "Position Based Fluids" (2013)；Surface Nets（等值面）

#include "water_component.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <glm/gtc/constants.hpp>

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

namespace water_plugin {
namespace {

constexpr float SUBSTEP = 1.0f / 60.0f;

// ===== SPH 内核 =====
struct KernelConstants {
    float h_ = 0.0f;
    float h2_ = 0.0f;
    float poly6_ = 0.0f;
    float spiky_ = 0.0f;

    explicit KernelConstants(float h)
        : h_(h),
          h2_(h * h),
          poly6_(315.0f / (64.0f * glm::pi<float>() * std::pow(h, 9))),
          spiky_(-45.0f / (glm::pi<float>() * std::pow(h, 6))) {}
};

float kernelPoly6(const KernelConstants& kernel, float r2) {
    if (r2 >= kernel.h2_) {
        return 0.0f;
    }
    const float diff = kernel.h2_ - r2;
    return kernel.poly6_ * diff * diff * diff;
}

float kernelSpikyGradient(const KernelConstants& kernel, float r) {
    if (r >= kernel.h_ || r < 1e-6f) {
        return 0.0f;
    }
    const float diff = kernel.h_ - r;
    return kernel.spiky_ * diff * diff;
}

// ===== 邻域网格 =====
std::uint64_t cellKey(int x, int y, int z) {
    const std::uint64_t ux = static_cast<std::uint64_t>(x + 1024) & 0x1FFFFFULL;
    const std::uint64_t uy = static_cast<std::uint64_t>(y + 1024) & 0x1FFFFFULL;
    const std::uint64_t uz = static_cast<std::uint64_t>(z + 1024) & 0x1FFFFFULL;
    return ux | (uy << 21) | (uz << 42);
}

using NeighborGrid = std::unordered_map<std::uint64_t, std::vector<std::uint32_t>>;

void buildNeighborGrid(const Water& water, NeighborGrid& grid, bool use_predicted) {
    grid.clear();
    const float inverse_cell = 1.0f / water.kernel_radius_;
    for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
        const glm::vec3& p =
            use_predicted ? water.particles_[i].predicted_ : water.particles_[i].position_;
        const int x = static_cast<int>(std::floor(p.x * inverse_cell));
        const int y = static_cast<int>(std::floor(p.y * inverse_cell));
        const int z = static_cast<int>(std::floor(p.z * inverse_cell));
        grid[cellKey(x, y, z)].push_back(i);
    }
}

template <typename F>
void forEachNeighbor(const Water& water, const NeighborGrid& grid, const glm::vec3& position,
                     F&& callback) {
    const float inverse_cell = 1.0f / water.kernel_radius_;
    const int cx = static_cast<int>(std::floor(position.x * inverse_cell));
    const int cy = static_cast<int>(std::floor(position.y * inverse_cell));
    const int cz = static_cast<int>(std::floor(position.z * inverse_cell));
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const auto it = grid.find(cellKey(cx + dx, cy + dy, cz + dz));
                if (it == grid.end()) {
                    continue;
                }
                for (const std::uint32_t index : it->second) {
                    callback(index);
                }
            }
        }
    }
}

// ===== PBF 物理 =====
float particleDensity(const Water& water, const NeighborGrid& grid,
                      const KernelConstants& kernel, std::uint32_t index) {
    const glm::vec3& position = water.particles_[index].predicted_;
    float density = 0.0f;
    forEachNeighbor(water, grid, position, [&](std::uint32_t other) {
        const glm::vec3 offset = position - water.particles_[other].predicted_;
        density += kernelPoly6(kernel, glm::dot(offset, offset));
    });
    return density;
}

void simulate(Water& water, float dt) {
    if (water.particles_.empty()) {
        return;
    }
    const KernelConstants kernel(water.kernel_radius_);
    const float rho0 = std::max(water.rest_density_, 1e-3f);

    // 1. 外力与预测位置
    for (Water::Particle& particle : water.particles_) {
        particle.velocity_.y += water.gravity_ * dt;
        const float speed = glm::length(particle.velocity_);
        if (speed > water.max_speed_) {
            particle.velocity_ *= water.max_speed_ / speed;
        }
        particle.predicted_ = particle.position_ + particle.velocity_ * dt;
    }

    // 2. 邻域网格（预测位置）
    NeighborGrid grid;
    buildNeighborGrid(water, grid, true);

    // 3. 密度约束迭代
    for (int iteration = 0; iteration < water.solver_iterations_; ++iteration) {
        std::vector<glm::vec3> deltas(water.particles_.size(), glm::vec3(0.0f));
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            Water::Particle& particle = water.particles_[i];
            particle.density_ = particleDensity(water, grid, kernel, i);
            // 弱内聚力：允许轻微负压吸引（水抱团），下限防止表面过度塌缩
            const float constraint =
                std::max(particle.density_ / rho0 - 1.0f, -0.12f);

            // ∇C_i 与其模方（自身项 + 邻居逐项；仅用和的模方会在对称排列时抵消→爆炸）
            glm::vec3 gradient(0.0f);
            float gradient_sum = 0.0f;
            forEachNeighbor(water, grid, particle.predicted_, [&](std::uint32_t other) {
                if (other == i) {
                    return;
                }
                const glm::vec3 offset = particle.predicted_ - water.particles_[other].predicted_;
                const float distance = glm::length(offset);
                if (distance >= kernel.h_ || distance < 1e-6f) {
                    return;
                }
                const glm::vec3 grad =
                    (offset / distance) * kernelSpikyGradient(kernel, distance);
                gradient += grad;
                gradient_sum += glm::dot(grad, grad);
            });
            gradient_sum += glm::dot(gradient, gradient);
            gradient_sum /= rho0 * rho0;
            particle.lambda_ = -constraint / (gradient_sum + 1e-6f);
        }

        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            const Water::Particle& particle = water.particles_[i];
            glm::vec3 correction(0.0f);
            forEachNeighbor(water, grid, particle.predicted_, [&](std::uint32_t other) {
                if (other == i) {
                    return;
                }
                const glm::vec3 offset = particle.predicted_ - water.particles_[other].predicted_;
                const float distance = glm::length(offset);
                if (distance >= kernel.h_ || distance < 1e-6f) {
                    return;
                }
                const float lambda_sum = particle.lambda_ + water.particles_[other].lambda_;
                const glm::vec3 grad =
                    (offset / distance) * kernelSpikyGradient(kernel, distance);
                correction += lambda_sum * grad;
            });
            deltas[i] = correction / rho0;
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].predicted_ += deltas[i];
        }
    }

    // 4. 速度更新
    for (Water::Particle& particle : water.particles_) {
        particle.velocity_ = (particle.predicted_ - particle.position_) / dt;
        particle.position_ = particle.predicted_;
    }

    // 5. XSPH 粘性
    if (water.viscosity_ > 0.0f) {
        buildNeighborGrid(water, grid, false);
        std::vector<glm::vec3> velocity_deltas(water.particles_.size(), glm::vec3(0.0f));
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            const Water::Particle& particle = water.particles_[i];
            glm::vec3 sum(0.0f);
            forEachNeighbor(water, grid, particle.position_, [&](std::uint32_t other) {
                if (other == i) {
                    return;
                }
                const glm::vec3 offset = particle.position_ - water.particles_[other].position_;
                const float r2 = glm::dot(offset, offset);
                if (r2 >= kernel.h2_) {
                    return;
                }
                sum += (water.particles_[other].velocity_ - particle.velocity_) *
                       kernelPoly6(kernel, r2);
            });
            velocity_deltas[i] = sum * (water.viscosity_ / rho0);
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].velocity_ += velocity_deltas[i];
        }
    }

    // 6. 防重叠：粒子位置分离（最小间距 = 初始间距的一半）
    {
        const float min_distance = water.particle_spacing_ * 0.5f;
        buildNeighborGrid(water, grid, false);
        std::vector<glm::vec3> separations(water.particles_.size(), glm::vec3(0.0f));
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            const glm::vec3 position = water.particles_[i].position_;
            forEachNeighbor(water, grid, position, [&](std::uint32_t other) {
                if (other <= i) {
                    return;
                }
                glm::vec3 offset = position - water.particles_[other].position_;
                float distance = glm::length(offset);
                if (distance >= min_distance) {
                    return;
                }
                if (distance < 1e-6f) {
                    offset = glm::vec3(static_cast<float>(i % 3) - 1.0f,
                                       static_cast<float>((i / 3) % 3) - 1.0f,
                                       static_cast<float>((i / 9) % 3) - 1.0f);
                    distance = glm::length(offset);
                    if (distance < 1e-6f) {
                        offset = {0.0f, 1.0f, 0.0f};
                        distance = 1.0f;
                    }
                }
                const glm::vec3 push = (offset / distance) * (min_distance - distance) * 0.5f;
                separations[i] += push;
                separations[other] -= push;
            });
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].position_ += separations[i];
        }
    }

    // 7. 边界：地面 y=0 与水平范围（钳制 + 速度吸收）
    const float extent = water.boundary_extent_;
    for (Water::Particle& particle : water.particles_) {
        if (particle.position_.y < water.render_radius_) {
            particle.position_.y = water.render_radius_;
            if (particle.velocity_.y < 0.0f) {
                particle.velocity_.y = 0.0f;
            }
            particle.velocity_.x *= 0.98f;
            particle.velocity_.z *= 0.98f;
        }
        particle.position_.x = std::clamp(particle.position_.x, -extent, extent);
        particle.position_.z = std::clamp(particle.position_.z, -extent, extent);
        if (particle.position_.x <= -extent || particle.position_.x >= extent) {
            particle.velocity_.x = 0.0f;
        }
        if (particle.position_.z <= -extent || particle.position_.z >= extent) {
            particle.velocity_.z = 0.0f;
        }
    }
}

// ===== Surface Nets 等值面提取 =====

struct Field {
    glm::ivec3 cells_{0};
    glm::vec3 origin_{0.0f};
    glm::vec3 cell_size_{0.0f};
    std::vector<float> corner_density_;
};

std::size_t cornerIndex(const Field& field, int x, int y, int z) {
    return (static_cast<std::size_t>(z) * static_cast<std::size_t>(field.cells_.y + 1) +
            static_cast<std::size_t>(y)) *
               static_cast<std::size_t>(field.cells_.x + 1) +
           static_cast<std::size_t>(x);
}

float cornerDensity(const Field& field, int x, int y, int z) {
    const int cx = std::clamp(x, 0, field.cells_.x);
    const int cy = std::clamp(y, 0, field.cells_.y);
    const int cz = std::clamp(z, 0, field.cells_.z);
    return field.corner_density_[cornerIndex(field, cx, cy, cz)];
}

// 采样密度场（含边距的固定区域）
void sampleField(const Water& water, const NeighborGrid& grid, const KernelConstants& kernel,
                 Field& field) {
    const int nx = field.cells_.x + 1;
    const int ny = field.cells_.y + 1;
    const int nz = field.cells_.z + 1;
    field.corner_density_.resize(static_cast<std::size_t>(nx) * ny * nz);

    for (int z = 0; z < nz; ++z) {
        for (int y = 0; y < ny; ++y) {
            for (int x = 0; x < nx; ++x) {
                const glm::vec3 point =
                    field.origin_ + glm::vec3(static_cast<float>(x), static_cast<float>(y),
                                              static_cast<float>(z)) *
                                        field.cell_size_;
                float density = 0.0f;
                forEachNeighbor(water, grid, point, [&](std::uint32_t index) {
                    const glm::vec3 offset = point - water.particles_[index].position_;
                    density += kernelPoly6(kernel, glm::dot(offset, offset));
                });
                field.corner_density_[cornerIndex(field, x, y, z)] = density;
            }
        }
    }
}

// Surface Nets：每个含表面的 cell 一个顶点，跨阈值体素边连接 4 个 cell 成 quad
void extractSurface(const Field& field, float iso, std::vector<ow::gfx::Vertex>& vertices,
                    std::vector<std::uint32_t>& indices) {
    vertices.clear();
    indices.clear();
    const glm::ivec3 cells = field.cells_;
    std::vector<std::int32_t> cell_vertices(
        static_cast<std::size_t>(cells.x) * cells.y * cells.z, -1);
    const auto cellIndex = [&](int x, int y, int z) {
        return (static_cast<std::size_t>(z) * cells.y + y) * cells.x + x;
    };

    const glm::vec3 light = glm::normalize(glm::vec3(0.35f, 1.0f, 0.25f));
    const glm::vec3 base_color(0.15f, 0.45f, 0.75f);

    static const glm::ivec3 CORNERS[8] = {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1},
                                          {0, 1, 0}, {1, 1, 0}, {1, 1, 1}, {0, 1, 1}};
    static const int EDGES[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
                                     {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

    // 1. cell 顶点（8 角点跨越等值面时）
    for (int z = 0; z < cells.z; ++z) {
        for (int y = 0; y < cells.y; ++y) {
            for (int x = 0; x < cells.x; ++x) {
                float density[8];
                bool all_inside = true;
                bool all_outside = true;
                for (int i = 0; i < 8; ++i) {
                    const glm::ivec3 c = glm::ivec3(x, y, z) + CORNERS[i];
                    density[i] = cornerDensity(field, c.x, c.y, c.z);
                    if (density[i] > iso) {
                        all_outside = false;
                    } else {
                        all_inside = false;
                    }
                }
                if (all_inside || all_outside) {
                    continue;
                }

                glm::vec3 position(0.0f);
                int crossings = 0;
                for (const auto& edge : EDGES) {
                    const int a = edge[0];
                    const int b = edge[1];
                    if ((density[a] > iso) == (density[b] > iso)) {
                        continue;
                    }
                    const glm::vec3 corner_a =
                        field.origin_ +
                        glm::vec3(glm::ivec3(x, y, z) + CORNERS[a]) * field.cell_size_;
                    const glm::vec3 corner_b =
                        field.origin_ +
                        glm::vec3(glm::ivec3(x, y, z) + CORNERS[b]) * field.cell_size_;
                    const float t = (iso - density[a]) / (density[b] - density[a]);
                    position += corner_a + (corner_b - corner_a) * t;
                    ++crossings;
                }
                position /= static_cast<float>(crossings);

                const glm::vec3 gradient(
                    cornerDensity(field, x + 1, y, z) - cornerDensity(field, x - 1, y, z),
                    cornerDensity(field, x, y + 1, z) - cornerDensity(field, x, y - 1, z),
                    cornerDensity(field, x, y, z + 1) - cornerDensity(field, x, y, z - 1));
                const float gradient_length = glm::length(gradient);
                const glm::vec3 normal =
                    gradient_length > 1e-6f ? -gradient / gradient_length
                                            : glm::vec3(0.0f, 1.0f, 0.0f);

                const float diffuse = 0.5f + 0.5f * std::max(glm::dot(normal, light), 0.0f);
                const float specular =
                    std::pow(std::max(glm::dot(normal, light), 0.0f), 20.0f) * 0.35f;

                ow::gfx::Vertex vertex;
                vertex.position_ = position;
                vertex.color_ = base_color * diffuse + glm::vec3(specular);
                cell_vertices[cellIndex(x, y, z)] = static_cast<std::int32_t>(vertices.size());
                vertices.push_back(vertex);
            }
        }
    }

    // 2. quads：对每条跨阈值的体素边，连接包围它的 4 个 cell 顶点
    const auto emitQuad = [&](std::int32_t c0, std::int32_t c1, std::int32_t c2,
                              std::int32_t c3) {
        if (indices.size() + 6 > 196608) {
            return;
        }
        indices.push_back(static_cast<std::uint32_t>(c0));
        indices.push_back(static_cast<std::uint32_t>(c1));
        indices.push_back(static_cast<std::uint32_t>(c2));
        indices.push_back(static_cast<std::uint32_t>(c0));
        indices.push_back(static_cast<std::uint32_t>(c2));
        indices.push_back(static_cast<std::uint32_t>(c3));
    };
    const auto hasAll = [&](std::int32_t a, std::int32_t b, std::int32_t c, std::int32_t d) {
        return a >= 0 && b >= 0 && c >= 0 && d >= 0;
    };

    // x 方向体素边：角点 (x,y,z)-(x+1,y,z)
    for (int z = 1; z < cells.z; ++z) {
        for (int y = 1; y < cells.y; ++y) {
            for (int x = 0; x < cells.x; ++x) {
                const bool inside_a = cornerDensity(field, x, y, z) > iso;
                const bool inside_b = cornerDensity(field, x + 1, y, z) > iso;
                if (inside_a == inside_b) {
                    continue;
                }
                const std::int32_t c0 = cell_vertices[cellIndex(x, y - 1, z - 1)];
                const std::int32_t c1 = cell_vertices[cellIndex(x, y, z - 1)];
                const std::int32_t c2 = cell_vertices[cellIndex(x, y, z)];
                const std::int32_t c3 = cell_vertices[cellIndex(x, y - 1, z)];
                if (!hasAll(c0, c1, c2, c3)) {
                    continue;
                }
                if (inside_a) {
                    emitQuad(c0, c1, c2, c3);
                } else {
                    emitQuad(c3, c2, c1, c0);
                }
            }
        }
    }
    // y 方向体素边：角点 (x,y,z)-(x,y+1,z)
    for (int z = 1; z < cells.z; ++z) {
        for (int y = 0; y < cells.y; ++y) {
            for (int x = 1; x < cells.x; ++x) {
                const bool inside_a = cornerDensity(field, x, y, z) > iso;
                const bool inside_b = cornerDensity(field, x, y + 1, z) > iso;
                if (inside_a == inside_b) {
                    continue;
                }
                const std::int32_t c0 = cell_vertices[cellIndex(x - 1, y, z - 1)];
                const std::int32_t c1 = cell_vertices[cellIndex(x, y, z - 1)];
                const std::int32_t c2 = cell_vertices[cellIndex(x, y, z)];
                const std::int32_t c3 = cell_vertices[cellIndex(x - 1, y, z)];
                if (!hasAll(c0, c1, c2, c3)) {
                    continue;
                }
                if (inside_a) {
                    emitQuad(c0, c1, c2, c3);
                } else {
                    emitQuad(c3, c2, c1, c0);
                }
            }
        }
    }
    // z 方向体素边：角点 (x,y,z)-(x,y,z+1)
    for (int z = 0; z < cells.z; ++z) {
        for (int y = 1; y < cells.y; ++y) {
            for (int x = 1; x < cells.x; ++x) {
                const bool inside_a = cornerDensity(field, x, y, z) > iso;
                const bool inside_b = cornerDensity(field, x, y, z + 1) > iso;
                if (inside_a == inside_b) {
                    continue;
                }
                const std::int32_t c0 = cell_vertices[cellIndex(x - 1, y - 1, z)];
                const std::int32_t c1 = cell_vertices[cellIndex(x, y - 1, z)];
                const std::int32_t c2 = cell_vertices[cellIndex(x, y, z)];
                const std::int32_t c3 = cell_vertices[cellIndex(x - 1, y, z)];
                if (!hasAll(c0, c1, c2, c3)) {
                    continue;
                }
                if (inside_a) {
                    emitQuad(c0, c1, c2, c3);
                } else {
                    emitQuad(c3, c2, c1, c0);
                }
            }
        }
    }
}

// 重建水面网格（密度场 → 等值面 → 上传）
void rebuildSurface(Water& water) {
    if (water.mesh_ == nullptr) {
        return;
    }
    std::vector<ow::gfx::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    buildSurface(water, vertices, indices);
    water.mesh_->updateGeometry(vertices, indices);
}

} // namespace

void buildSurface(const Water& water, std::vector<ow::gfx::Vertex>& vertices,
                  std::vector<std::uint32_t>& indices) {
    const KernelConstants kernel(water.kernel_radius_);
    NeighborGrid grid;
    buildNeighborGrid(water, grid, false);

    Field field;
    field.cells_ = {water.field_cells_xz_, water.field_cells_y_, water.field_cells_xz_};
    field.cell_size_ = {water.field_extent_xz_ / static_cast<float>(field.cells_.x),
                        water.field_extent_y_ / static_cast<float>(field.cells_.y),
                        water.field_extent_xz_ / static_cast<float>(field.cells_.z)};
    field.origin_ = {water.spawn_center_.x - water.field_extent_xz_ * 0.5f, 0.0f,
                     water.spawn_center_.z - water.field_extent_xz_ * 0.5f};

    sampleField(water, grid, kernel, field);
    extractSurface(field, water.rest_density_ * water.iso_threshold_, vertices, indices);
}

void resetParticles(Water& water) {
    water.particles_.clear();
    const int per_axis = std::max(water.particles_per_axis_, 2);
    const float spacing = water.particle_spacing_;
    const float half = (static_cast<float>(per_axis) - 1.0f) * 0.5f;

    water.particles_.reserve(static_cast<std::size_t>(per_axis) * per_axis * per_axis);
    for (int z = 0; z < per_axis; ++z) {
        for (int y = 0; y < per_axis; ++y) {
            for (int x = 0; x < per_axis; ++x) {
                Water::Particle particle;
                particle.position_ =
                    water.spawn_center_ +
                    glm::vec3{static_cast<float>(x) - half, static_cast<float>(y) - half,
                              static_cast<float>(z) - half} *
                        spacing;
                water.particles_.push_back(particle);
            }
        }
    }
    water.accumulator_ = 0.0f;

    // 参考密度标定：取空间上最接近 spawn_center_ 的粒子（内部粒子）的初始密度。
    // 不能用索引中点——排列顺序下它通常在边缘，密度低估会让内部粒子被强排斥（爆炸）。
    std::size_t center_index = 0;
    float best_distance2 = 1e9f;
    for (std::size_t i = 0; i < water.particles_.size(); ++i) {
        const glm::vec3 offset = water.particles_[i].position_ - water.spawn_center_;
        const float distance2 = glm::dot(offset, offset);
        if (distance2 < best_distance2) {
            best_distance2 = distance2;
            center_index = i;
        }
    }
    const KernelConstants kernel(water.kernel_radius_);
    const glm::vec3& center = water.particles_[center_index].position_;
    float density = 0.0f;
    for (const Water::Particle& particle : water.particles_) {
        const glm::vec3 offset = center - particle.position_;
        density += kernelPoly6(kernel, glm::dot(offset, offset));
    }
    water.rest_density_ = std::max(density, 1e-3f);
    OW_LOG_INFO("[water] SPH 粒子初始化：{} 个粒子（ρ0 = {:.3f}）", water.particles_.size(),
                water.rest_density_);
}

void initializeWater(Water& water, ow::rhi::Device& device) {
    resetParticles(water);
    // Surface Nets 网格：容量固定、每步重建顶点/索引
    water.mesh_ = ow::gfx::Mesh::createDynamicGeometry(device, 32768, 196608);
    OW_LOG_INFO("[water] 等值面网格已创建（Surface Nets，{}×{}×{} 采样）",
                water.field_cells_xz_, water.field_cells_y_, water.field_cells_xz_);
}

void stepWater(Water& water, float delta_seconds) {
    if (water.particles_.empty()) {
        return;
    }
    water.accumulator_ += delta_seconds;
    int steps = 0;
    while (water.accumulator_ >= SUBSTEP && steps < 2) {
        simulate(water, SUBSTEP);
        water.accumulator_ -= SUBSTEP;
        ++steps;
    }
    if (steps > 0) {
        rebuildSurface(water);
    }
}

} // namespace water_plugin

namespace {

struct WaterModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] SPH 粒子流体启动（PBF + Surface Nets）");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* water = entity.get<water_plugin::Water>();
                if (water == nullptr) {
                    return;
                }
                water_plugin::stepWater(*water, delta_seconds);
            });
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] 水体模拟关闭");
    }
};

} // namespace

OW_PLUGIN(water, WaterModule);
OW_REGISTER_COMPONENT(water, water_plugin::Water);
