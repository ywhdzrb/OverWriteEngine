// 编辑器框选测试：屏幕矩形内的实体选择、additive 追加、隐藏与相机后方过滤。

#include <ow/editor/selection.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>

#include <cmath>
#include <cstdio>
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

} // namespace

int main() {
    using namespace ow;

    scene::Scene scene;
    const auto a = scene.createEntity();
    scene.getEntity(a)->transform().position_ = {-1.0f, 0.0f, 0.0f};
    const auto b = scene.createEntity();
    scene.getEntity(b)->transform().position_ = {0.0f, 0.0f, 0.0f};
    const auto c = scene.createEntity();
    scene.getEntity(c)->transform().position_ = {1.0f, 0.0f, 0.0f};
    const auto behind = scene.createEntity();
    scene.getEntity(behind)->transform().position_ = {0.0f, 0.0f, 10.0f};

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 100.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});
    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
    const glm::vec2 viewport{100.0f, 100.0f};

    const auto screenOf = [&](const glm::vec3& world) {
        const glm::vec4 clip = view_projection * glm::vec4(world, 1.0f);
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        return glm::vec2((ndc.x * 0.5f + 0.5f) * viewport.x,
                         (1.0f - (ndc.y * 0.5f + 0.5f)) * viewport.y);
    };
    std::printf("[INFO] A=%.1f,%.1f B=%.1f,%.1f C=%.1f,%.1f\n",
                screenOf({-1.0f, 0.0f, 0.0f}).x, screenOf({-1.0f, 0.0f, 0.0f}).y,
                screenOf({0.0f, 0.0f, 0.0f}).x, screenOf({0.0f, 0.0f, 0.0f}).y,
                screenOf({1.0f, 0.0f, 0.0f}).x, screenOf({1.0f, 0.0f, 0.0f}).y);

    // 全屏框选：相机后方实体不参与
    editor::Selection selection;
    editor::boxSelect(scene, view_projection, {0.0f, 0.0f}, viewport, viewport,
                      selection);
    check(selection.size() == 3, "全屏框选 3 个可见实体");
    check(!selection.contains(behind), "相机后方实体不选中");

    // 只框选 B（中心小矩形）
    const glm::vec2 center = screenOf({0.0f, 0.0f, 0.0f});
    editor::boxSelect(scene, view_projection, center - glm::vec2(5.0f),
                      center + glm::vec2(5.0f), viewport, selection);
    check(selection.size() == 1 && selection.contains(b), "小矩形只选中中心实体");

    // 顺序交换的 min/max 同样有效
    editor::boxSelect(scene, view_projection, center + glm::vec2(5.0f),
                      center - glm::vec2(5.0f), viewport, selection);
    check(selection.size() == 1 && selection.contains(b), "矩形端点顺序无关");

    // additive 追加不取消已有选择
    selection.clear();
    selection.add(a);
    editor::boxSelect(scene, view_projection, screenOf({1.0f, 0.0f, 0.0f}) -
                          glm::vec2(5.0f),
                      screenOf({1.0f, 0.0f, 0.0f}) + glm::vec2(5.0f), viewport,
                      selection, /*additive=*/true);
    check(selection.size() == 2 && selection.contains(a) && selection.contains(c),
          "additive 追加保留旧选择");

    // 空矩形不选中
    editor::boxSelect(scene, view_projection, {50.0f, 50.0f}, {50.0f, 50.0f}, viewport,
                      selection);
    check(selection.empty(), "零面积矩形清空选择");

    // 隐藏实体不参与
    scene.getEntity(b)->setVisible(false);
    editor::boxSelect(scene, view_projection, {0.0f, 0.0f}, viewport, viewport,
                      selection);
    check(selection.size() == 2 && !selection.contains(b), "隐藏实体不参与框选");
    scene.getEntity(b)->setVisible(true);

    // 父实体移动带动子实体屏幕位置
    const auto parent = scene.createEntity();
    scene.getEntity(parent)->transform().position_ = {0.0f, 0.0f, 0.0f};
    const auto child = scene.createEntity();
    scene.getEntity(child)->transform().position_ = {1.0f, 0.0f, 0.0f};
    scene.setParent(child, parent);
    scene.getEntity(parent)->transform().position_ = {-1.0f, 0.0f, 0.0f};
    // child 世界位置 = parent 平移 (-1) + child 相对 (1) = (0,0,0)
    const glm::vec2 child_screen = screenOf({0.0f, 0.0f, 0.0f});
    editor::boxSelect(scene, view_projection, child_screen - glm::vec2(5.0f),
                      child_screen + glm::vec2(5.0f), viewport, selection);
    check(selection.contains(child), "框选使用世界矩阵（父级层级）");

    // 变换根集合：父子同时选中时只保留祖先前缀，避免批量变换重复应用
    {
        scene::Scene hierarchy;
        const auto root = hierarchy.createEntity();
        const auto middle = hierarchy.createEntity();
        const auto leaf = hierarchy.createEntity();
        const auto other = hierarchy.createEntity();
        hierarchy.setParent(middle, root);
        hierarchy.setParent(leaf, middle);
        editor::Selection hierarchy_selection;
        hierarchy_selection.add(root);
        hierarchy_selection.add(middle);
        hierarchy_selection.add(leaf);
        hierarchy_selection.add(other);
        const auto roots = editor::selectionRoots(hierarchy, hierarchy_selection);
        check(roots.size() == 2 && roots[0] == root && roots[1] == other,
              "父子孙同时选中只保留根");

        hierarchy_selection.clear();
        hierarchy_selection.add(middle);
        hierarchy_selection.add(leaf);
        const auto sub_roots = editor::selectionRoots(hierarchy, hierarchy_selection);
        check(sub_roots.size() == 1 && sub_roots[0] == middle, "子级选中过滤后代");

        hierarchy_selection.clear();
        hierarchy_selection.add(leaf);
        const auto leaf_roots = editor::selectionRoots(hierarchy, hierarchy_selection);
        check(leaf_roots.size() == 1 && leaf_roots[0] == leaf, "单节点保持自身");

        hierarchy_selection.clear();
        check(editor::selectionRoots(hierarchy, hierarchy_selection).empty(),
              "空选择返回空");
    }

    if (g_failures == 0) {
        std::printf("[OK] 编辑器框选全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
