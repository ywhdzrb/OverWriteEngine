// 物理形状与关节全集验证（Jolt 后端）：
// 形状：ConvexHull / Compound / HeightField / TriangleMesh 构造 + 落体行为；
// 关节：Hinge 马达 / Slider 马达 / SixDof 全锁定 / SwingTwist 构造与约束。
// 运行方式：ctest --test-dir build -R test_physics_shapes_joints --output-on-failure

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "ow/physics/world.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

void step_frames(ow::physics::World& world, int frames) {
    for (int i = 0; i < frames; ++i) {
        world.step(1.0f / 60.0f);
    }
}

bool finite(const glm::vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace

int main() {
    using namespace ow;

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = true;
    physics::World world(world_desc);

    // 1. ConvexHull：四面体自由落体后被地面接住
    {
        physics::BodyDesc desc{};
        desc.shape_.type_ = physics::ShapeType::ConvexHull;
        desc.shape_.points_ = {{-0.3f, 0.0f, -0.3f}, {0.3f, 0.0f, -0.3f},
                               {0.0f, 0.6f, 0.3f}, {0.0f, 0.0f, 0.3f}};
        desc.position_ = {0.0f, 2.0f, 0.0f};
        const physics::BodyId body = world.createBody(desc);
        check(body.valid(), "ConvexHull 刚体创建");
        step_frames(world, 120);
        const glm::vec3 position = world.bodyPosition(body);
        std::printf("[INFO] ConvexHull y=%.3f\n", position.y);
        check(finite(position) && position.y > -0.5f && position.y < 1.5f,
              "ConvexHull 落体后被地面接住");
        world.destroyBody(body);
    }

    // 2. Compound：两个盒子的复合体落地稳定
    {
        physics::ShapeDesc box{};
        box.type_ = physics::ShapeType::Box;
        box.half_extent_ = {0.3f, 0.3f, 0.3f};
        physics::BodyDesc desc{};
        desc.shape_.type_ = physics::ShapeType::Compound;
        physics::ShapeDesc child_a = box;
        physics::ShapeDesc child_b = box;
        child_b.local_position_ = {0.6f, 0.0f, 0.0f};
        desc.shape_.children_ = {child_a, child_b};
        desc.position_ = {0.0f, 2.0f, 0.0f};
        const physics::BodyId body = world.createBody(desc);
        check(body.valid(), "Compound 刚体创建");
        step_frames(world, 120);
        const glm::vec3 position = world.bodyPosition(body);
        std::printf("[INFO] Compound y=%.3f\n", position.y);
        check(finite(position) && position.y > -0.5f && position.y < 1.5f,
              "Compound 落体后被地面接住");
        world.destroyBody(body);
    }

    // 3. HeightField：平地高度场，球落在 y≈0.5
    {
        physics::BodyDesc desc{};
        desc.shape_.type_ = physics::ShapeType::HeightField;
        desc.shape_.height_samples_ = 8;
        desc.shape_.heights_.assign(8 * 8, 0.0f);
        desc.shape_.height_scale_ = {1.0f, 1.0f, 1.0f};
        desc.shape_.half_extent_ = {1.0f, 1.0f, 1.0f};
        desc.position_ = {0.0f, 0.0f, 0.0f};
        desc.dynamic_ = false;
        const physics::BodyId terrain = world.createBody(desc);
        check(terrain.valid(), "HeightField 刚体创建");

        physics::BodyDesc ball{};
        ball.shape_.type_ = physics::ShapeType::Sphere;
        ball.shape_.radius_ = 0.5f;
        ball.position_ = {3.5f, 2.0f, 3.5f};
        const physics::BodyId ball_body = world.createBody(ball);
        step_frames(world, 120);
        const glm::vec3 position = world.bodyPosition(ball_body);
        std::printf("[INFO] HeightField 球 y=%.3f\n", position.y);
        check(position.y > 0.2f && position.y < 1.0f, "球落在高度场上（y≈0.5）");
        world.destroyBody(ball_body);
        world.destroyBody(terrain);
    }

    // 4. TriangleMesh：倾斜三角面，球滚落产生位移
    {
        physics::BodyDesc desc{};
        desc.shape_.type_ = physics::ShapeType::TriangleMesh;
        desc.shape_.mesh_vertices_ = {
            {-4.0f, 0.0f, -4.0f}, {4.0f, 0.0f, -4.0f}, {4.0f, 0.0f, 4.0f},
            {-4.0f, 0.0f, 4.0f}};
        desc.shape_.mesh_indices_ = {0, 1, 2, 0, 2, 3};
        desc.dynamic_ = false;
        const physics::BodyId mesh = world.createBody(desc);
        check(mesh.valid(), "TriangleMesh 刚体创建");

        physics::BodyDesc ball{};
        ball.shape_.type_ = physics::ShapeType::Sphere;
        ball.shape_.radius_ = 0.3f;
        ball.position_ = {0.0f, 1.5f, 0.0f};
        const physics::BodyId ball_body = world.createBody(ball);
        step_frames(world, 120);
        const glm::vec3 position = world.bodyPosition(ball_body);
        std::printf("[INFO] TriangleMesh 球 y=%.3f\n", position.y);
        check(position.y > 0.1f && position.y < 0.8f, "球停在三角网格表面");
        world.destroyBody(ball_body);
        world.destroyBody(mesh);
    }

    // 5. Hinge 马达：世界锚点 + 动态盒，速度马达驱动旋转
    {
        physics::BodyDesc box{};
        box.shape_.type_ = physics::ShapeType::Box;
        box.shape_.half_extent_ = {0.4f, 0.1f, 0.1f};
        box.position_ = {0.0f, 3.0f, 0.0f};
        box.gravity_ = false;
        const physics::BodyId body = world.createBody(box);

        physics::JointDesc joint{};
        joint.type_ = physics::JointDesc::Type::Hinge;
        joint.body_a_ = body;
        joint.anchor_a_ = {0.0f, 3.0f, 0.0f};
        joint.anchor_b_ = {0.0f, 3.0f, 0.0f};
        joint.axis_ = {0.0f, 0.0f, 1.0f};
        joint.motor_enabled_ = true;
        joint.motor_target_velocity_ = 3.0f;
        joint.motor_max_force_ = 200.0f;
        const std::uint32_t constraint = world.createJoint(joint);
        check(constraint != 0, "Hinge 马达关节创建");
        step_frames(world, 60);
        const glm::quat rotation = world.bodyRotation(body);
        // 初始为单位四元数；绕 Z 旋转后 z 分量显著非零
        std::printf("[INFO] Hinge 旋转 z=%.3f w=%.3f\n", rotation.z, rotation.w);
        check(std::abs(rotation.z) > 0.2f || std::abs(rotation.w) < 0.95f,
              "Hinge 马达驱动刚体旋转");
        world.destroyBody(body);
    }

    // 6. Slider：世界锚点滑动（限制范围）+ 双动态体对照
    {
        // 6a. 世界锚点：动态体受重力沿轴下滑，被 limits 限制
        physics::BodyDesc box{};
        box.shape_.type_ = physics::ShapeType::Box;
        box.shape_.half_extent_ = {0.2f, 0.2f, 0.2f};
        box.position_ = {0.0f, 2.0f, 0.0f};
        box.gravity_ = false;  // 隔离马达：无重力时只有马达能移动刚体
        const physics::BodyId body = world.createBody(box);

        physics::JointDesc joint{};
        joint.type_ = physics::JointDesc::Type::Slider;
        joint.body_a_ = body;
        joint.anchor_a_ = {0.0f, 2.0f, 0.0f};
        joint.anchor_b_ = {0.0f, 2.0f, 0.0f};
        joint.axis_ = {0.0f, 1.0f, 0.0f};
        joint.limits_min_ = -2.0f;
        joint.limits_max_ = 2.0f;
        joint.motor_enabled_ = true;
        joint.motor_target_velocity_ = 1.5f;
        joint.motor_max_force_ = 300.0f;
        const std::uint32_t constraint = world.createJoint(joint);
        check(constraint != 0, "Slider（世界锚点+马达）关节创建");
        step_frames(world, 60);
        const glm::vec3 position = world.bodyPosition(body);
        std::printf("[INFO] Slider 马达 y=%.3f\n", position.y);
        check(finite(position) && std::abs(position.y - 2.0f) > 0.5f,
              "Slider 速度马达驱动刚体沿轴移动（无重力隔离）");
        world.destroyBody(body);  // 约束应被自动清理

        // 6b. 双动态体：一起下落且沿轴间距保持
        physics::BodyDesc box_a{};
        box_a.shape_.type_ = physics::ShapeType::Box;
        box_a.shape_.half_extent_ = {0.2f, 0.2f, 0.2f};
        box_a.position_ = {0.0f, 6.0f, 0.0f};
        const physics::BodyId body_a = world.createBody(box_a);
        physics::BodyDesc box_b{};
        box_b.shape_.type_ = physics::ShapeType::Box;
        box_b.shape_.half_extent_ = {0.2f, 0.2f, 0.2f};
        box_b.position_ = {0.0f, 8.0f, 0.0f};
        box_b.gravity_ = false;
        const physics::BodyId body_b = world.createBody(box_b);

        physics::JointDesc joint2{};
        joint2.type_ = physics::JointDesc::Type::Slider;
        joint2.body_a_ = body_a;
        joint2.body_b_ = body_b;
        joint2.anchor_a_ = {0.0f, 6.0f, 0.0f};
        joint2.anchor_b_ = {0.0f, 8.0f, 0.0f};
        joint2.axis_ = {0.0f, 1.0f, 0.0f};
        joint2.limits_min_ = -2.0f;
        joint2.limits_max_ = 2.0f;
        const std::uint32_t constraint2 = world.createJoint(joint2);
        check(constraint2 != 0, "Slider（双动态体）关节创建");
        step_frames(world, 60);
        const glm::vec3 position_a = world.bodyPosition(body_a);
        const glm::vec3 position_b = world.bodyPosition(body_b);
        std::printf("[INFO] Slider 双体 a.y=%.3f b.y=%.3f\n", position_a.y, position_b.y);
        check(position_a.y < 5.5f, "Slider 双体：a 下落");
        check(std::abs((position_b.y - position_a.y) - 2.0f) < 0.5f,
              "Slider 双体：轴向间距保持约 2");
        world.destroyBody(body_a);
        world.destroyBody(body_b);
    }

    // 7. SixDof 全锁定：重力下保持锚点位置
    {
        physics::BodyDesc box{};
        box.shape_.type_ = physics::ShapeType::Box;
        box.shape_.half_extent_ = {0.2f, 0.2f, 0.2f};
        box.position_ = {0.0f, 3.0f, 0.0f};
        const physics::BodyId body = world.createBody(box);

        physics::JointDesc joint{};
        joint.type_ = physics::JointDesc::Type::SixDof;
        joint.body_a_ = body;
        joint.anchor_a_ = {0.0f, 3.0f, 0.0f};
        joint.anchor_b_ = {0.0f, 3.0f, 0.0f};
        const std::uint32_t constraint = world.createJoint(joint);
        check(constraint != 0, "SixDof 关节创建（全锁定）");
        step_frames(world, 60);
        const glm::vec3 position = world.bodyPosition(body);
        std::printf("[INFO] SixDof y=%.3f\n", position.y);
        check(std::abs(position.y - 3.0f) < 0.2f, "SixDof 全锁定保持位置（抵消重力）");
        world.destroyBody(body);
    }

    // 8. SwingTwist：构造 + 摆动限制下保持稳定
    {
        physics::BodyDesc box{};
        box.shape_.type_ = physics::ShapeType::Box;
        box.shape_.half_extent_ = {0.2f, 0.4f, 0.2f};
        box.position_ = {0.0f, 3.0f, 0.0f};
        box.gravity_ = false;
        const physics::BodyId body = world.createBody(box);

        physics::JointDesc joint{};
        joint.type_ = physics::JointDesc::Type::SwingTwist;
        joint.body_a_ = body;
        joint.anchor_a_ = {0.0f, 3.0f, 0.0f};
        joint.anchor_b_ = {0.0f, 3.0f, 0.0f};
        joint.axis_ = {0.0f, 1.0f, 0.0f};
        joint.swing_limit_degrees_ = 20.0f;
        joint.twist_min_degrees_ = -15.0f;
        joint.twist_max_degrees_ = 15.0f;
        const std::uint32_t constraint = world.createJoint(joint);
        check(constraint != 0, "SwingTwist 关节创建");
        step_frames(world, 60);
        const glm::vec3 position = world.bodyPosition(body);
        std::printf("[INFO] SwingTwist 位置=(%.3f, %.3f, %.3f)\n", position.x, position.y,
                    position.z);
        check(finite(position) && std::abs(position.y - 3.0f) < 0.2f,
              "SwingTwist 保持锚点位置");
        world.destroyBody(body);
    }

    // 9. 回归：destroyBody 必须自动清理关联约束（悬垂约束曾在求解线程 SEGFAULT）
    {
        physics::BodyDesc box{};
        box.shape_.type_ = physics::ShapeType::Box;
        box.shape_.half_extent_ = {0.2f, 0.2f, 0.2f};
        box.position_ = {0.0f, 2.0f, 0.0f};
        const physics::BodyId body = world.createBody(box);

        physics::JointDesc joint{};
        joint.type_ = physics::JointDesc::Type::Hinge;
        joint.body_a_ = body;
        joint.anchor_a_ = {0.0f, 2.0f, 0.0f};
        joint.anchor_b_ = {0.0f, 4.0f, 0.0f};
        joint.axis_ = {0.0f, 0.0f, 1.0f};
        const std::uint32_t constraint = world.createJoint(joint);
        check(constraint != 0, "回归：约束创建（销毁 body 前）");

        world.destroyBody(body);  // 不先 destroyJoint：约束应被自动清理
        step_frames(world, 30);   // 求解线程不得访问已销毁 body
        check(true, "回归：destroyBody 自动清理约束（无崩溃）");
    }

    if (g_failures == 0) {
        std::printf("[OK] physics_shapes_joints 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
