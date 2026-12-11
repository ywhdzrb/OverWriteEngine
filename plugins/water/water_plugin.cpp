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
#include <utility>
#include <vector>

#include <glm/gtc/constants.hpp>

#include <ow/gfx/material.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/rhi/rhi.hpp>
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
// 扁平网格：cell 索引直接计算（无哈希），覆盖水体边界 + kernel 边距。
// 相比 unordered_map，1000 粒子下每步省下数万次哈希查找。
struct NeighborGrid {
    glm::vec3 origin_{0.0f};
    float cell_size_ = 0.3f;
    int nx_ = 0;
    int ny_ = 0;
    int nz_ = 0;
    std::vector<std::vector<std::uint32_t>> cells_;

    // 按水体参数配置网格；尺寸不变时只清空桶（保留容量）。
    // cell_size 由调用方决定：物理步用 h/2（55³ 邻域少访问粒子），采样场用 h（27 邻域少索引）
    void configure(const Water& water, float cell_size) {
        const float h = std::max(water.kernel_radius_, 0.05f);
        const float cell = std::max(cell_size, 0.02f);
        const float extent = water.boundary_extent_ + h;
        const glm::vec3 min{water.spawn_center_.x - extent, -h,
                            water.spawn_center_.z - extent};
        const glm::vec3 max{water.spawn_center_.x + extent,
                            water.spawn_center_.y + 1.5f + h,
                            water.spawn_center_.z + extent};
        const int nx = static_cast<int>(std::floor((max.x - min.x) / cell)) + 2;
        const int ny = static_cast<int>(std::floor((max.y - min.y) / cell)) + 2;
        const int nz = static_cast<int>(std::floor((max.z - min.z) / cell)) + 2;
        if (nx != nx_ || ny != ny_ || nz != nz_ || cell_size_ != cell) {
            origin_ = min;
            cell_size_ = cell;
            nx_ = nx;
            ny_ = ny;
            nz_ = nz;
            cells_.assign(static_cast<std::size_t>(nx) * ny * nz, {});
        } else {
            for (auto& cell_bucket : cells_) {
                cell_bucket.clear();
            }
        }
    }

    [[nodiscard]] int coord(float value, float origin, int count) const noexcept {
        const int index = static_cast<int>(std::floor((value - origin) / cell_size_));
        return std::clamp(index, 0, count - 1);
    }

    [[nodiscard]] std::size_t index(int x, int y, int z) const noexcept {
        return (static_cast<std::size_t>(z) * ny_ + y) * nx_ + x;
    }
};

void buildNeighborGrid(const Water& water, NeighborGrid& grid, bool use_predicted,
                       float cell_size) {
    grid.configure(water, cell_size);
    for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
        const glm::vec3& p =
            use_predicted ? water.particles_[i].predicted_ : water.particles_[i].position_;
        const int x = grid.coord(p.x, grid.origin_.x, grid.nx_);
        const int y = grid.coord(p.y, grid.origin_.y, grid.ny_);
        const int z = grid.coord(p.z, grid.origin_.z, grid.nz_);
        grid.cells_[grid.index(x, y, z)].push_back(i);
    }
}

template <typename F>
void forEachNeighbor(const Water& water, const NeighborGrid& grid, const glm::vec3& position,
                     int radius, F&& callback) {
    (void)water;  // 网格已自带 cell 尺寸，保留参数便于调用处可读
    const int cx = grid.coord(position.x, grid.origin_.x, grid.nx_);
    const int cy = grid.coord(position.y, grid.origin_.y, grid.ny_);
    const int cz = grid.coord(position.z, grid.origin_.z, grid.nz_);
    for (int dz = -radius; dz <= radius; ++dz) {
        const int z = cz + dz;
        if (z < 0 || z >= grid.nz_) {
            continue;
        }
        for (int dy = -radius; dy <= radius; ++dy) {
            const int y = cy + dy;
            if (y < 0 || y >= grid.ny_) {
                continue;
            }
            for (int dx = -radius; dx <= radius; ++dx) {
                const int x = cx + dx;
                if (x < 0 || x >= grid.nx_) {
                    continue;
                }
                for (const std::uint32_t index : grid.cells_[grid.index(x, y, z)]) {
                    callback(index);
                }
            }
        }
    }
}

