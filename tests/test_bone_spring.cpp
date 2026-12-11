// 骨骼弹簧测试：初始化、父骨骼转向后的滞后与收敛、重力下垂、段长约束与非法输入。

#include <ow/anim/bone_spring.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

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

ow::anim::Pose restPose(const ow::anim::Skeleton& skeleton) {
    ow::anim::Pose pose(skeleton.boneCount());
    for (std::size_t i = 0; i < skeleton.boneCount(); ++i) {
        const ow::anim::Bone& bone = skeleton.bone(i);
        pose.translation(i) = bone.rest_translation_;
        pose.rotation(i) = bone.rest_rotation_;
        pose.scale(i) = bone.rest_scale_;
    }
    return pose;
}

glm::vec3 worldPosition(const ow::anim::Skeleton& skeleton, const ow::anim::Pose& pose,
                        std::size_t index) {
    std::vector<glm::mat4> globals(skeleton.boneCount());
    for (std::size_t i = 0; i < skeleton.boneCount(); ++i) {
        const glm::mat4 local = glm::translate(glm::mat4(1.0f), pose.translation(i)) *
                                glm::mat4_cast(pose.rotation(i)) *
                                glm::scale(glm::mat4(1.0f), pose.scale(i));
        const int parent = skeleton.bone(i).parent_;
        globals[i] = parent < 0 ? local : globals[static_cast<std::size_t>(parent)] * local;
    }
    return glm::vec3(globals[index][3]);
}

} // namespace

int main() {
    using namespace ow::anim;

    Bone root;
    root.name_ = "root";
    root.parent_ = -1;
    Bone tail;
    tail.name_ = "tail";
    tail.parent_ = 0;
    tail.rest_translation_ = {0.0f, 0.0f, 2.0f};
    Skeleton skeleton(std::vector<Bone>{root, tail});
    Pose pose = restPose(skeleton);

    SpringBoneDesc desc;
    desc.bone_ = "tail";
    desc.stiffness_ = 25.0f;
    desc.damping_ = 6.0f;
    BoneSpring spring(skeleton, std::span(&desc, 1), glm::vec3(0.0f));

    spring.update(skeleton, pose, 1.0f / 60.0f);
    check(glm::distance(worldPosition(skeleton, pose, 1), glm::vec3(0.0f, 0.0f, 2.0f)) <
              1e-4f,
          "初始位置与静止姿态一致");

    // 父骨骼转 90°：弹簧骨骼先滞后，再收敛到新目标
    pose.rotation(0) = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    spring.update(skeleton, pose, 1.0f / 60.0f);
    const glm::vec3 first = worldPosition(skeleton, pose, 1);
    check(glm::distance(first, glm::vec3(2.0f, 0.0f, 0.0f)) > 0.5f, "父骨骼转向后弹簧滞后");

    for (int frame = 0; frame < 240; ++frame) {
        spring.update(skeleton, pose, 1.0f / 60.0f);
    }
    const glm::vec3 settled = worldPosition(skeleton, pose, 1);
    check(glm::distance(settled, glm::vec3(2.0f, 0.0f, 0.0f)) < 0.05f, "弹簧收敛到目标");
    check(std::abs(glm::length(settled) - 2.0f) < 1e-3f, "段长约束保持 2m");

    // 重力下垂：目标仍在 (0,0,2)，弹簧骨骼向下偏移
    Pose gravity_pose = restPose(skeleton);
    BoneSpring gravity(skeleton, std::span(&desc, 1), glm::vec3(0.0f, -9.81f, 0.0f));
    gravity.update(skeleton, gravity_pose, 1.0f / 60.0f);
    for (int frame = 0; frame < 180; ++frame) {
        gravity.update(skeleton, gravity_pose, 1.0f / 60.0f);
    }
    const glm::vec3 drooped = worldPosition(skeleton, gravity_pose, 1);
    check(drooped.y < -0.2f, "重力使弹簧骨骼下垂");
    check(std::abs(glm::length(drooped) - 2.0f) < 1e-3f, "下垂后段长仍为 2m");

    gravity.reset();
    gravity_pose = restPose(skeleton);
    gravity.update(skeleton, gravity_pose, 1.0f / 60.0f);
    check(glm::distance(worldPosition(skeleton, gravity_pose, 1),
                        glm::vec3(0.0f, 0.0f, 2.0f)) < 1e-4f,
          "reset 后从静止姿态重新初始化");

    bool root_rejected = false;
    try {
        SpringBoneDesc root_desc;
        root_desc.bone_ = "root";
        BoneSpring invalid(skeleton, std::span(&root_desc, 1));
    } catch (const std::invalid_argument&) {
        root_rejected = true;
    }
    check(root_rejected, "根骨骼不能作为弹簧骨骼");

    bool missing_rejected = false;
    try {
        SpringBoneDesc missing;
        missing.bone_ = "missing";
        BoneSpring invalid(skeleton, std::span(&missing, 1));
    } catch (const std::invalid_argument&) {
        missing_rejected = true;
    }
    check(missing_rejected, "缺失骨骼被拒绝");

    bool duplicate_rejected = false;
    try {
        SpringBoneDesc repeated[2] = {desc, desc};
        BoneSpring invalid(skeleton, repeated);
    } catch (const std::invalid_argument&) {
        duplicate_rejected = true;
    }
    check(duplicate_rejected, "重复弹簧骨骼被拒绝");

    if (g_failures == 0) {
        std::printf("[OK] 骨骼弹簧全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
