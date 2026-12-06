// 地形碰撞测试：gfx::Terrain 高度图 → Jolt HeightField，球体落在 Terrain.heightAt 上，
// 并用 raycast 验证碰撞面高度。
// 运行方式：ctest --test-dir build -R test_terrain_collision --output-on-failure

#include <cmath>
#include <cstdio>
#include <vector>

#include "ow/gfx/terrain.hpp"
#include "ow/physics/terrain_collision.hpp"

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

bool approx(float value, float expected, float tolerance) {
    return std::abs(value - expected) <= tolerance;
}

void stepFrames(ow::physics::World& world, int frames) {
    for (int i = 0; i < frames; ++i) {
        world.step(1.0f / 60.0f);
    }
}

} // namespace

int main() {
    using namespace ow;

    // 平坦高度 1.5，尺寸 32m，65×65 采样；关闭默认地面，确保球只能落在地形上
    constexpr std::uint32_t kResolution = 65;
    constexpr float kSize = 32.0f;
    constexpr float kHeight = 1.5f;
    std::vector<float> heights(static_cast<std::size_t>(kResolution) * kResolution, kHeight);
    gfx::Terrain terrain(kResolution, kSize, heights);
    check(approx(terrain.heightAt(0.0f, 0.0f), kHeight, 1e-5f), "Terrain 高度采样");
    check(terrain.heights().size() ==
                  static_cast<std::size_t>(kResolution) * kResolution &&
              approx(terrain.heights().front(), kHeight, 1e-5f),
          "Terrain heights 访问器");

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = false;
    physics::World world(world_desc);
    // Jolt HeightField 至少需要 3×3 采样；非法尺寸必须拒绝而不是回退默认 Box
    gfx::Terrain tiny(2, 1.0f, std::vector<float>(4, 0.0f));
    check(!physics::createTerrainBody(world, tiny).valid(), "过小 Terrain 拒绝 HeightField");
    const physics::BodyId terrain_body = physics::createTerrainBody(world, terrain);
    check(terrain_body.valid(), "Terrain → Jolt HeightField 刚体创建");

    physics::BodyDesc ball{};
    ball.shape_.type_ = physics::ShapeType::Sphere;
    ball.shape_.radius_ = 0.5f;
    ball.position_ = {0.0f, kHeight + 5.0f, 0.0f};
    const physics::BodyId ball_body = world.createBody(ball);
    check(ball_body.valid(), "球体创建");
    stepFrames(world, 180);
    const glm::vec3 position = world.bodyPosition(ball_body);
    std::printf("[INFO] Terrain 球体落点 y=%.3f（期望 %.3f）\n", position.y,
                kHeight + 0.5f);
    check(approx(position.y, kHeight + 0.5f, 0.25f), "球体落在 Terrain 高度上");
    check(std::abs(position.x) < 0.5f && std::abs(position.z) < 0.5f, "球体水平位置稳定");

    world.destroyBody(ball_body);
    float ray_distance = 0.0f;
    const bool hit = world.raycast({0.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, ray_distance);
    check(hit && approx(ray_distance, 10.0f - kHeight, 0.3f), "raycast 命中地形高度");

    world.destroyBody(terrain_body);

    if (g_failures == 0) {
        std::printf("[OK] 地形碰撞测试通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项\n", g_failures);
    return 1;
}
