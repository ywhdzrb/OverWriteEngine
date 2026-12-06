// 物理世界自检：刚体落地、查询、约束、角色控制器、多 World 共存。
// 纯 CPU（Jolt 物理），不依赖窗口/GPU。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/physics/world.hpp>

#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float value, float expected, float tolerance = 0.1f) {
    return std::abs(value - expected) <= tolerance;
}

} // namespace

int main() {
    // 1. 多 World 共存（详细隔离/并发覆盖见 test_physics_multi_world）
    {
        ow::physics::World first({.create_ground_plane_ = false, .job_threads_ = 0});
        ow::physics::World second({.create_ground_plane_ = false, .job_threads_ = 0});
        check(first.bodyCount() == 0 && second.bodyCount() == 0, "两个 World 同时存在");
    }

    ow::physics::World world;

    // 2. 球体从空中落到地面（y=0 平面，球半径 0.5 → 静止 y≈0.5）
    {
        ow::physics::BodyDesc desc{};
        desc.shape_.type_ = ow::physics::ShapeType::Sphere;
        desc.shape_.radius_ = 0.5f;
        desc.position_ = {0.0f, 3.0f, 0.0f};
        desc.restitution_ = 0.0f;
        const ow::physics::BodyId ball = world.createBody(desc, 1001);

        for (int i = 0; i < 180; ++i) {
            world.step(1.0f / 60.0f);
        }
        const glm::vec3 position = world.bodyPosition(ball);
        check(near(position.y, 0.5f, 0.12f), "球体落地后停在地面");
        check(world.findBody(1001) == ball, "user_data 反查 body");
        check(world.bodyCount() >= 1, "body 计数包含用户刚体");
    }

    // 3. 盒形刚体阻挡射线 / 球体查询
    {
        ow::physics::BodyDesc desc{};
        desc.shape_.type_ = ow::physics::ShapeType::Box;
        desc.shape_.half_extent_ = {1.0f, 1.0f, 1.0f};
        desc.position_ = {0.0f, 1.0f, -10.0f};
        desc.dynamic_ = false;
        const ow::physics::BodyId box = world.createBody(desc, 2001);
        check(world.overlapSphere({0.0f, 1.0f, -10.0f}, 1.2f), "球体查询命中静态盒");
        check(!world.overlapSphere({8.0f, 1.0f, -10.0f}, 1.0f), "远处球体查询不命中");

        float distance = 0.0f;
        check(world.raycast({0.0f, 1.0f, -5.0f}, {0.0f, 1.0f, -20.0f}, distance),
              "射线命中盒体");
        check(distance > 3.0f && distance < 5.0f, "射线距离合理");
        check(world.bodyPosition(box).z < -9.0f, "静态盒位置稳定");
    }

    // 4. 距离约束：球被绳子拉住，不会掉到地面
    {
        ow::physics::BodyDesc anchor_desc{};
        anchor_desc.shape_.type_ = ow::physics::ShapeType::Box;
        anchor_desc.shape_.half_extent_ = glm::vec3(0.1f);
        anchor_desc.position_ = {5.0f, 4.0f, 0.0f};
        anchor_desc.dynamic_ = false;
        const ow::physics::BodyId anchor = world.createBody(anchor_desc, 3001);

        ow::physics::BodyDesc ball_desc{};
        ball_desc.shape_.type_ = ow::physics::ShapeType::Sphere;
        ball_desc.shape_.radius_ = 0.3f;
        ball_desc.position_ = {6.0f, 4.0f, 0.0f};
        const ow::physics::BodyId ball = world.createBody(ball_desc, 3002);

        ow::physics::JointDesc joint_desc{};
        joint_desc.type_ = ow::physics::JointDesc::Type::Distance;
        joint_desc.body_a_ = ball;
        joint_desc.body_b_ = anchor;
        joint_desc.anchor_a_ = {6.0f, 4.0f, 0.0f};
        joint_desc.anchor_b_ = {5.0f, 4.0f, 0.0f};
        joint_desc.min_distance_ = 0.0f;
        joint_desc.max_distance_ = 1.0f;
        const std::uint32_t joint = world.createJoint(joint_desc);
        check(joint != 0, "距离约束创建成功");

        for (int i = 0; i < 180; ++i) {
            world.step(1.0f / 60.0f);
        }
        const glm::vec3 position = world.bodyPosition(ball);
        const float distance = glm::length(position - glm::vec3{5.0f, 4.0f, 0.0f});
        check(distance <= 1.2f, "距离约束限制球与锚点的距离");
        check(position.y > 2.0f, "球没有掉到地面（被绳子拉住）");

        world.destroyJoint(joint);
        for (int i = 0; i < 120; ++i) {
            world.step(1.0f / 60.0f);
        }
        check(world.bodyPosition(ball).y < 1.0f, "解除约束后球落地");
    }

    // 5. 铰链约束：世界锚点 + 门板，创建后能正常步进
    {
        ow::physics::BodyDesc door_desc{};
        door_desc.shape_.type_ = ow::physics::ShapeType::Box;
        door_desc.shape_.half_extent_ = {0.5f, 1.0f, 0.05f};
        door_desc.position_ = {9.0f, 1.0f, 0.0f};
        const ow::physics::BodyId door = world.createBody(door_desc, 4001);

        ow::physics::JointDesc hinge{};
        hinge.type_ = ow::physics::JointDesc::Type::Hinge;
        hinge.body_a_ = door;
        hinge.anchor_a_ = {8.5f, 1.0f, 0.0f};
        hinge.anchor_b_ = {8.5f, 1.0f, 0.0f};
        hinge.axis_ = {0.0f, 1.0f, 0.0f};
        hinge.min_angle_degrees_ = -90.0f;
        hinge.max_angle_degrees_ = 90.0f;
        const std::uint32_t joint = world.createJoint(hinge);
        check(joint != 0, "铰链约束创建成功（世界锚点）");
        for (int i = 0; i < 60; ++i) {
            world.step(1.0f / 60.0f);
        }
        check(world.bodyPosition(door).y > 0.5f, "门板未坠落（铰链固定）");
        world.destroyJoint(joint);
    }

    // 6. 角色控制器：落地、移动
    {
        ow::physics::CharacterDesc desc{};
        desc.position_ = {12.0f, 3.0f, 0.0f};
        desc.radius_ = 0.35f;
        desc.height_ = 1.7f;
        auto character = world.createCharacter(desc);
        check(character != nullptr, "角色创建成功");

        character->setVelocity({0.0f, 0.0f, 0.0f});
        for (int i = 0; i < 180; ++i) {
            character->update(1.0f / 60.0f);
        }
        check(character->onGround(), "角色落地");
        check(near(character->position().y, 0.0f, 0.15f), "角色脚底贴地");

        const glm::vec3 start = character->position();
        character->setVelocity({2.0f, 0.0f, 0.0f});
        for (int i = 0; i < 60; ++i) {
            character->update(1.0f / 60.0f);
        }
        check(character->position().x > start.x + 1.0f, "角色水平移动");
        check(character->onGround(), "移动后仍在地面");

        character->requestJump(4.0f);
        character->update(1.0f / 60.0f);
        check(!character->onGround(), "跳跃后离地");
    }

    if (g_failures == 0) {
        std::printf("[OK] 物理世界全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
