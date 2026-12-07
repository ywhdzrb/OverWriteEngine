// 场景实体层级测试：父子世界矩阵、防环、销毁解绑、序列化往返。纯 CPU。

#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool sameMatrix(const glm::mat4& left, const glm::mat4& right, float epsilon = 1e-4f) {
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (std::abs(left[column][row] - right[column][row]) > epsilon) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

int main() {
    using namespace ow;

    scene::Scene scene;
    const auto a = scene.createEntity();
    const auto b = scene.createEntity();
    const auto c = scene.createEntity();
    scene.getEntity(a)->transform().position_ = {2.0f, 0.0f, 0.0f};
    scene.getEntity(b)->transform().position_ = {1.0f, 0.0f, 0.0f};
    scene.getEntity(c)->transform().position_ = {0.0f, 1.0f, 0.0f};

    check(scene.setParent(b, a), "setParent 成功");
    check(scene.parentOf(b) == a, "parentOf");
    check(!scene.setParent(a, b), "防环拒绝");
    check(!scene.setParent(a, a), "自指拒绝");
    const life::Handle<scene::Entity> invalid{9999U, 0U};
    check(!scene.setParent(invalid, a) && !scene.setParent(b, invalid), "无效句柄拒绝");

    const glm::mat4 expected_b =
        scene.getEntity(a)->transform().matrix() * scene.getEntity(b)->transform().matrix();
    check(sameMatrix(scene.worldMatrix(b), expected_b), "一级世界矩阵");

    check(scene.setParent(c, b), "二级 setParent");
    const glm::mat4 expected_c = expected_b * scene.getEntity(c)->transform().matrix();
    check(sameMatrix(scene.worldMatrix(c), expected_c), "三级世界矩阵");

    // 父级旋转 + 非均匀缩放
    scene.getEntity(a)->transform().rotation_ =
        glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
    scene.getEntity(a)->transform().scale_ = {2.0f, 1.0f, 1.0f};
    const glm::mat4 expected_rot = scene.getEntity(a)->transform().matrix() *
                                   scene.getEntity(b)->transform().matrix() *
                                   scene.getEntity(c)->transform().matrix();
    check(sameMatrix(scene.worldMatrix(c), expected_rot), "父级旋转/缩放");

    // 解除父子关系
    scene.clearParent(c);
    check(!scene.parentOf(c).has_value() &&
              sameMatrix(scene.worldMatrix(c), scene.getEntity(c)->transform().matrix()),
          "clearParent 回到本地矩阵");

    // 销毁父级：子实体解绑，世界矩阵回本地
    check(scene.setParent(c, b), "重新挂到 b");
    scene.destroyEntity(b);
    scene.collect();
    check(!scene.parentOf(c).has_value(), "销毁父级后子解绑");
    check(sameMatrix(scene.worldMatrix(c), scene.getEntity(c)->transform().matrix()),
          "解绑后世界矩阵回本地");

    // 序列化往返：parent 关系与世界矩阵保持
    {
        const auto d = scene.createEntity();
        scene.getEntity(d)->transform().position_ = {3.0f, 0.0f, 0.0f};
        check(scene.setParent(d, a), "序列化前挂父级");
        const std::string json = scene::saveScene(scene);
        scene::Scene loaded;
        scene::loadScene(loaded, json);
        check(loaded.entityCount() == scene.entityCount(), "加载实体数");

        // 按位置定位 d 与 a
        life::Handle<scene::Entity> loaded_d{};
        life::Handle<scene::Entity> loaded_a{};
        loaded.forEachEntity([&](life::Handle<scene::Entity> handle,
                                const scene::Entity& entity) {
            if (entity.transform().position_ == glm::vec3(3.0f, 0.0f, 0.0f)) {
                loaded_d = handle;
            } else if (entity.transform().position_ == glm::vec3(2.0f, 0.0f, 0.0f)) {
                loaded_a = handle;
            }
        });
        check(loaded.parentOf(loaded_d) == loaded_a, "父级关系往返");
        check(sameMatrix(loaded.worldMatrix(loaded_d),
                         scene.worldMatrix(d), 1e-3f),
              "父子世界矩阵往返");
        loaded.clear();
        check(loaded.entityCount() == 0, "clear 清空层级");
    }

    if (g_failures == 0) {
        std::printf("[OK] 场景层级：世界矩阵/防环/销毁解绑/序列化\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
