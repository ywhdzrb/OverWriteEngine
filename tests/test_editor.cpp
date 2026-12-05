// 编辑器数学与撤销栈自检：屏幕射线、轴投影、平面交点、父空间换算、undo/redo。
// 运行方式：ctest --test-dir build -R test_editor --output-on-failure

#include <ow/editor/gizmo_math.hpp>
#include <ow/editor/undo_stack.hpp>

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

    // 6. 撤销栈基本语义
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

    // 7. undo 后 push 截断重做分支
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

    // 8. 容量限制（丢弃最旧）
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

    // 9. 空栈操作与 clear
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