// 缓存每个粒子的邻居列表（预测位置）：只保留 kernel 半径内的粒子，
// 密度约束迭代直接遍历，不再做距离过滤
void buildNeighborLists(Water& water, const NeighborGrid& grid) {
    const float h2 = water.kernel_radius_ * water.kernel_radius_;
    water.neighbor_cache_.resize(water.particles_.size());
    for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
        auto& list = water.neighbor_cache_[i];
        list.clear();
        const glm::vec3 center = water.particles_[i].predicted_;
        forEachNeighbor(water, grid, center, 2, [&](std::uint32_t other) {
            if (other == i) {
                return;
            }
            const glm::vec3 offset = center - water.particles_[other].predicted_;
            if (glm::dot(offset, offset) < h2) {
                list.push_back(other);
            }
        });
    }
}

// ===== PBF 物理 =====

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

    // 2. 邻域网格（预测位置）+ 每粒子邻居列表（迭代内复用）
    NeighborGrid grid;
    buildNeighborGrid(water, grid, true, water.kernel_radius_ * 0.5f);
    buildNeighborLists(water, grid);

    // 3. 密度约束迭代
    water.deltas_.resize(water.particles_.size());
    for (int iteration = 0; iteration < water.solver_iterations_; ++iteration) {
        std::fill(water.deltas_.begin(), water.deltas_.end(), glm::vec3(0.0f));
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            Water::Particle& particle = water.particles_[i];
            // 一次遍历同时求密度与梯度（缓存已过滤 kernel 半径，自身项需补上）
            float density = kernelPoly6(kernel, 0.0f);
            glm::vec3 gradient(0.0f);
            float gradient_sum = 0.0f;
            for (const std::uint32_t other : water.neighbor_cache_[i]) {
                const glm::vec3 offset = particle.predicted_ - water.particles_[other].predicted_;
                const float r2 = glm::dot(offset, offset);
                if (r2 >= kernel.h2_) {
                    continue;
                }
                density += kernelPoly6(kernel, r2);
                const float distance = std::sqrt(r2);
                if (distance < 1e-6f) {
                    continue;
                }
                const glm::vec3 grad =
                    (offset / distance) * kernelSpikyGradient(kernel, distance);
                gradient += grad;
                gradient_sum += glm::dot(grad, grad);
            }
            particle.density_ = density;
            // 弱内聚力：允许轻微负压吸引（水抱团），下限防止表面过度塌缩
            const float constraint = std::max(density / rho0 - 1.0f, -0.12f);
            gradient_sum += glm::dot(gradient, gradient);
            gradient_sum /= rho0 * rho0;
            particle.lambda_ = -constraint / (gradient_sum + 1e-6f);
        }

        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            const Water::Particle& particle = water.particles_[i];
            glm::vec3 correction(0.0f);
            for (const std::uint32_t other : water.neighbor_cache_[i]) {
                if (other == i) {
                    continue;
                }
                const glm::vec3 offset = particle.predicted_ - water.particles_[other].predicted_;
                const float distance = glm::length(offset);
                if (distance >= kernel.h_ || distance < 1e-6f) {
                    continue;
                }
                const float lambda_sum = particle.lambda_ + water.particles_[other].lambda_;
                const glm::vec3 grad =
                    (offset / distance) * kernelSpikyGradient(kernel, distance);
                correction += lambda_sum * grad;
            }
            water.deltas_[i] = correction / rho0;
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].predicted_ += water.deltas_[i];
        }
    }

    // 4. 速度更新
    for (Water::Particle& particle : water.particles_) {
        particle.velocity_ = (particle.predicted_ - particle.position_) / dt;
        particle.position_ = particle.predicted_;
    }

    // 5. 位置邻域网格（XSPH 与分离都只读位置，共用一次构建）
    buildNeighborGrid(water, grid, false, water.kernel_radius_ * 0.5f);

    // XSPH 粘性
    if (water.viscosity_ > 0.0f) {
        water.velocity_deltas_.resize(water.particles_.size());
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            const Water::Particle& particle = water.particles_[i];
            glm::vec3 sum(0.0f);
            forEachNeighbor(water, grid, particle.position_, 2, [&](std::uint32_t other) {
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
            water.velocity_deltas_[i] = sum * (water.viscosity_ / rho0);
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].velocity_ += water.velocity_deltas_[i];
        }
    }

    // 6. 防重叠：粒子位置分离（最小间距 = 初始间距的一半）
    {
        const float min_distance = water.particle_spacing_ * 0.5f;
        water.separations_.resize(water.particles_.size());
        std::fill(water.separations_.begin(), water.separations_.end(), glm::vec3(0.0f));
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            const glm::vec3 position = water.particles_[i].position_;
            forEachNeighbor(water, grid, position, 2, [&](std::uint32_t other) {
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
                water.separations_[i] += push;
                water.separations_[other] -= push;
            });
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].position_ += water.separations_[i];
        }
    }

    // 7. 边界：地面 y=0 与 spawn 中心周围的水平范围（钳制 + 速度吸收）
    const float extent = water.boundary_extent_;
    const float min_x = water.spawn_center_.x - extent;
    const float max_x = water.spawn_center_.x + extent;
    const float min_z = water.spawn_center_.z - extent;
    const float max_z = water.spawn_center_.z + extent;
    const float max_y = water.spawn_center_.y + 1.5f;
    for (Water::Particle& particle : water.particles_) {
        if (particle.position_.y < water.render_radius_) {
            particle.position_.y = water.render_radius_;
            if (particle.velocity_.y < 0.0f) {
                particle.velocity_.y = 0.0f;
            }
            particle.velocity_.x *= 0.98f;
            particle.velocity_.z *= 0.98f;
        }
        if (particle.position_.y > max_y) {
            particle.position_.y = max_y;
            particle.velocity_.y = std::min(particle.velocity_.y, 0.0f);
        }
        particle.position_.x = std::clamp(particle.position_.x, min_x, max_x);
        particle.position_.z = std::clamp(particle.position_.z, min_z, max_z);
        if (particle.position_.x <= min_x || particle.position_.x >= max_x) {
            particle.velocity_.x = 0.0f;
        }
        if (particle.position_.z <= min_z || particle.position_.z >= max_z) {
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
                forEachNeighbor(water, grid, point, 1, [&](std::uint32_t index) {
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

    const glm::vec3 base_color(1.0f);  // 颜色由材质提供（顶点色乘材质基色）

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

                ow::gfx::Vertex vertex;
                vertex.position_ = position;
                // 法线交给渲染器光照；颜色只保留水体基色（避免二次光照）
                vertex.normal_ = normal;
                vertex.color_ = base_color;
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

    // 统一三角形绕序：Surface Nets 的 quad 方向依赖边朝向，按顶点法线（朝外）校正，
    // 保证从外侧看是 CCW（渲染管线背面剔除依赖它）
    for (std::size_t triangle = 0; triangle + 2 < indices.size(); triangle += 3) {
        const ow::gfx::Vertex& a = vertices[indices[triangle]];
        const ow::gfx::Vertex& b = vertices[indices[triangle + 1]];
        const ow::gfx::Vertex& c = vertices[indices[triangle + 2]];
        const glm::vec3 face_normal =
            glm::cross(b.position_ - a.position_, c.position_ - a.position_);
        const glm::vec3 surface_normal = a.normal_ + b.normal_ + c.normal_;
        if (glm::dot(face_normal, surface_normal) < 0.0f) {
            std::swap(indices[triangle + 1], indices[triangle + 2]);
        }
    }
}

// 重建水面网格（密度场 → 等值面 → 上传）；复用组件缓冲避免每步分配
void rebuildSurface(Water& water) {    if (water.mesh_ == nullptr) {
        return;
    }
    water.render_vertices_.clear();
    water.render_indices_.clear();
    buildSurface(water, water.render_vertices_, water.render_indices_);
    water.mesh_->updateGeometry(water.render_vertices_, water.render_indices_);
}

} // namespace

void buildSurface(const Water& water, std::vector<ow::gfx::Vertex>& vertices,
                  std::vector<std::uint32_t>& indices) {
    const KernelConstants kernel(water.kernel_radius_);
    NeighborGrid grid;
    buildNeighborGrid(water, grid, false, water.kernel_radius_);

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
    rebuildSurface(water);  // 先显示初始水柱，避免等待第一个物理子步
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
    // 等值面重建比物理步低频：降低 CPU（visual 仍足够连续）
    if (steps > 0) {
        water.surface_tick_ += steps;
        const int stride = std::max(water.surface_stride_, 1);
        if (water.surface_tick_ >= stride) {
            water.surface_tick_ = 0;
            rebuildSurface(water);
        }
    }
}

// 水与刚体交互：浮力 + 阻尼 + 入水扰动
bool isUnderwater(const Water& water, const glm::vec3& point, float margin) noexcept {
    const glm::vec2 delta{point.x - water.spawn_center_.x, point.z - water.spawn_center_.z};
    const float radius = std::max(water.boundary_extent_ + margin, 0.0f);
    return glm::dot(delta, delta) <= radius * radius &&
           point.y <= water.surface_height_ + margin;
}

void updateBuoyancy(Water& water, ow::physics::World& world, float delta_seconds) {
    if (water.particles_.empty()) {
        return;
    }

    // 水面高度：按粒子平均高度估算（均匀水深时 mean ≈ 水深/2），抗飞溅；
    // 平滑跟随，避免瞬间扰动导致浮力突变
    float sum_y = 0.0f;
    for (const Water::Particle& particle : water.particles_) {
        sum_y += particle.position_.y;
    }
    const float mean_y = sum_y / static_cast<float>(water.particles_.size());
    const float target =
        std::clamp(mean_y * 2.0f, 0.02f, water.spawn_center_.y + 0.5f);
    if (water.surface_height_ <= 0.0f) {
        water.surface_height_ = target;
    } else {
        water.surface_height_ +=
            (target - water.surface_height_) * std::min(1.0f, delta_seconds * 8.0f);
    }

    // 快照先收集（forEachDynamicBody 回调内不能施加力/改速度）
    std::vector<ow::physics::BodySnapshot> bodies;
    world.forEachDynamicBody([&](const ow::physics::BodySnapshot& snapshot) {
        if (snapshot.user_data_ != 0) {
            bodies.push_back(snapshot);
        }
    });

    const float extent = water.boundary_extent_;
    const float min_x = water.spawn_center_.x - extent;
    const float max_x = water.spawn_center_.x + extent;
    const float min_z = water.spawn_center_.z - extent;
    const float max_z = water.spawn_center_.z + extent;

    for (const ow::physics::BodySnapshot& body : bodies) {
        const glm::vec3& position = body.position_;
        const bool inside_pool = position.x >= min_x && position.x <= max_x &&
                                 position.z >= min_z && position.z <= max_z;
        if (!inside_pool) {
            water.submerged_bodies_.erase(body.id_.value_);
            continue;
        }

        const bool was_submerged = water.submerged_bodies_[body.id_.value_];
        const bool submerged = position.y < water.surface_height_;
        if (submerged) {
            // 垂直方向 PD 控制：抵消重力并把物体平滑拉向"水面下 0.1m"的平衡位置，
            // 避免强浮力把轻物弹出水面
            const float target_y = water.surface_height_ - 0.1f;
            const float vertical_error = target_y - position.y;
            const float desired_velocity = std::clamp(vertical_error * 4.0f, -2.5f, 2.5f);
            const float acceleration = std::clamp(
                (desired_velocity - body.linear_velocity_.y) * 6.0f, -15.0f, 25.0f);
            // 每渲染帧调用一次，按帧时间折算成物理步的力（否则高帧率下力会累积几十倍）
            const float step_scale = std::clamp(delta_seconds * 60.0f, 0.0f, 2.0f);
            world.addForce(body.id_,
                           glm::vec3{0.0f,
                                     body.mass_ * (9.81f + acceleration) * step_scale,
                                     0.0f});

            // 水平方向粘性阻尼（入水后速度快速衰减）
            const float damping = std::exp(-2.0f * delta_seconds);
            world.setLinearVelocity(body.id_,
                                    glm::vec3{body.linear_velocity_.x * damping,
                                              body.linear_velocity_.y,
                                              body.linear_velocity_.z * damping});

            if (!was_submerged) {
                // 入水瞬间：附近表面粒子被向下/向外推开，形成波纹与溅射
                for (Water::Particle& particle : water.particles_) {
                    const float dx = particle.position_.x - position.x;
                    const float dz = particle.position_.z - position.z;
                    const float horizontal2 = dx * dx + dz * dz;
                    if (horizontal2 > 0.35f * 0.35f ||
                        particle.position_.y < water.surface_height_ - 0.35f) {
                        continue;
                    }
                    const float distance = std::sqrt(horizontal2);
                    const glm::vec3 direction =
                        distance > 1e-4f ? glm::vec3(dx / distance, 0.0f, dz / distance)
                                        : glm::vec3{0.0f};
                    particle.velocity_.y -= 0.6f;
                    particle.velocity_ += direction * 0.35f;
                }
            }
        }
        water.submerged_bodies_[body.id_.value_] = submerged;
    }
}

} // namespace water_plugin

namespace {

// 默认水体材质：蓝色、半透明、高光（用户给 MeshComponent 设置了材质时保留用户值）
std::shared_ptr<ow::gfx::Material> waterMaterial() {
    static const std::shared_ptr<ow::gfx::Material> material = [] {
        auto result = std::make_shared<ow::gfx::Material>();
        result->base_color_ = {0.03f, 0.18f, 0.38f};
        result->alpha_ = 0.58f;
        result->specular_ = 2.0f;
        result->shininess_ = 220.0f;
        result->double_sided_ = false;  // 水面单面：避免内部面叠加产生斑块
        return result;
    }();
    return material;
}

struct WaterModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] SPH 粒子流体启动（PBF + Surface Nets）");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr || context.device == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* water = entity.get<water_plugin::Water>();
                if (water == nullptr) {
                    return;
                }
                // 首次遇到水体：初始化粒子与等值面网格
                if (water->mesh_ == nullptr) {
                    water_plugin::initializeWater(*water, *context.device);
                }
                // 自动挂接渲染组件：保留用户已设置的网格/材质
                auto& renderable = entity.add<ow::gfx::MeshComponent>();
                if (renderable.mesh_ == nullptr) {
                    renderable.mesh_ = water->mesh_;
                }
                if (renderable.material_ == nullptr) {
                    renderable.material_ = waterMaterial();
                }
                water_plugin::stepWater(*water, delta_seconds);
                if (context.physics != nullptr) {
                    water_plugin::updateBuoyancy(*water, *context.physics, delta_seconds);
                }
            });
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] 水体模拟关闭");
    }
};

} // namespace

