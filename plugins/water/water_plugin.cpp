// 水体模拟插件：SPH 粒子流体（Position Based Fluids）。
// 组件：water_plugin::Water（见 water_component.hpp）。
// 算法（每固定子步）：
//   外力 → 预测位置 → 邻域网格 → 密度约束求解（λ 迭代）→ 速度更新 → XSPH 粘性 → 边界
// 渲染：每个粒子一个 icosahedron 水珠，顶点每帧重组进动态网格（索引固定）。
// 参考：Macklin & Müller, "Position Based Fluids" (SIGGRAPH 2013)。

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

// 内核常数（每步按 h 计算一次）
struct KernelConstants {
    float h_ = 0.0f;
    float h2_ = 0.0f;
    float poly6_ = 0.0f;   // 315 / (64πh⁹)
    float spiky_ = 0.0f;   // -45 / (πh⁶)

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

// Spiky 梯度：∇W = r̂ · (spiky_ · (h-r)²)
float kernelSpikyGradient(const KernelConstants& kernel, float r) {
    if (r >= kernel.h_ || r < 1e-6f) {
        return 0.0f;
    }
    const float diff = kernel.h_ - r;
    return kernel.spiky_ * diff * diff;
}

// 空间哈希：cell = ⌊p/h⌋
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

// 遍历 3×3×3 邻域格（含自身格）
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

// 粒子密度（m = 1）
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

// 一个固定子步的完整求解
void simulate(Water& water, float dt) {
    if (water.particles_.empty()) {
        return;
    }
    const KernelConstants kernel(water.kernel_radius_);
    const float rho0 = std::max(water.rest_density_, 1e-3f);

    // 1. 外力与预测位置
    for (Water::Particle& particle : water.particles_) {
        particle.velocity_.y += water.gravity_ * dt;
        // 速度钳制（数值安全）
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
        // 3a. 密度与 lambda
        std::vector<glm::vec3> deltas(water.particles_.size(), glm::vec3(0.0f));
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            Water::Particle& particle = water.particles_[i];
            particle.density_ = particleDensity(water, grid, kernel, i);
            // 弱内聚力：允许轻微的负压吸引（水珠抱团），下限防止表面过度塌缩
            const float constraint =
                std::max(particle.density_ / rho0 - 1.0f, -0.12f);

            // ∇C_i 与其模方（自身项 + 邻居逐项；仅用和的模方会在对称排列时抵消→数值爆炸）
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

        // 3b. 位置修正：Δp_i = 1/ρ0 Σ (λ_i + λ_j) ∇W_ij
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
        buildNeighborGrid(water, grid, false);  // 按更新后的位置重建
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
            // 粘性按密度归一化（核未归一化，ΣW ≈ ρ0；否则增益过大导致数值爆炸）
            velocity_deltas[i] = sum * (water.viscosity_ / rho0);
        }
        for (std::uint32_t i = 0; i < water.particles_.size(); ++i) {
            water.particles_[i].velocity_ += velocity_deltas[i];
        }
    }

