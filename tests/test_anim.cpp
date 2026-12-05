// 骨骼动画核心自检：拓扑校验、采样与循环语义、姿态混合、蒙皮矩阵、交叉淡化。
// 运行方式：ctest --test-dir build -R test_anim --output-on-failure

#include <ow/anim/animator.hpp>
#include <ow/anim/clip.hpp>
#include <ow/anim/root_motion.hpp>
#include <ow/anim/skeleton.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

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

ow::anim::AnimationClip constantTranslationClip(float x, float duration, bool loop) {
    std::vector<ow::anim::BoneChannels> channels(1);
    ow::anim::VectorChannel track;
    track.times_ = {0.0f};
    track.values_ = {glm::vec3(x, 0.0f, 0.0f)};
    channels[0].translation_ = std::move(track);
    return ow::anim::AnimationClip("constant", duration, std::move(channels), loop);
}

} // namespace

ow::anim::AnimationClip linearTranslationClip(float x0, float x1, float duration, bool loop) {
    std::vector<ow::anim::BoneChannels> channels(1);
    ow::anim::VectorChannel track;
    track.times_ = {0.0f, duration};
    track.values_ = {glm::vec3(x0, 0.0f, 0.0f), glm::vec3(x1, 0.0f, 0.0f)};
    channels[0].translation_ = std::move(track);
    return ow::anim::AnimationClip("linear", duration, std::move(channels), loop);
}

ow::anim::AnimationClip rotationClip(float degrees0, float degrees1, float duration,
                                    bool loop) {
    std::vector<ow::anim::BoneChannels> channels(1);
    ow::anim::QuaternionChannel track;
    track.times_ = {0.0f, duration};
    track.values_ = {glm::angleAxis(glm::radians(degrees0), glm::vec3(0.0f, 1.0f, 0.0f)),
                     glm::angleAxis(glm::radians(degrees1), glm::vec3(0.0f, 1.0f, 0.0f))};
    channels[0].rotation_ = std::move(track);
    return ow::anim::AnimationClip("rotation", duration, std::move(channels), loop);
}

