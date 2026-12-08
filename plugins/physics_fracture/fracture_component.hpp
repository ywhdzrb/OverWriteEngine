// 预碎裂破坏插件：一次冲击把整块物体替换为多个动态碎块刚体。
// 视觉由应用按 piece_matrices_ 绘制；插件只负责刚体生成、矩阵同步与回收。

#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

namespace physics_fracture {

struct PieceDesc {
    // 实体本地空间：相对实体原点的偏移与旋转
    glm::vec3 offset_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 half_extent_{0.25f};
    float friction_ = 0.7f;
};

struct FractureComponent final : ow::scene::Component {
    std::vector<PieceDesc> pieces_;
    // 冲击强度到碎块冲量的缩放
    float impulse_scale_ = 1.0f;
    bool shattered_ = false;
    // 运行时输出：每块的世界变换（平移 + 旋转，不含缩放）
    std::vector<glm::mat4> piece_matrices_;
};

// 驱动场景中的 FractureComponent。
// shatter 由游戏逻辑触发（命中/爆炸）；update 在物理 step 之后同步碎块矩阵并清理尸体。
class FractureSystem {
public:
    FractureSystem() = default;
    ~FractureSystem() = default;
    FractureSystem(const FractureSystem&) = delete;
    FractureSystem& operator=(const FractureSystem&) = delete;

    // 立即碎裂指定实体；origin/strength 决定径向冲量。重复调用无效果。
    // 返回生成的碎块数量。
    std::size_t shatter(ow::physics::World& world, ow::scene::Scene& scene,
                        ow::life::Handle<ow::scene::Entity> entity,
                        const glm::vec3& origin, float strength);

    // 物理 step 之后调用：同步碎块矩阵，销毁已删除实体对应的刚体。
    void update(ow::physics::World& world, ow::scene::Scene& scene);

    void shutdown(ow::physics::World& world);

    [[nodiscard]] std::size_t bodyCount() const noexcept;

private:
    struct State {
        std::vector<ow::physics::BodyId> bodies_;
        std::vector<glm::mat4> matrices_;
    };

    void destroyState(ow::physics::World& world, State& state);

    ow::physics::World* world_ = nullptr;
    std::unordered_map<std::uint64_t, State> states_;
};

} // namespace physics_fracture
