// 布娃娃插件：关节链刚体组件与系统。
// 骨骼用盒形刚体 + SwingTwist 关节连接；实体销毁时系统自动回收刚体。

#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

namespace physics_ragdoll {

// 单根骨骼定义（实体本地空间）。
// joint_offset 相对父骨骼中心（根骨骼相对实体原点），center_offset 从关节指向骨骼中心。
struct BoneDesc {
    std::string name_;
    int parent_ = -1;
    glm::vec3 joint_offset_{0.0f};
    glm::vec3 center_offset_{0.0f};
    glm::vec3 half_extent_{0.1f};
    float friction_ = 0.6f;
};

struct RagdollComponent final : ow::scene::Component {
    std::vector<BoneDesc> bones_;
    // 运行时输出：每根骨骼的世界变换（平移 + 旋转，不含缩放），供渲染/调试读取。
    std::vector<glm::mat4> bone_matrices_;
};

// 驱动场景中全部 RagdollComponent。
// 生命周期：构造后由调用方在物理 step 之后 update；shutdown 必须在 World 析构前调用。
class RagdollSystem {
public:
    RagdollSystem() = default;
    ~RagdollSystem() = default;
    RagdollSystem(const RagdollSystem&) = delete;
    RagdollSystem& operator=(const RagdollSystem&) = delete;

    // 物理 step 之后调用：首次见到组件时创建刚体/关节，随后同步骨骼矩阵。
    void update(ow::physics::World& world, ow::scene::Scene& scene, float delta_seconds);

    // 销毁本系统创建的全部刚体（关节随刚体自动清理）。
    void shutdown(ow::physics::World& world);

    // 当前活动的骨骼刚体数量（测试/调试）。
    [[nodiscard]] std::size_t bodyCount() const noexcept;

private:
    struct State {
        std::vector<ow::physics::BodyId> bodies_;
        std::vector<std::uint32_t> joints_;
        std::vector<glm::mat4> matrices_;
    };

    void spawn(ow::physics::World& world, ow::scene::Scene& scene,
               ow::life::Handle<ow::scene::Entity> handle, RagdollComponent& component,
               State& state);
    void destroyState(ow::physics::World& world, State& state);

    ow::physics::World* world_ = nullptr;
    std::unordered_map<std::uint64_t, State> states_;
};

} // namespace physics_ragdoll