namespace water_plugin {

void toJson(const Water& water, ow::scene::Json& json) {
    json["spawn_center"] = {water.spawn_center_.x, water.spawn_center_.y,
                            water.spawn_center_.z};
    json["particles_per_axis"] = water.particles_per_axis_;
    json["particle_spacing"] = water.particle_spacing_;
    json["render_radius"] = water.render_radius_;
    json["kernel_radius"] = water.kernel_radius_;
    json["rest_density"] = water.rest_density_;
    json["solver_iterations"] = water.solver_iterations_;
    json["viscosity"] = water.viscosity_;
    json["gravity"] = water.gravity_;
    json["max_speed"] = water.max_speed_;
    json["boundary_extent"] = water.boundary_extent_;
    json["surface_stride"] = water.surface_stride_;
    json["field_cells_xz"] = water.field_cells_xz_;
    json["field_cells_y"] = water.field_cells_y_;
    json["field_extent_xz"] = water.field_extent_xz_;
    json["field_extent_y"] = water.field_extent_y_;
    json["iso_threshold"] = water.iso_threshold_;
}

void fromJson(Water& water, const ow::scene::Json& json) {
    if (json.contains("spawn_center") && json["spawn_center"].is_array() &&
        json["spawn_center"].size() == 3) {
        water.spawn_center_ = {json["spawn_center"][0].get<float>(),
                               json["spawn_center"][1].get<float>(),
                               json["spawn_center"][2].get<float>()};
    }
    water.particles_per_axis_ =
        json.value("particles_per_axis", water.particles_per_axis_);
    water.particle_spacing_ = json.value("particle_spacing", water.particle_spacing_);
    water.render_radius_ = json.value("render_radius", water.render_radius_);
    water.kernel_radius_ = json.value("kernel_radius", water.kernel_radius_);
    water.rest_density_ = json.value("rest_density", water.rest_density_);
    water.solver_iterations_ = json.value("solver_iterations", water.solver_iterations_);
    water.viscosity_ = json.value("viscosity", water.viscosity_);
    water.gravity_ = json.value("gravity", water.gravity_);
    water.max_speed_ = json.value("max_speed", water.max_speed_);
    water.boundary_extent_ = json.value("boundary_extent", water.boundary_extent_);
    water.surface_stride_ = json.value("surface_stride", water.surface_stride_);
    water.field_cells_xz_ = json.value("field_cells_xz", water.field_cells_xz_);
    water.field_cells_y_ = json.value("field_cells_y", water.field_cells_y_);
    water.field_extent_xz_ = json.value("field_extent_xz", water.field_extent_xz_);
    water.field_extent_y_ = json.value("field_extent_y", water.field_extent_y_);
    water.iso_threshold_ = json.value("iso_threshold", water.iso_threshold_);
}

} // namespace water_plugin

OW_PLUGIN(water, WaterModule);
OW_REGISTER_COMPONENT_SERIALIZED(water, water_plugin::Water);
