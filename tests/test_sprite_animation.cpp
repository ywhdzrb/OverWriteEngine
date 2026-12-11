// 2D 精灵帧序列测试：循环取模、单次夹紧、边界与非法输入。

#include <ow/gfx/sprite_animation.hpp>

#include <cstdio>
#include <cmath>
#include <stdexcept>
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

std::vector<ow::gfx::SpriteFrame> makeFrames() {
    return {
        {.uv_ = {0.0f, 0.0f, 0.3f, 1.0f}, .duration_ = 0.1f},
        {.uv_ = {0.3f, 0.0f, 0.6f, 1.0f}, .duration_ = 0.2f},
        {.uv_ = {0.6f, 0.0f, 1.0f, 1.0f}, .duration_ = 0.3f},
    };
}

} // namespace

int main() {
    using namespace ow::gfx;
    try {
        SpriteAnimation loop(makeFrames(), true);
        check(loop.frameCount() == 3, "3 帧");
        check(std::abs(loop.duration() - 0.6f) < 1e-5f, "总时长 0.6s");
        check(loop.loop(), "循环模式");

        check(loop.frameIndex(0.0f) == 0, "t=0 第一帧");
        check(loop.frameIndex(0.05f) == 0, "t=0.05 第一帧");
        check(loop.frameIndex(0.15f) == 1, "t=0.15 第二帧");
        check(loop.frameIndex(0.35f) == 2, "t=0.35 第三帧");
        check(loop.frameIndex(-1.0f) == 0, "负时间按第一帧");
        check(loop.frameIndex(0.65f) == 0, "循环回绕到第一帧");
        check(loop.frameIndex(1.25f) == 0, "跨两轮回绕");
        check(loop.frameIndex(1.35f) == 1, "跨两轮进入第二帧");
        check(loop.uv(0.35f).x > 0.59f && loop.uv(0.35f).x < 0.61f, "UV 随帧变化");

        SpriteAnimation once(makeFrames(), false);
        check(!once.loop(), "单次模式");
        check(once.frameIndex(0.35f) == 2, "单次 t=0.35 第三帧");
        check(once.frameIndex(10.0f) == 2, "单次超时夹紧末帧");

        bool empty_threw = false;
        try {
            SpriteAnimation empty({}, true);
        } catch (const std::invalid_argument&) {
            empty_threw = true;
        }
        check(empty_threw, "空帧序列抛异常");

        bool duration_threw = false;
        try {
            SpriteAnimation bad({{.uv_ = {}, .duration_ = 0.0f}}, true);
        } catch (const std::invalid_argument&) {
            duration_threw = true;
        }
        check(duration_threw, "零时长抛异常");

        if (g_failures == 0) {
            std::printf("[OK] 精灵动画全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[FAIL] 精灵动画异常：%s\n", error.what());
        return 1;
    }
}
