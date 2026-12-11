// 水面查询与角色游泳 API 测试：isUnderwater 判定、零重力上浮、恢复重力下沉。

#include <ow/physics/world.hpp>

#include "water_component.hpp"

#include <cmath>
#include <cstdio>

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

} // namespace

int main() {
    using namespace ow;

    water_plugin::Water water;
    water.surface_height_ = 2.0f;
    water.spawn_center_ = {2.0f, 0.0f, 5.0f};
    water.boundary_extent_ = 1.5f;
    check(water_plugin::isUnderwater(water, {2.0f, 1.0f, 5.0f}), "水面下中心点");
    check(!water_plugin::isUnderwater(water, {2.0f, 2.5f, 5.0f}), "水面上方点");
    check(!water_plugin::isUnderwater(water, {5.0f, 1.0f, 5.0f}), "水平范围外");
    check(water_plugin::isUnderwater(water, {2.0f, 2.4f, 5.0f}, 0.5f),
          "margin 扩大水面高度");

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = true;
    world_desc.job_threads_ = 0;
    physics::World world(world_desc);
    physics::CharacterDesc desc{};
    desc.position_ = {0.0f, 1.0f, 0.0f};
    const std::unique_ptr<physics::Character> character = world.createCharacter(desc);
    check(character != nullptr, "角色创建");

    const float start = character->position().y;
    character->setGravityScale(0.0f);
    for (int frame = 0; frame < 30; ++frame) {
        character->setVelocity({0.0f, 0.0f, 0.0f});
        character->setVerticalVelocity(2.0f);
        character->update(1.0f / 60.0f);
    }
    const float risen = character->position().y;
    check(risen > start + 0.5f, "零重力 + 垂直速度上浮");

    character->setGravityScale(1.0f);
    for (int frame = 0; frame < 60; ++frame) {
        character->setVelocity({0.0f, 0.0f, 0.0f});
        character->update(1.0f / 60.0f);
    }
    check(character->position().y < risen - 0.3f, "恢复重力后下沉");

    if (g_failures == 0) {
        std::printf("[OK] 水面查询与角色游泳全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
