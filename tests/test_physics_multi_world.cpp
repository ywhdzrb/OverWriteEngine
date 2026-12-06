// 多个独立物理 World 的自检：刚体/查询/角色隔离、不同重力、并发 step、
// 单 World 销毁、全部销毁后重新创建、并发创建/销毁的全局注册引用计数。
// 纯 CPU（Jolt 物理），不依赖窗口/GPU。

#include <ow/physics/world.hpp>

#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float value, float expected, float tolerance = 0.15f) {
    return std::abs(value - expected) <= tolerance;
}

ow::physics::BodyDesc makeBall(const glm::vec3& position) {
    ow::physics::BodyDesc desc{};
    desc.shape_.type_ = ow::physics::ShapeType::Sphere;
    desc.shape_.radius_ = 0.5f;
    desc.position_ = position;
    desc.restitution_ = 0.0f;
    return desc;
}

ow::physics::BodyDesc makeStaticBox(const glm::vec3& position, const glm::vec3& half_extent) {
    ow::physics::BodyDesc desc{};
    desc.shape_.type_ = ow::physics::ShapeType::Box;
    desc.shape_.half_extent_ = half_extent;
    desc.position_ = position;
    desc.dynamic_ = false;
    return desc;
}

void stepFrames(ow::physics::World& world, int frames) {
    for (int i = 0; i < frames; ++i) {
        world.step(1.0f / 60.0f);
    }
}

} // namespace