    // 6. 防重叠：粒子位置分离（最小间距 = 初始间距的一半）
    //    密度约束只处理局部高密度，无法阻止两三个粒子叠合（核加权密度反而偏低）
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
                    // 完全重合：给一个确定性的分离方向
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
            particle.velocity_.x *= 0.98f;  // 地面摩擦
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

// ===== 渲染：每粒子一个 icosahedron =====

// 细分一次的 icosphere：42 个归一化方向 + 80 个三角形面（每粒子圆润水珠）
struct SphereMesh {
    std::vector<glm::vec3> directions_;
    std::vector<std::uint32_t> faces_;  // 三角形索引（相对每粒子顶点）
};

const SphereMesh& icosphere() {
    static const SphereMesh mesh = [] {
        // 基础 icosahedron
        const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;
        std::vector<glm::vec3> directions = {
            {-1, t, 0},  {1, t, 0},  {-1, -t, 0}, {1, -t, 0},
            {0, -1, t},  {0, 1, t},  {0, -1, -t}, {0, 1, -t},
            {t, 0, -1},  {t, 0, 1},  {-t, 0, -1}, {-t, 0, 1},
        };
        for (glm::vec3& direction : directions) {
            direction = glm::normalize(direction);
        }
        const std::uint32_t base_faces[20][3] = {
            {0, 11, 5}, {0, 5, 1},  {0, 1, 7},  {0, 7, 10}, {0, 10, 11},
            {1, 5, 9},  {5, 11, 4}, {11, 10, 2},{10, 7, 6}, {7, 1, 8},
            {3, 9, 4},  {3, 4, 2},  {3, 2, 6},  {3, 6, 8},  {3, 8, 9},
            {4, 9, 5},  {2, 4, 11}, {6, 2, 10}, {8, 6, 7},  {9, 8, 1},
        };

        // 每边中点归一化后一分为四
        std::vector<std::pair<std::uint64_t, std::uint32_t>> midpoint_cache;
        auto midpoint = [&](std::uint32_t a, std::uint32_t b) {
            const std::uint64_t key =
                (static_cast<std::uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
            for (const auto& [existing_key, index] : midpoint_cache) {
                if (existing_key == key) {
                    return index;
                }
            }
            directions.push_back(glm::normalize(directions[a] + directions[b]));
            const std::uint32_t index = static_cast<std::uint32_t>(directions.size() - 1);
            midpoint_cache.emplace_back(key, index);
            return index;
        };

        std::vector<std::uint32_t> faces;
        faces.reserve(20 * 12);
        for (const auto& base : base_faces) {
            const std::uint32_t a = midpoint(base[0], base[1]);
            const std::uint32_t b = midpoint(base[1], base[2]);
            const std::uint32_t c = midpoint(base[2], base[0]);
            faces.insert(faces.end(), {base[0], a, c, base[1], b, a, base[2], c, b, a, b, c});
        }
        return SphereMesh{std::move(directions), std::move(faces)};
    }();
    return mesh;
}

// 高度/速度 → 水色（低速深蓝、高速亮青白）
glm::vec3 dropletColor(const Water::Particle& particle) {
    const float speed = glm::length(particle.velocity_);
    const float level = std::clamp(speed / 4.0f, 0.0f, 1.0f);
    return {0.12f + 0.45f * level, 0.40f + 0.40f * level, 0.70f + 0.28f * level};
}

// 填充渲染顶点（不依赖网格，初始化时也用）
// 球面伪光照：管线没有光照/透明，靠顶点色按法线做漫反射 + 高光，
// 让每颗水珠呈现上亮下暗的球体感（否则纯色球会像塑料珠）。
void fillVertices(Water& water) {
    const auto& directions = icosphere().directions_;
    const float radius = water.render_radius_;
    const glm::vec3 light_direction = glm::normalize(glm::vec3(0.35f, 1.0f, 0.25f));
    for (std::size_t i = 0; i < water.particles_.size(); ++i) {
        const Water::Particle& particle = water.particles_[i];
        const glm::vec3 base_color = dropletColor(particle);
        for (std::size_t v = 0; v < directions.size(); ++v) {
            ow::gfx::Vertex& vertex = water.vertices_[i * directions.size() + v];
            vertex.position_ = particle.position_ + directions[v] * radius;
            const float diffuse =
                0.45f + 0.55f * std::max(glm::dot(directions[v], light_direction), 0.0f);
            const float specular =
                std::pow(std::max(glm::dot(directions[v], light_direction), 0.0f), 18.0f) * 0.45f;
            vertex.color_ = base_color * diffuse + glm::vec3(specular);
        }
    }
}

void syncVertices(Water& water) {
    if (water.mesh_ == nullptr) {
        return;
    }
    fillVertices(water);
    water.mesh_->updateVertices(water.vertices_);
}

} // namespace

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
                particle.position_ = water.spawn_center_ +
                                     glm::vec3{static_cast<float>(x) - half,
                                               static_cast<float>(y) - half,
                                               static_cast<float>(z) - half} *
                                         spacing;
                water.particles_.push_back(particle);
            }
        }
    }
    water.accumulator_ = 0.0f;

    // 参考密度标定：取空间上最接近 spawn_center_ 的粒子（内部粒子）的初始密度。
    // 注意不能用索引中点——排列顺序下它通常在边缘，邻居少、密度偏低，
    // 会导致所有内部粒子 C > 0 而被强排斥（数值爆炸）。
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

    // 顶点：每粒子 42 个（细分 icosphere）；索引固定
    const SphereMesh& sphere = icosphere();
    water.vertices_.assign(water.particles_.size() * sphere.directions_.size(),
                           ow::gfx::Vertex{});

    std::vector<std::uint32_t> indices;
    indices.reserve(water.particles_.size() * sphere.faces_.size());
    for (std::size_t i = 0; i < water.particles_.size(); ++i) {
        const std::uint32_t base = static_cast<std::uint32_t>(i * sphere.directions_.size());
        for (const std::uint32_t face_index : sphere.faces_) {
            indices.push_back(base + face_index);
        }
    }

    // 初始顶点位置（避免首帧渲染在原点）
    fillVertices(water);
    water.mesh_ = ow::gfx::Mesh::createDynamic(device, water.vertices_, indices);
    OW_LOG_INFO("[water] SPH 渲染网格：{} 顶点，{} 索引", water.vertices_.size(),
                indices.size());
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
        syncVertices(water);
    }
}

} // namespace water_plugin

namespace {

struct WaterModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] SPH 粒子流体启动（PBF）");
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
