// 形态键播放器测试：时间推进、循环/非循环、seek、停止与非法输入。

#include <ow/anim/morph_clip.hpp>
#include <ow/anim/morph_player.hpp>

#include <cmath>
#include <cstdio>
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

ow::anim::MorphClip makeLinearClip(bool loop) {
    // 两个 target：t=0 权重 {0,1}，t=1 权重 {1,0}
    return ow::anim::MorphClip("Test", 1.0f, loop, 2, {0.0f, 1.0f},
                               {{0.0f, 1.0f}, {1.0f, 0.0f}},
                               ow::anim::MorphInterpolation::Linear);
}

} // namespace

int main() {
    using namespace ow::anim;

    // 播放推进 + 线性采样
    {
        const MorphClip clip = makeLinearClip(true);
        MorphPlayer player;
        player.play(&clip);
        check(player.playing() && player.targetCount() == 2, "播放状态与目标数");
        player.update(0.25f);
        float weights[2] = {-1.0f, -1.0f};
        player.sampleInto(std::span<float>(weights, 2));
        check(std::abs(player.time() - 0.25f) < 1e-5f, "时间累计");
        check(std::abs(weights[0] - 0.25f) < 1e-5f &&
                  std::abs(weights[1] - 0.75f) < 1e-5f,
              "t=0.25 线性采样");
    }

    // 循环回绕
    {
        const MorphClip clip = makeLinearClip(true);
        MorphPlayer player;
        player.play(&clip);
        player.update(0.75f);
        player.update(0.5f);  // 1.25 → 0.25
        check(std::abs(player.time() - 0.25f) < 1e-5f, "循环剪辑时间取模");
        float weights[2];
        player.sampleInto(std::span<float>(weights, 2));
        check(std::abs(weights[0] - 0.25f) < 1e-5f, "循环回绕后采样");
    }

    // 非循环：到末帧停止
    {
        const MorphClip clip = makeLinearClip(false);
        MorphPlayer player;
        player.play(&clip);
        player.update(2.0f);
        check(!player.playing(), "非循环剪辑到末端停止");
        check(std::abs(player.time() - 1.0f) < 1e-5f, "停止时间夹到 duration");
        float weights[2];
        player.sampleInto(std::span<float>(weights, 2));
        check(std::abs(weights[0] - 1.0f) < 1e-5f, "停止后保留末帧权重");
    }

    // seek：循环不夹取，非循环夹取
    {
        const MorphClip loop_clip = makeLinearClip(true);
        MorphPlayer player;
        player.play(&loop_clip);
        player.seek(0.5f);
        float weights[2];
        player.sampleInto(std::span<float>(weights, 2));
        check(std::abs(weights[0] - 0.5f) < 1e-5f, "seek 到 0.5");
        player.seek(-0.25f);  // 循环剪辑负时间取模到 0.75
        player.sampleInto(std::span<float>(weights, 2));
        check(std::abs(weights[0] - 0.75f) < 1e-5f, "循环 seek 负时间取模");

        const MorphClip once_clip = makeLinearClip(false);
        player.play(&once_clip);
        player.seek(3.0f);
        check(std::abs(player.time() - 1.0f) < 1e-5f, "非循环 seek 夹到末端");
    }

    // stop 清空；输出小于目标数时只填前几项
    {
        const MorphClip clip = makeLinearClip(true);
        MorphPlayer player;
        player.play(&clip);
        player.update(0.5f);
        float one[1] = {9.0f};
        player.sampleInto(std::span<float>(one, 1));
        check(std::abs(one[0] - 0.5f) < 1e-5f, "部分输出采样首目标");
        player.stop();
        check(!player.playing() && player.clip() == nullptr, "停止清空剪辑");
        float cleared[2] = {9.0f, 9.0f};
        player.sampleInto(std::span<float>(cleared, 2));
        check(cleared[0] == 0.0f && cleared[1] == 0.0f, "停止后采样清零");
    }

    // 非法输入与空操作
    {
        MorphPlayer player;
        try {
            player.play(nullptr);
            check(false, "空剪辑应抛异常");
        } catch (const std::invalid_argument&) {
            check(true, "空剪辑应抛异常");
        }
        player.update(0.1f);  // 无剪辑：无动作
        check(!player.playing() && player.time() == 0.0f, "无剪辑更新无动作");
        try {
            const MorphClip empty("Empty", 1.0f, true, 0, {0.0f}, {{}});
            player.play(&empty);
            check(false, "零目标剪辑应抛异常");
        } catch (const std::invalid_argument&) {
            check(true, "零目标剪辑应抛异常");
        }
    }

    if (g_failures == 0) {
        std::printf("[OK] 形态键播放器全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
