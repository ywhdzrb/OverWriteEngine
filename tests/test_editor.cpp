// 编辑器数学与撤销栈自检：屏幕射线、轴投影、平面交点、父空间换算、undo/redo。
// 运行方式：ctest --test-dir build -R test_editor --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/editor/gizmo_math.hpp>
#include <ow/editor/selection.hpp>
#include <ow/editor/undo_stack.hpp>
#include <ow/gfx/material.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

bool near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

} // namespace

int main() {
    using namespace ow::editor;

    // 0. 旋转/缩放 gizmo 数学
    {
        // 右手系绕 +Y：+X → -Z 为 +90°
        check(near(rotationAngleOnAxis(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f),
                                       glm::vec3(1.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 0.0f, -1.0f)),
                   glm::half_pi<float>()),
              "绕 +Y 从 +X 到 -Z 为 +90°");
        // 右手系绕 +X：+Y → +Z 为 +90°
        check(near(rotationAngleOnAxis(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f),
                                       glm::vec3(0.0f, 0.0f, 1.0f)),
                   glm::half_pi<float>()),
              "绕 +X 从 +Y 到 +Z 为 +90°");
        // 反向轴给负角
        check(near(rotationAngleOnAxis(glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f),
                                       glm::vec3(1.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 0.0f, -1.0f)),
                   -glm::half_pi<float>()),
              "绕 -Y 同方向为 -90°");
        // 同一点返回 0
        check(near(rotationAngleOnAxis(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f),
                                       glm::vec3(1.0f, 0.0f, 0.0f),
                                       glm::vec3(1.0f, 0.0f, 0.0f)),
                   0.0f),
              "同一点旋转角为 0");
        // 轴向上的偏移被忽略（投影到垂直平面）
        check(near(rotationAngleOnAxis(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f),
                                       glm::vec3(1.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 5.0f, -1.0f)),
                   glm::half_pi<float>()),
              "沿轴偏移不影响旋转角");

        // 缩放因子：拖拽 5、手柄长 10 → 1.5；下限 0.01
        check(near(scaleFactorAlongAxis(5.0f, 10.0f), 1.5f), "缩放因子 1+5/10=1.5");
        check(near(scaleFactorAlongAxis(0.0f, 10.0f), 1.0f), "无拖拽缩放因子 1");
        check(near(scaleFactorAlongAxis(-20.0f, 10.0f), 0.01f), "缩放因子下限 0.01");
        check(near(scaleFactorAlongAxis(5.0f, 0.0f), 1.0f), "零参考长度缩放因子 1");

        // 圆环拾取：单位投影下圆环半径 0.5 → 屏幕半径 25px（视口 100x100）
        const glm::mat4 identity(1.0f);
        const glm::vec2 viewport(100.0f, 100.0f);
        check(near(distanceToRotationRing(glm::vec2(75.0f, 50.0f), identity, glm::vec3(0.0f),
                                          glm::vec3(0.0f, 0.0f, 1.0f), 0.5f, viewport, 128),
                   0.0f, 0.5f),
              "鼠标在圆环上距离约 0");
        check(near(distanceToRotationRing(glm::vec2(50.0f, 50.0f), identity, glm::vec3(0.0f),
                                          glm::vec3(0.0f, 0.0f, 1.0f), 0.5f, viewport, 128),
                   25.0f, 1.0f),
              "鼠标在圆心距离约半径");
        check(near(distanceToRotationRing(glm::vec2(50.0f, 25.0f), identity, glm::vec3(0.0f),
                                          glm::vec3(0.0f, 0.0f, 1.0f), 0.5f, viewport, 128),
                   0.0f, 0.5f),
              "圆环上端屏幕点距离约 0");
    }

    // 0.5 多选集合：单选/切换/主选中回退/失效清理
    {
        ow::editor::Selection selection;
        const ow::life::Handle<ow::scene::Entity> a{1, 1};
        const ow::life::Handle<ow::scene::Entity> b{2, 1};
        const ow::life::Handle<ow::scene::Entity> c{3, 1};
        check(selection.empty() && !selection.primary().has_value(), "初始空选择");
        selection.select(a);
        check(selection.size() == 1 && selection.contains(a) && selection.primary() == a,
              "单选");
        selection.toggle(b);
        check(selection.size() == 2 && selection.contains(a) && selection.contains(b) &&
                  selection.primary() == b,
              "Ctrl 加入多选");
        selection.toggle(a);
        check(selection.size() == 1 && !selection.contains(a) && selection.primary() == b,
              "移除非主选中不影响主选中");
        selection.toggle(b);
        check(selection.empty() && !selection.primary().has_value(),
              "移除主选中后回退为空");
        selection.select(a);
        selection.toggle(b);
        selection.toggle(c);
        check(selection.primary() == c, "主选中为最后加入");
        selection.toggle(c);
        check(selection.primary() == b, "移除主选中回退到最后一项");
        selection.select(a);
        selection.toggle(b);
        selection.toggle(c);
        selection.prune([&](ow::life::Handle<ow::scene::Entity> handle) { return handle == b; });
        check(selection.size() == 1 && selection.contains(b) && selection.primary() == b,
              "失效清理保留存活成员");
        selection.prune([](ow::life::Handle<ow::scene::Entity>) { return false; });
        check(selection.empty() && !selection.primary().has_value(), "全部失效清空");
    }

    // 1. 屏幕射线：相机在 (0,0,5) 看向原点
    {
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f),
                                           glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 projection =
            glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
        const glm::mat4 inverse = glm::inverse(projection * view);
        const Ray center = screenRay(inverse, 0.0f, 0.0f);
        check(near(center.direction_, glm::vec3(0.0f, 0.0f, -1.0f), 1e-3f),
              "屏幕中心射线朝前");
        check(center.origin_.z < 5.0f, "射线起点在近平面");
        // GLM 投影按 OpenGL 约定输出 NDC（y 向上）；鼠标 NDC 转换需 y 翻转
        const Ray corner = screenRay(inverse, 0.9f, 0.9f);
        check(corner.direction_.x > 0.0f && corner.direction_.y > 0.0f,
              "NDC 右上角射线方向（GLM y 向上）");
        check(near(glm::length(corner.direction_), 1.0f, 1e-4f), "射线方向为单位向量");
    }

    // 2. 射线与平面交点
    {
        Ray ray;
        ray.origin_ = {0.0f, 1.0f, 0.0f};
        ray.direction_ = {0.0f, -1.0f, 0.0f};
        glm::vec3 hit(1.0f);
        check(rayPlaneIntersection(ray, glm::vec3(0.0f, 1.0f, 0.0f),
                                   glm::vec3(0.0f), hit),
              "射线与 y=0 平面相交");
        check(near(hit, glm::vec3(0.0f)), "交点坐标正确");
        // 背向平面：射线朝上，平面在下方 → 不相交
        ray.direction_ = {0.0f, 1.0f, 0.0f};
        check(!rayPlaneIntersection(ray, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f), hit),
              "背面射线不相交");
        // 平行射线
        ray.direction_ = {1.0f, 0.0f, 0.0f};
        check(!rayPlaneIntersection(ray, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f), hit),
              "平行射线不相交");
    }

    // 3. 射线与轴最近点
    {
        Ray ray;
        ray.origin_ = {5.0f, 1.0f, 0.0f};
        ray.direction_ = {0.0f, -1.0f, 0.0f};
        float t = 0.0f;
        check(rayClosestPointOnAxis(ray, glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), t),
              "轴投影求解成功");
        check(near(t, 5.0f), "轴参数为 5");

        // 平行轴：射线方向与轴平行 → 无解
        ray.direction_ = {1.0f, 0.0f, 0.0f};
        check(!rayClosestPointOnAxis(ray, glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), t),
              "射线与轴平行时无解");
    }

    // 4. 轴向拖拽位移
    {
        Ray start;
        start.origin_ = {5.0f, 1.0f, 0.0f};
        start.direction_ = {0.0f, -1.0f, 0.0f};
        Ray current;
        current.origin_ = {7.0f, 1.0f, 0.0f};
        current.direction_ = {0.0f, -1.0f, 0.0f};
        check(near(axisDragDelta(start, current, glm::vec3(0.0f),
                                 glm::vec3(1.0f, 0.0f, 0.0f)),
                   2.0f),
              "轴向拖拽位移");
        // 反向拖拽
        check(near(axisDragDelta(current, start, glm::vec3(0.0f),
                                 glm::vec3(1.0f, 0.0f, 0.0f)),
                   -2.0f),
              "反向拖拽为负");
    }

    // 5. 父空间换算（旋转 90° + 缩放 2）
    {
        const glm::mat4 parent = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 0.0f)) *
                                 glm::rotate(glm::mat4(1.0f), glm::radians(90.0f),
                                             glm::vec3(0.0f, 1.0f, 0.0f)) *
                                 glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));
        const glm::vec3 local_delta =
            worldDeltaToLocal(parent, glm::vec3(0.0f, 0.0f, -2.0f));
        check(near(local_delta, glm::vec3(1.0f, 0.0f, 0.0f)), "世界位移转局部（旋转+缩放）");
        check(near(worldPositionToLocal(parent, glm::vec3(10.0f, 0.0f, 0.0f)),
                   glm::vec3(0.0f)),
              "世界坐标转局部原点");
        check(near(localPositionToWorld(parent, glm::vec3(1.0f, 0.0f, 0.0f)),
                   glm::vec3(10.0f, 0.0f, -2.0f)),
              "局部坐标转世界");
    }

    // 6. 世界投影与屏幕空间轴选择
    {
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f),
                                           glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 projection =
            glm::perspective(glm::radians(60.0f), 800.0f / 600.0f, 0.1f, 100.0f);
        const glm::mat4 view_projection = projection * view;
        glm::vec2 screen(0.0f);
        check(projectToViewport(view_projection, glm::vec3(0.0f), {800.0f, 600.0f}, screen),
              "世界原点可投影");
        check(near(screen.x, 400.0f, 1.0f) && near(screen.y, 300.0f, 1.0f),
              "世界原点投影到屏幕中心");
        glm::vec2 right_screen(0.0f);
        check(projectToViewport(view_projection, glm::vec3(1.0f, 0.0f, 0.0f),
                                {800.0f, 600.0f}, right_screen),
              "右侧点可投影");
        check(right_screen.x > 400.0f, "右侧点在屏幕中心右侧");
        glm::vec2 behind(0.0f);
        check(!projectToViewport(view_projection, glm::vec3(0.0f, 0.0f, 10.0f),
                                 {800.0f, 600.0f}, behind),
              "相机后方点不可投影");
    }

    // 7. 屏幕线段距离与轴选择
    {
        check(near(distanceToSegment({0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}), 1.0f),
              "点到线段垂直距离");
        check(near(distanceToSegment({2.0f, 0.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}), 1.0f),
              "端外点距离");

        const glm::vec2 origin(400.0f, 300.0f);
        const std::array<glm::vec2, 3> ends = {glm::vec2(500.0f, 300.0f),
                                               glm::vec2(400.0f, 200.0f),
                                               glm::vec2(350.0f, 350.0f)};
        check(pickAxis({450.0f, 300.0f}, origin, ends, 12.0f) == 0, "靠近 X 轴选中 X");
        check(pickAxis({400.0f, 210.0f}, origin, ends, 12.0f) == 1, "靠近 Y 轴选中 Y");
        check(pickAxis({355.0f, 345.0f}, origin, ends, 12.0f) == 2, "靠近 Z 轴选中 Z");
        check(pickAxis({450.0f, 250.0f}, origin, ends, 12.0f) == -1, "远离所有轴不选中");
        check(pickAxis({420.0f, 305.0f}, origin, ends, 12.0f) == 0, "阈值内选中最近轴");
    }

    // 8. AssetManager 枚举（资源浏览器基础）
    {
        ow::asset::AssetManager assets;
        const auto material = std::make_shared<ow::gfx::Material>();
        assets.add("mat_a", material);
        assets.add("value", std::make_shared<int>(42));
        int count = 0;
        bool saw_material = false;
        bool saw_int = false;
        assets.forEach([&](const std::string& name, const std::type_index& type,
                           const std::shared_ptr<void>& asset) {
            ++count;
            if (name == "mat_a" && type == typeid(ow::gfx::Material)) {
                saw_material = true;
            }
            if (name == "value" && type == typeid(int)) {
                saw_int = *std::static_pointer_cast<int>(asset) == 42;
            }
        });
        check(count == 2, "资产枚举数量");
        check(saw_material && saw_int, "资产枚举名称/类型/值");
    }

    // 9. 撤销栈基本语义
    {
        UndoStack stack;
        check(!stack.canUndo() && !stack.canRedo(), "初始空栈");
        int value = 0;
        stack.push("加一", [&value] { value -= 1; }, [&value] { value += 1; });
        check(stack.canUndo() && !stack.canRedo(), "push 后可撤销");
        value += 1;  // 调用方先执行操作
        stack.undo();
        check(value == 0, "undo 执行");
        check(stack.canRedo(), "undo 后可重做");
        stack.redo();
        check(value == 1, "redo 执行");
        check(stack.undoCount() == 1 && stack.redoCount() == 0, "计数正确");
        check(stack.undoName() == "加一", "操作名查询");
        check(stack.undoName() == "加一" && stack.redoName().empty(), "重做名为空");
    }

    // 9.5 多选批量撤销：一次撤销/重做恢复全部实体变换
    {
        std::vector<glm::vec3> positions = {{0.0f, 0.0f, 0.0f},
                                            {1.0f, 0.0f, 0.0f},
                                            {2.0f, 0.0f, 0.0f}};
        const std::vector<glm::vec3> starts = positions;
        const std::vector<glm::vec3> finals = {{5.0f, 0.0f, 0.0f},
                                               {6.0f, 0.0f, 0.0f},
                                               {7.0f, 0.0f, 0.0f}};
        UndoStack stack;
        stack.push("移动 3 个实体", [&positions, starts] { positions = starts; },
                   [&positions, finals] { positions = finals; });
        positions = finals;
        stack.undo();
        check(positions == starts, "批量撤销恢复全部实体");
        stack.redo();
        check(positions == finals, "批量重做恢复全部实体");
    }

    // 10. undo 后 push 截断重做分支
    {
        UndoStack stack;
        int value = 0;
        stack.push("A", [&value] { value = 0; }, [&value] { value = 1; });
        value = 1;
        stack.undo();
        check(stack.canRedo(), "undo 后有重做分支");
        stack.push("B", [&value] { value = 0; }, [&value] { value = 2; });
        check(!stack.canRedo(), "push 后重做分支被截断");
        check(stack.undoCount() == 1, "撤销后新分支替换旧历史");
    }

    // 11. 容量限制（丢弃最旧）
    {
        UndoStack stack;
        stack.setCapacity(2);
        int value = 0;
        for (int i = 1; i <= 3; ++i) {
            stack.push("op" + std::to_string(i), [&value] { value = 0; },
                       [&value, i] { value = i; });
        }
        check(stack.undoCount() == 2, "容量限制后的撤销计数");
        stack.undo();
        stack.undo();
        check(!stack.canUndo(), "两次撤销后到底");
        // 再 push 一个：确认可继续
        stack.push("new", [&value] { value = 0; }, [&value] { value = 9; });
        check(stack.undoCount() == 1, "容量满后继续 push");
    }

    // 12. 空栈操作与 clear
    {
        UndoStack stack;
        stack.undo();
        stack.redo();
        check(!stack.canUndo() && !stack.canRedo(), "空栈操作不崩溃");
        stack.push("x", [] {}, [] {});
        stack.clear();
        check(!stack.canUndo() && !stack.canRedo(), "clear 清空历史");
    }

    if (g_failures == 0) {
        std::printf("[OK] editor 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
