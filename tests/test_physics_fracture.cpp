// 预碎裂破坏插件测试：碎块生成、径向冲量、矩阵同步、实体销毁回收。

#include <cmath>
#include <cstdio>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

#include "fracture_component.hpp"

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
    physics_fracture::FractureSystem system;

    const auto entity = scene.createEntity();
    scene::Entity* root = scene.getEntity(entity);
    root->transform().position_ = {0.0f, 2.0f, 0.0f};
    physics_fracture::FractureComponent fracture;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            for (int z = -1; z <= 1; ++z) {
                physics_fracture::PieceDesc piece;
                piece.offset_ = {static_cast<float>(x) * 0.52f,
                                 static_cast<float>(y) * 0.52f,
                                 static_cast<float>(z) * 0.52f};
                piece.half_extent_ = {0.24f, 0.24f, 0.24f};
                fracture.pieces_.push_back(piece);
            }
        }
    }
    fracture.impulse_scale_ = 0.8f;
    root->add<physics_fracture::FractureComponent>(std::move(fracture));

    const std::size_t initial_bodies = world.bodyCount();
    const std::size_t pieces = system.shatter(world, scene, entity, {0.0f, 2.0f, 0.0f}, 6.0f);
    check(pieces == 27, "碎裂生成 27 个刚体");
    check(world.bodyCount() == initial_bodies + 27, "World 刚体数量增加 27");
    auto* component = root->get<physics_fracture::FractureComponent>();
    check(component != nullptr && component->shattered_, "组件进入碎裂状态");
    check(system.shatter(world, scene, entity, {0.0f, 2.0f, 0.0f}, 6.0f) == 0,
          "重复碎裂无效果");

    for (int frame = 0; frame < 150; ++frame) {
        world.step(1.0f / 60.0f);
        system.update(world, scene);
    }
    check(component != nullptr && component->piece_matrices_.size() == 27,
          "输出 27 个碎块矩阵");
    bool all_finite = true;
    float min_x = 1e9f;
    float max_x = -1e9f;
    for (const glm::mat4& matrix : component->piece_matrices_) {
        all_finite = all_finite && finite(matrix);
        const float x = matrix[3].x;
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
    }
    check(all_finite, "碎块矩阵有限");
    check(max_x - min_x > 1.5f, "径向冲量使碎块散开");
    check(component->piece_matrices_[0][3].y < 2.0f, "碎块下落");

    scene.destroyEntity(entity);
    system.update(world, scene);
    check(system.bodyCount() == 0, "实体销毁后碎块刚体回收");
    check(world.bodyCount() == initial_bodies, "World 刚体数量恢复");

    if (g_failures == 0) {
        std::printf("[OK] 预碎裂破坏：生成/冲量/清理\n");
        return 0;
    }
    return 1;
}