int main() {
    using namespace ow::physics;

    // 1. 同时存在：不同重力、刚体与计数完全隔离
    {
        World a({.gravity_ = {0.0f, -9.81f, 0.0f},
                 .create_ground_plane_ = false,
                 .job_threads_ = 0});
        World b({.gravity_ = {0.0f, -20.0f, 0.0f},
                 .create_ground_plane_ = false,
                 .job_threads_ = 0});
        const BodyId ball_a = a.createBody(makeBall({0.0f, 100.0f, 0.0f}), 7001);
        const BodyId ball_b = b.createBody(makeBall({0.0f, 100.0f, 0.0f}), 7001);
        check(ball_a.valid() && ball_b.valid(), "两个 World 都能创建刚体");
        check(a.bodyCount() == 1 && b.bodyCount() == 1, "body 按 World 独立计数");
        check(a.findBody(7001) == ball_a && b.findBody(7001) == ball_b,
              "相同 user_data 在各 World 内独立反查");
        check(a.gravity().y == -9.81f && b.gravity().y == -20.0f, "重力互不影响");

        stepFrames(a, 120);
        stepFrames(b, 120);
        const float y_a = a.bodyPosition(ball_a).y;
        const float y_b = b.bodyPosition(ball_b).y;
        // 2 秒自由落体：半隐式欧拉比解析解多 0.5*g*dt*t，Jolt 默认线性阻尼
        // 会再减少约 2.5% 位移，用区间判断重力是否按各自 World 生效
        check(y_a < 100.0f - 18.5f && y_a > 100.0f - 20.0f, "World A 按自身重力下落");
        check(y_b < 100.0f - 38.0f && y_b > 100.0f - 41.0f, "World B 按自身重力下落");
        check(y_a > y_b + 10.0f, "两个 World 的刚体互不影响");

        // 在一个 World 里删 body 不影响另一个
        a.destroyBody(ball_a);
        check(a.bodyCount() == 0 && b.bodyCount() == 1, "删除 body 只影响所属 World");
        check(b.bodyPosition(ball_b).y < 100.0f, "另一个 World 的 body 仍然有效");
    }

    // 2. 查询隔离：A 的静态体在 B 的射线/重叠查询中不可见
    {
        World a({.create_ground_plane_ = false, .job_threads_ = 0});
        World b({.create_ground_plane_ = false, .job_threads_ = 0});
        (void)a.createBody(makeStaticBox({0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f}), 8001);

        check(a.overlapSphere({0.0f, 1.0f, 0.0f}, 1.5f), "World A 重叠查询命中自身静态体");
        check(!b.overlapSphere({0.0f, 1.0f, 0.0f}, 1.5f), "World B 看不到 A 的静态体");
        check(a.overlapBox({0.0f, 1.0f, 0.0f}, {0.5f, 0.5f, 0.5f},
                           glm::quat{1.0f, 0.0f, 0.0f, 0.0f}),
              "World A 盒查询命中");
        check(!b.overlapBox({0.0f, 1.0f, 0.0f}, {0.5f, 0.5f, 0.5f},
                            glm::quat{1.0f, 0.0f, 0.0f, 0.0f}),
              "World B 盒查询不命中");

        float distance = 0.0f;
        check(a.raycast({0.0f, 1.0f, 5.0f}, {0.0f, 1.0f, -5.0f}, distance),
              "World A 射线命中");
        check(!b.raycast({0.0f, 1.0f, 5.0f}, {0.0f, 1.0f, -5.0f}, distance),
              "World B 射线不命中 A 的静态体");

        const auto users_a = a.overlapBoxUsers({0.0f, 1.0f, 0.0f}, {2.0f, 2.0f, 2.0f},
                                                glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
        const auto users_b = b.overlapBoxUsers({0.0f, 1.0f, 0.0f}, {2.0f, 2.0f, 2.0f},
                                                glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
        check(users_a.size() == 1 && users_a[0] == 8001, "World A 用户列表命中");
        check(users_b.empty(), "World B 用户列表为空");
    }

    // 2b. 跨 World 句柄：即使 Jolt 数值相同也必须安全无操作
    {
        World a({.create_ground_plane_ = false, .job_threads_ = 0});
        World b({.create_ground_plane_ = false, .job_threads_ = 0});
        const BodyId body_a = a.createBody(makeBall({1.0f, 2.0f, 3.0f}), 8101);
        const BodyId body_b = b.createBody(makeBall({4.0f, 5.0f, 6.0f}), 8102);
        check(body_a.value_ == body_b.value_ && body_a.world_ != body_b.world_,
              "两个 World 的首个 body 数值碰撞但标签不同");
        check(a.findBody(8101) == body_a && b.findBody(8101) == BodyId{},
              "findBody 按 World 隔离");

        // 通过 A 读写 B 的句柄：全部无操作
        check(near(a.bodyPosition(body_b).y, 0.0f), "跨 World bodyPosition 返回默认值");
        check(near(a.bodyRotation(body_b).w, 1.0f), "跨 World bodyRotation 返回单位四元数");
        a.setBodyTransform(body_b, {9.0f, 9.0f, 9.0f}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f});
        a.addForce(body_b, {100.0f, 0.0f, 0.0f});
        a.addImpulse(body_b, {100.0f, 0.0f, 0.0f});
        a.setLinearVelocity(body_b, {50.0f, 0.0f, 0.0f});
        const glm::vec3 untouched = b.bodyPosition(body_b);
        check(near(untouched.x, 4.0f) && near(untouched.y, 5.0f) && near(untouched.z, 6.0f),
              "跨 World 写句柄不改变目标 body");

        // 跨 World 销毁/建约束：不能误删或误绑另一个 World 的 body
        a.destroyBody(body_b);
        check(b.bodyCount() == 1 && b.findBody(8102) == body_b,
              "跨 World destroyBody 不误删");
        JointDesc joint{};
        joint.type_ = JointDesc::Type::Distance;
        joint.body_a_ = body_b;
        joint.anchor_a_ = {4.0f, 5.0f, 6.0f};
        joint.anchor_b_ = {4.0f, 5.0f, 6.0f};
        check(a.createJoint(joint) == 0, "跨 World createJoint 拒绝");
        joint.body_a_ = body_a;
        joint.body_b_ = body_b;
        check(a.createJoint(joint) == 0, "跨 World 约束体 B 拒绝");

        // 同 World 正常销毁后，重复/失效句柄同样无操作
        b.destroyBody(body_b);
        check(b.bodyCount() == 0 && !b.findBody(8102).valid(), "同 World 正常销毁");
        b.destroyBody(body_b);
        check(b.bodyCount() == 0, "重复 destroyBody 安全");
        check(near(b.bodyPosition(body_b).y, 0.0f), "失效句柄访问返回默认值");
        b.setLinearVelocity(body_b, {1.0f, 0.0f, 0.0f});
        check(a.findBody(8101) == body_a && near(a.bodyPosition(body_a).y, 2.0f),
              "另一个 World 的 body 不受影响");
    }

    // 3. 角色隔离 + 单 World 销毁后另一个继续工作
    {
        World survivor({.job_threads_ = 0});
        auto survivor_character = survivor.createCharacter(
            CharacterDesc{.position_ = {0.0f, 3.0f, 0.0f}});
        check(survivor_character != nullptr, "survivor 角色创建成功");
        for (int i = 0; i < 120; ++i) {
            survivor_character->update(1.0f / 60.0f);
        }
        check(survivor_character->onGround(), "survivor 角色落地");

        {
            World temporary({.job_threads_ = 0});
            auto temporary_character = temporary.createCharacter(
                CharacterDesc{.position_ = {5.0f, 3.0f, 0.0f}});
            check(temporary_character != nullptr, "temporary 角色创建成功");
            for (int i = 0; i < 120; ++i) {
                temporary_character->update(1.0f / 60.0f);
            }
            check(temporary_character->onGround(), "temporary 角色落地");
            temporary_character->setVelocity({2.0f, 0.0f, 0.0f});
            for (int i = 0; i < 60; ++i) {
                temporary_character->update(1.0f / 60.0f);
            }
            check(temporary_character->position().x > 6.0f, "temporary 角色水平移动");
            check(near(survivor_character->position().x, 0.0f, 0.05f),
                  "temporary 角色移动不影响 survivor");
        } // temporary 与角色销毁，survivor 仍存活

        survivor_character->setVelocity({1.5f, 0.0f, 0.0f});
        for (int i = 0; i < 60; ++i) {
            survivor_character->update(1.0f / 60.0f);
        }
        check(survivor_character->position().x > 0.5f, "销毁一个 World 后另一个继续推进");
        check(survivor_character->onGround(), "survivor 仍在地面");
    }

    // 4. 全部 World 销毁后重新创建（全局注册可重复初始化）
    {
        World temporary({.create_ground_plane_ = false, .job_threads_ = 0});
        const BodyId ball = temporary.createBody(makeBall({0.0f, 5.0f, 0.0f}), 9001);
        stepFrames(temporary, 60);
        check(temporary.bodyPosition(ball).y < 4.5f, "销毁前 step 生效");
    }
    {
        World fresh({.create_ground_plane_ = false, .job_threads_ = 0});
        check(fresh.bodyCount() == 0, "全部销毁后可重新创建 World");
        const BodyId ball = fresh.createBody(makeBall({0.0f, 5.0f, 0.0f}), 9002);
        stepFrames(fresh, 60);
        check(fresh.findBody(9002) == ball && fresh.bodyPosition(ball).y < 4.5f,
              "重建后物理正常");
    }

    // 5. 两个 World 从不同线程并发 step
    {
        World a({.job_threads_ = 1});
        World b({.job_threads_ = 1});
        const BodyId ball_a = a.createBody(makeBall({0.0f, 3.0f, 0.0f}), 9101);
        const BodyId ball_b = b.createBody(makeBall({0.0f, 3.0f, 0.0f}), 9102);
        std::thread thread_a([&a] { stepFrames(a, 180); });
        std::thread thread_b([&b] { stepFrames(b, 180); });
        thread_a.join();
        thread_b.join();
        check(near(a.bodyPosition(ball_a).y, 0.5f, 0.12f), "并发 step：A 落地");
        check(near(b.bodyPosition(ball_b).y, 0.5f, 0.12f), "并发 step：B 落地");
        check(a.findBody(9101) == ball_a && a.findBody(9102) == BodyId{},
              "并发后 A 的 body 表未混入 B");
    }

    // 6. 多线程并发创建/销毁 World（全局注册引用计数必须线程安全）
    {
        constexpr int THREADS = 4;
        struct Result {
            bool created = false;
            float y = 100.0f;
        };
        std::vector<Result> results(THREADS);
        std::vector<std::thread> threads;
        threads.reserve(THREADS);
        for (int index = 0; index < THREADS; ++index) {
            threads.emplace_back([&results, index] {
                World world({.job_threads_ = 0});
                const BodyId ball =
                    world.createBody(makeBall({0.0f, 3.0f, 0.0f}), 9200U + index);
                stepFrames(world, 120);
                results[index].created = world.findBody(9200U + index) == ball;
                results[index].y = world.bodyPosition(ball).y;
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        bool all_ok = true;
        for (const Result& result : results) {
            all_ok = all_ok && result.created && near(result.y, 0.5f, 0.12f);
        }
        check(all_ok, "并发创建/销毁 World 全部正常");

        // 并发结束后全局状态仍然可用
        World after({.job_threads_ = 0});
        const BodyId ball = after.createBody(makeBall({0.0f, 2.0f, 0.0f}), 9300);
        stepFrames(after, 60);
        check(after.findBody(9300) == ball && after.bodyPosition(ball).y < 2.0f,
              "并发创建/销毁后新建 World 正常");
    }

    if (g_failures == 0) {
        std::printf("[OK] 多物理 World：隔离/并发/销毁重建\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
