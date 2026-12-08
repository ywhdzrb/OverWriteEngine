// 布娃娃插件测试：骨骼刚体链创建、关节限位、实体销毁后的刚体回收。

#include <cmath>
#include <cstdio>
#include <memory>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

#include "ragdoll_component.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

bool finite(const glm::mat4& matrix) {
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (!std::isfinite(matrix[column][row])) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

int main() {
    using namespace ow;

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = true;
    world_desc.job_threads_ = 0;
    physics::World world(world_desc);
    scene::Scene scene;
    physics_ragdoll::RagdollSystem system;

    const auto entity = scene.createEntity();
    scene::Entity* root = scene.getEntity(entity);
    root->transform().position_ = {0.0f, 4.0f, 0.0f};
    physics_ragdoll::RagdollComponent ragdoll;

    physics_ragdoll::BoneDesc torso;
    torso.name_ = "torso";
    torso.half_extent_ = {0.3f, 0.35f, 0.2f};
    ragdoll.bones_.push_back(torso);

    physics_ragdoll::BoneDesc upper_arm;
    upper_arm.name_ = "upper_arm";
    upper_arm.parent_ = 0;
    upper_arm.joint_offset_ = {0.3f, 0.3f, 0.0f};
    upper_arm.center_offset_ = {0.25f, 0.0f, 0.0f};
    upper_arm.half_extent_ = {0.25f, 0.08f, 0.08f};
    ragdoll.bones_.push_back(upper_arm);

    physics_ragdoll::BoneDesc forearm;
    forearm.name_ = "forearm";
    forearm.parent_ = 1;
    forearm.joint_offset_ = {0.5f, 0.0f, 0.0f};
    forearm.center_offset_ = {0.22f, 0.0f, 0.0f};
    forearm.half_extent_ = {0.22f, 0.07f, 0.07f};
    ragdoll.bones_.push_back(forearm);

    root->add<physics_ragdoll::RagdollComponent>(std::move(ragdoll));

    const std::size_t initial_bodies = world.bodyCount();
    world.step(1.0f / 60.0f);
    system.update(world, scene, 1.0f / 60.0f);
    check(system.bodyCount() == 3, "创建 3 根骨骼刚体");
    check(world.bodyCount() == initial_bodies + 3, "World 刚体数量增加 3");
    auto* component = root->get<physics_ragdoll::RagdollComponent>();
    check(component != nullptr && component->bone_matrices_.size() == 3,
          "输出 3 个骨骼矩阵");

    for (int frame = 0; frame < 180; ++frame) {
        world.step(1.0f / 60.0f);
        system.update(world, scene, 1.0f / 60.0f);
    }
    check(component != nullptr && finite(component->bone_matrices_[0]) &&
              finite(component->bone_matrices_[1]) && finite(component->bone_matrices_[2]),
          "骨骼矩阵保持有限");
    const glm::vec3 root_now = glm::vec3(component->bone_matrices_[0][3]);
    check(root_now.y < 3.9f, "躯干下落到地面附近");
    const glm::vec3 upper_now = glm::vec3(component->bone_matrices_[1][3]);
    check(std::isfinite(upper_now.x) && glm::length(upper_now - root_now) < 1.5f,
          "上臂保持在躯干附近");

    // 销毁实体后下一次 update 回收刚体
    scene.destroyEntity(entity);
    system.update(world, scene, 1.0f / 60.0f);
    check(system.bodyCount() == 0, "实体销毁后刚体回收");
    check(world.bodyCount() == initial_bodies, "World 刚体数量恢复");

    // 重新创建并 shutdown
    const auto second = scene.createEntity();
    auto* second_entity = scene.getEntity(second);
    second_entity->transform().position_ = {0.0f, 2.0f, 0.0f};
    physics_ragdoll::RagdollComponent second_ragdoll;
    physics_ragdoll::BoneDesc bone;
    bone.half_extent_ = {0.2f, 0.2f, 0.2f};
    second_ragdoll.bones_.push_back(bone);
    second_entity->add<physics_ragdoll::RagdollComponent>(std::move(second_ragdoll));
    system.update(world, scene, 1.0f / 60.0f);
    check(system.bodyCount() == 1, "重新创建布娃娃");
    system.shutdown(world);
    check(system.bodyCount() == 0 && world.bodyCount() == initial_bodies,
          "shutdown 回收全部刚体");

    if (g_failures == 0) {
        std::printf("[OK] 布娃娃：关节链/矩阵/生命周期\n");
        return 0;
    }
    return 1;
}