int main() {
    using namespace ow::anim;

    // 1. 骨骼拓扑校验
    {
        Skeleton valid({Bone{"root", -1, glm::mat4(1.0f)},
                        Bone{"spine", 0, glm::mat4(1.0f)},
                        Bone{"head", 1, glm::mat4(1.0f)}});
        check(valid.valid(), "合法骨骼链通过校验");
        check(valid.findBone("spine") == 1, "按名字查骨骼");
        check(valid.findBone("missing") == -1, "缺失骨骼返回 -1");

        Skeleton backward({Bone{"root", 0, glm::mat4(1.0f)}});
        check(!backward.valid(), "自引用父索引非法");
        Skeleton forward({Bone{"a", -1, glm::mat4(1.0f)},
                          Bone{"b", 1, glm::mat4(1.0f)}});
        check(!forward.valid(), "父索引大于自身索引非法");
        Skeleton bad_root({Bone{"a", -2, glm::mat4(1.0f)}});
        check(!bad_root.valid(), "父索引小于 -1 非法");
    }

    // 2. Pose 重置与混合
    {
        Pose pose(2);
        pose.translation(0) = glm::vec3(3.0f);
        pose.rotation(1) = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0));
        pose.reset();
        check(near(pose.translation(0), glm::vec3(0.0f)), "reset 清除平移");
        check(near(pose.rotation(1).w, 1.0f), "reset 恢复单位旋转");

        Pose a(1);
        Pose b(1);
        a.translation(0) = glm::vec3(0.0f);
        b.translation(0) = glm::vec3(10.0f);
        a.rotation(0) = glm::quat(1, 0, 0, 0);
        b.rotation(0) = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0));
        Pose out(1);
        blendPoses(a, b, 0.25f, out);
        check(near(out.translation(0).x, 2.5f), "平移按权重插值");
        const glm::vec3 axis = out.rotation(0) * glm::vec3(1, 0, 0);
        check(near(axis.x, std::cos(glm::radians(22.5f)), 1e-3f), "旋转按权重球面插值");

        // 输出与输入重叠
        blendPoses(a, b, 1.0f, b);
        check(near(b.translation(0).x, 10.0f), "输出与输入重合时混合正确");
    }

    // 3. 通道采样：线性插值、多段、边界、单帧
    {
        VectorChannel track;
        track.times_ = {0.0f, 1.0f, 2.0f};
        track.values_ = {glm::vec3(0.0f), glm::vec3(10.0f, 0, 0), glm::vec3(0.0f)};
        check(near(sampleVector(track, 0.5f).x, 5.0f), "单段线性插值");
        check(near(sampleVector(track, 1.5f).x, 5.0f), "第二段线性插值");
        check(near(sampleVector(track, -1.0f).x, 0.0f), "早于首帧夹紧");
        check(near(sampleVector(track, 3.0f).x, 0.0f), "晚于尾帧夹紧");
        check(near(sampleVector(track, 1.0f).x, 10.0f), "关键帧精确命中");

        VectorChannel single;
        single.times_ = {5.0f};
        single.values_ = {glm::vec3(7.0f, 0, 0)};
        check(near(sampleVector(single, 0.0f).x, 7.0f), "单关键帧常量");

        QuaternionChannel rot;
        rot.times_ = {0.0f, 1.0f};
        rot.values_ = {glm::quat(1, 0, 0, 0),
                       glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0))};
        const glm::vec3 mid = sampleQuaternion(rot, 0.5f) * glm::vec3(1, 0, 0);
        check(near(mid.x, std::cos(glm::radians(45.0f)), 1e-3f), "四元数中点插值");
        // 反向旋转（点积为负）也走短路径
        QuaternionChannel rev;
        rev.times_ = {0.0f, 1.0f};
        rev.values_ = {glm::quat(1, 0, 0, 0),
                       glm::angleAxis(glm::radians(-270.0f), glm::vec3(0, 1, 0))};
        const glm::vec3 rev_mid = sampleQuaternion(rev, 0.5f) * glm::vec3(1, 0, 0);
        check(near(rev_mid.x, std::cos(glm::radians(45.0f)), 1e-3f), "负点积四元数走短路径");
    }

    // 4. 循环取模与非循环夹紧
    {
        std::vector<BoneChannels> channels(1);
        VectorChannel track;
        track.times_ = {0.0f, 2.0f};
        track.values_ = {glm::vec3(0.0f), glm::vec3(20.0f, 0, 0)};
        channels[0].translation_ = track;
        AnimationClip clip("loop", 2.0f, channels, true);
        check(clip.valid(), "循环剪辑合法");

        Pose pose(1);
        clip.sample(2.5f, pose);  // 取模后 0.5 -> x=5
        check(near(pose.translation(0).x, 5.0f), "循环时间取模");
        clip.sample(-0.5f, pose);  // 负时间回绕到 1.5 -> x=15
        check(near(pose.translation(0).x, 15.0f), "负时间回绕");

        AnimationClip once("once", 2.0f, channels, false);
        once.sample(3.0f, pose);
        check(near(pose.translation(0).x, 20.0f), "非循环尾帧夹紧");
        once.sample(-1.0f, pose);
        check(near(pose.translation(0).x, 0.0f), "非循环首帧夹紧");

        // 缺省通道输出单位值
        Pose fresh(1);
        fresh.translation(0) = glm::vec3(99.0f);
        clip.sample(0.0f, fresh);
        check(near(fresh.scale(0), glm::vec3(1.0f)), "缺失缩放通道输出单位值");
        check(near(fresh.rotation(0).w, 1.0f), "缺失旋转通道输出单位值");
    }

    // 5. 剪辑合法性
    {
        std::vector<BoneChannels> channels(1);
        VectorChannel bad;
        bad.times_ = {0.0f, 1.0f, 0.5f};
        bad.values_ = {glm::vec3(0.0f), glm::vec3(1.0f), glm::vec3(2.0f)};
        channels[0].translation_ = bad;
        AnimationClip clip("bad", 1.0f, channels, true);
        check(!clip.valid(), "时间倒序剪辑非法");

        VectorChannel mismatch;
        mismatch.times_ = {0.0f};
        mismatch.values_ = {glm::vec3(0.0f), glm::vec3(1.0f)};
        channels[0].translation_ = mismatch;
        AnimationClip clip2("bad2", 1.0f, channels, true);
        check(!clip2.valid(), "时间与值数量不匹配非法");
    }

    // 6. 蒙皮矩阵：父子链累乘与逆绑定
    {
        Skeleton skeleton({Bone{"root", -1, glm::mat4(1.0f)},
                           Bone{"child", 0, glm::mat4(1.0f)}});
        Pose pose(2);
        pose.translation(0) = glm::vec3(0.0f, 2.0f, 0.0f);
        pose.translation(1) = glm::vec3(1.0f, 0.0f, 0.0f);
        std::vector<glm::mat4> matrices;
        check(computeSkinningMatrices(skeleton, pose, matrices), "蒙皮矩阵计算成功");
        check(matrices.size() == 2, "输出骨骼数一致");
        const glm::vec3 child_world = glm::vec3(matrices[1][3]);
        check(near(child_world, glm::vec3(1.0f, 2.0f, 0.0f)), "子骨骼全局平移累乘父变换");

        Skeleton bound({Bone{"root", -1,
                             glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f))}});
        Pose unit(1);
        check(computeSkinningMatrices(bound, unit, matrices), "带逆绑定矩阵计算成功");
        check(near(glm::vec3(matrices[0][3]), glm::vec3(0.0f, -1.0f, 0.0f)),
              "逆绑定矩阵参与蒙皮");

        Pose wrong_size(3);
        check(!computeSkinningMatrices(skeleton, wrong_size, matrices), "姿态尺寸不匹配拒绝");

        // 旋转父骨骼：子骨骼位置应绕父旋转
        Skeleton chain({Bone{"root", -1, glm::mat4(1.0f)},
                        Bone{"child", 0, glm::mat4(1.0f)}});
        Pose rotated(2);
        rotated.rotation(0) = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0));
        rotated.translation(1) = glm::vec3(1.0f, 0.0f, 0.0f);
        check(computeSkinningMatrices(chain, rotated, matrices), "旋转链计算成功");
        check(near(glm::vec3(matrices[1][3]), glm::vec3(0.0f, 0.0f, -1.0f)), "父旋转带动子骨骼");
    }

    // 7. 动画器：时间推进、循环、非循环结束
    {
        const AnimationClip loop_clip = constantTranslationClip(2.0f, 1.0f, true);
        Animator animator;
        animator.play(&loop_clip, 0.0f);
        check(animator.boneCount() == 1, "播放时同步骨骼数");
        animator.update(0.5f);
        check(near(animator.time(), 0.5f), "时间推进");
        check(near(animator.pose().translation(0).x, 2.0f), "常量剪辑姿态");
        animator.update(0.7f);
        check(near(animator.time(), 1.2f), "循环剪辑时间持续累加");
        check(!animator.finished(), "循环剪辑永不结束");

        const AnimationClip once_clip = constantTranslationClip(3.0f, 1.0f, false);
        animator.play(&once_clip, 0.0f);
        animator.update(1.1f);
        check(animator.finished(), "非循环剪辑播放完标记结束");

        animator.update(0.0f);
        animator.update(-1.0f);
        check(near(animator.time(), 1.1f), "非正 dt 忽略");

        animator.stop();
        check(animator.clip() == nullptr, "stop 清空剪辑");
        check(near(animator.pose().translation(0), glm::vec3(0.0f)), "stop 恢复单位姿态");
    }

    // 8. 交叉淡化：中点姿态约为两份剪辑的加权
    {
        const AnimationClip clip_a = constantTranslationClip(0.0f, 10.0f, true);
        const AnimationClip clip_b = constantTranslationClip(10.0f, 10.0f, true);
        Animator animator;
        animator.play(&clip_a, 0.0f);
        animator.update(0.1f);
        animator.play(&clip_b, 1.0f);
        check(near(animator.time(), 0.0f), "切换后新剪辑从 0 开始");
        animator.update(0.5f);
        check(near(animator.pose().translation(0).x, 5.0f, 1e-3f), "淡化中点姿态为加权平均");
        animator.update(0.5f);
        check(near(animator.pose().translation(0).x, 10.0f, 1e-3f), "淡化结束完全切到新剪辑");
        // 淡化结束后上一份剪辑清空：继续推进不受影响
        animator.update(0.2f);
        check(near(animator.pose().translation(0).x, 10.0f), "淡化结束后姿态稳定");
    }

    // 9. 零时长剪辑与空剪辑的防御
    {
        AnimationClip empty("empty", 0.0f, {}, true);
        check(empty.valid(), "空剪辑合法");
        Pose pose;
        empty.sample(5.0f, pose);
        check(pose.boneCount() == 0, "空剪辑输出空姿态");

        Animator animator;
        animator.play(nullptr, 0.2f);
        check(animator.clip() == nullptr, "空指针播放等价 stop");
    }

    // 10. 根运动：非循环线性位移
    {
        const AnimationClip clip = linearTranslationClip(0.0f, 10.0f, 2.0f, false);
        const RootMotionSample sample = sampleRootMotion(clip, 0, 1.0f);
        check(near(sample.translation_.x, 5.0f), "根骨骼通道采样");
        const RootMotionDelta delta = computeRootMotionDelta(clip, 0, 0.5f, 1.0f);
        check(near(delta.translation_.x, 2.5f), "非循环位移增量");
        const RootMotionDelta first = computeRootMotionDelta(clip, 0, 0.0f, 0.1f);
        check(near(first.translation_.x, 0.5f), "起始帧增量");
        const RootMotionDelta backwards = computeRootMotionDelta(clip, 0, 1.0f, 0.5f);
        check(near(backwards.translation_.x, -2.5f), "时间倒退允许负增量");
    }

    // 11. 根运动：循环跨回绕（首尾位移不同）
    {
        const AnimationClip clip = linearTranslationClip(0.0f, 10.0f, 10.0f, true);
        const RootMotionDelta delta = computeRootMotionDelta(clip, 0, 9.5f, 10.5f);
        check(near(delta.translation_.x, 1.0f), "跨回绕位移增量（尾段+首段）");
        const RootMotionDelta same = computeRootMotionDelta(clip, 0, 2.0f, 2.5f);
        check(near(same.translation_.x, 0.5f), "循环内增量");
        // 时间已超过 duration 但仍在同一循环段：必须取模采样，不能 clamp 到尾帧
        const RootMotionDelta second_cycle =
            computeRootMotionDelta(clip, 0, 10.5f, 11.0f);
        check(near(second_cycle.translation_.x, 0.5f), "第二循环内增量（取模采样）");
    }

    // 12. 根运动：旋转增量
    {
        const AnimationClip clip = rotationClip(0.0f, 180.0f, 2.0f, true);
        const RootMotionDelta delta = computeRootMotionDelta(clip, 0, 0.5f, 1.0f);
        const glm::vec3 axis = delta.rotation_ * glm::vec3(1.0f, 0.0f, 0.0f);
        const float angle = glm::degrees(std::acos(std::clamp(axis.x, -1.0f, 1.0f)));
        check(near(angle, 45.0f, 0.5f), "根骨骼旋转增量");
    }

    // 13. 根运动：缺失通道与越界骨骼
    {
        const AnimationClip empty("empty", 1.0f, {});
        const RootMotionDelta delta = computeRootMotionDelta(empty, 0, 0.0f, 1.0f);
        check(near(delta.translation_, glm::vec3(0.0f)), "缺通道位移为零");
        check(near(delta.rotation_.w, 1.0f), "缺通道旋转为单位");
        const AnimationClip clip = linearTranslationClip(0.0f, 1.0f, 1.0f, false);
        const RootMotionDelta out_of_range = computeRootMotionDelta(clip, 5, 0.0f, 0.5f);
        check(near(out_of_range.translation_, glm::vec3(0.0f)), "越界骨骼零增量");
    }

    if (g_failures == 0) {
        std::printf("[OK] anim 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
