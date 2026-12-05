// 动画状态机自检：状态切换、触发器、交叉淡化、事件、遮罩叠加、边界。
// 运行方式：ctest --test-dir build -R test_state_machine --output-on-failure

#include <ow/anim/state_machine.hpp>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

ow::anim::AnimationClip constantClip(float x, float duration, bool loop) {
    std::vector<ow::anim::BoneChannels> channels(1);
    ow::anim::VectorChannel track;
    track.times_ = {0.0f};
    track.values_ = {glm::vec3(x, 0.0f, 0.0f)};
    channels[0].translation_ = std::move(track);
    return ow::anim::AnimationClip("constant", duration, std::move(channels), loop);
}

} // namespace

int main() {
    using namespace ow::anim;

    // 1. 基本状态与采样
    {
        const AnimationClip clip_a = constantClip(1.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip_a});
        check(machine.stateCount() == 1, "状态数量");
        machine.setInitialState(a);
        machine.update(0.1f);
        check(machine.currentState() == a, "初始状态");
        check(near(machine.pose().translation(0).x, 1.0f), "状态姿态采样");
        check(!machine.finished(), "循环剪辑未结束");
    }

    // 2. 触发器转移
    {
        const AnimationClip idle_clip = constantClip(0.0f, 10.0f, true);
        const AnimationClip run_clip = constantClip(2.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t idle = machine.addState({"idle", &idle_clip});
        const std::size_t run = machine.addState({"run", &run_clip});
        machine.addTransition({idle, run, "start_run", 0.0f});
        machine.setInitialState(idle);
        machine.update(0.1f);
        check(machine.currentState() == idle, "无触发器不转移");
        machine.setTrigger("start_run");
        machine.update(0.1f);
        check(machine.currentState() == run, "触发器匹配后转移");
        check(near(machine.pose().translation(0).x, 2.0f), "转移后使用新状态姿态");
        // 触发器已被消费：再次 update 不重复触发（已处于目标状态，也不会匹配）
        machine.setTrigger("unknown");
        machine.update(0.1f);
        check(machine.currentState() == run, "未知触发器不转移");
    }

    // 3. 交叉淡化
    {
        const AnimationClip a_clip = constantClip(0.0f, 10.0f, true);
        const AnimationClip b_clip = constantClip(10.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &a_clip});
        const std::size_t b = machine.addState({"b", &b_clip});
        machine.addTransition({a, b, "to_b", 1.0f});
        machine.setInitialState(a);
        machine.update(0.1f);
        machine.setTrigger("to_b");
        machine.update(0.5f);
        check(machine.currentState() == b, "淡化中目标状态已生效");
        check(near(machine.pose().translation(0).x, 5.0f, 0.05f), "淡化中点姿态加权");
        machine.update(0.5f);
        check(near(machine.pose().translation(0).x, 10.0f, 0.05f), "淡化结束完全切换");
        machine.update(0.2f);
        check(near(machine.pose().translation(0).x, 10.0f), "淡化结束后稳定");
    }

    // 4. 无条件转移
    {
        const AnimationClip clip = constantClip(0.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip});
        const std::size_t b = machine.addState({"b", &clip});
        machine.addTransition({a, b, "", 0.0f});
        machine.setInitialState(a);
        machine.update(0.1f);
        check(machine.currentState() == b, "空触发器立即转移");
        machine.update(0.1f);
        check(machine.currentState() == b, "无条件转移不反复触发");
    }

    // 5. Any 状态转移
    {
        const AnimationClip clip = constantClip(0.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip});
        const std::size_t b = machine.addState({"b", &clip});
        machine.addTransition({StateMachine::kAnyState, b, "jump", 0.0f});
        machine.setInitialState(a);
        machine.setTrigger("jump");
        machine.update(0.1f);
        check(machine.currentState() == b, "Any 状态转移");
    }

    // 6. 循环剪辑事件与回绕
    {
        const AnimationClip clip = constantClip(0.0f, 1.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip});
        machine.addEvent(a, {0.5f, "footstep"});
        machine.setInitialState(a);
        machine.update(0.4f);
        check(machine.events().empty(), "事件未到不触发");
        machine.update(0.2f);  // 0.4 -> 0.6 跨过 0.5
        check(machine.events().size() == 1 && machine.events()[0] == "footstep",
              "事件按时间触发");
        machine.update(0.2f);  // 0.6 -> 0.8 不重复
        check(machine.events().empty(), "事件不重复触发");
        machine.update(0.6f);  // 0.8 -> 1.4 回绕到 0.4，未跨 0.5
        check(machine.events().empty(), "回绕后未到事件时间");
        machine.update(0.2f);  // 1.4 -> 1.6 回绕到 0.6，跨 0.5
        check(machine.events().size() == 1, "回绕后事件再次触发");
    }

    // 7. 非循环剪辑事件只触发一次
    {
        const AnimationClip clip = constantClip(0.0f, 1.0f, false);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip});
        machine.addEvent(a, {0.5f, "once"});
        machine.setInitialState(a);
        machine.update(0.4f);
        check(machine.events().empty(), "非循环事件未到");
        machine.update(0.2f);
        check(machine.events().size() == 1, "非循环事件触发");
        machine.update(1.0f);
        check(machine.events().empty(), "非循环事件不重复");
        check(machine.finished(), "非循环剪辑播放完");
    }

    // 8. 遮罩叠加
    {
        Pose base(2);
        base.translation(0) = glm::vec3(0.0f);
        base.translation(1) = glm::vec3(0.0f);
        Pose overlay(2);
        overlay.translation(0) = glm::vec3(10.0f);
        overlay.translation(1) = glm::vec3(10.0f);
        PoseMask mask(2, 0.0f);
        mask.set(1, 1.0f);  // 只叠加第二根骨骼
        Pose result(2);
        applyMaskedOverlay(base, overlay, mask, 1.0f, result);
        check(near(result.translation(0).x, 0.0f), "遮罩外骨骼保持基础姿态");
        check(near(result.translation(1).x, 10.0f), "遮罩内骨骼取叠加姿态");

        applyMaskedOverlay(base, overlay, mask, 0.5f, result);
        check(near(result.translation(1).x, 5.0f), "全局权重参与混合");
        check(near(result.translation(0).x, 0.0f), "全局权重不影响遮罩外骨骼");
    }

    // 9. 空状态机与空剪辑防护
    {
        StateMachine empty;
        empty.update(0.1f);
        check(empty.stateCount() == 0, "空状态机 update 不崩");
        const AnimationClip clip = constantClip(0.0f, 1.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", nullptr});
        machine.setInitialState(a);
        machine.update(0.1f);
        check(machine.pose().boneCount() == 0, "空剪辑状态输出空姿态");
    }

    // 10. 自转移重播
    {
        const AnimationClip clip = constantClip(0.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip});
        machine.addEvent(a, {0.5f, "restart"});
        machine.addTransition({a, a, "restart", 0.0f});
        machine.setInitialState(a);
        machine.update(0.6f);
        check(machine.events().size() == 1, "自转移前事件触发");
        machine.setTrigger("restart");
        machine.update(0.1f);
        // 重播后时间归零，事件未触发
        check(machine.events().empty(), "自转移重播时间归零");
        machine.update(0.5f);
        check(machine.events().size() == 1, "重播后事件再次触发");
    }

    // 11. 浮点/布尔参数条件
    {
        const AnimationClip clip = constantClip(0.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t idle = machine.addState({"idle", &clip});
        const std::size_t run = machine.addState({"run", &clip});
        const std::size_t jump = machine.addState({"jump", &clip});
        StateMachine::TransitionDesc to_run;
        to_run.from_ = idle;
        to_run.to_ = run;
        to_run.float_param_ = "speed";
        to_run.float_op_ = StateMachine::CompareOp::Greater;
        to_run.float_threshold_ = 5.0f;
        to_run.fade_seconds_ = 0.0f;
        machine.addTransition(to_run);
        StateMachine::TransitionDesc to_jump;
        to_jump.from_ = StateMachine::kAnyState;
        to_jump.to_ = jump;
        to_jump.bool_param_ = "grounded";
        to_jump.bool_value_ = false;
        to_jump.fade_seconds_ = 0.0f;
        machine.addTransition(to_jump);
        machine.setInitialState(idle);
        machine.update(0.1f);
        check(machine.currentState() == idle, "参数未设置不转移");
        machine.setFloat("speed", 4.0f);
        machine.update(0.1f);
        check(machine.currentState() == idle, "未达阈值不转移");
        machine.setFloat("speed", 6.0f);
        machine.update(0.1f);
        check(machine.currentState() == run, "浮点参数满足阈值后转移");
        check(near(machine.floatParam("speed"), 6.0f), "浮点参数查询");
        machine.setBool("grounded", true);
        machine.update(0.1f);
        check(machine.currentState() == run, "布尔条件不满足不转移");
        machine.setBool("grounded", false);
        machine.update(0.1f);
        check(machine.currentState() == jump, "布尔参数满足后转移");
        check(!machine.boolParam("grounded"), "布尔参数查询");
    }

    // 12. trigger + 浮点组合条件（trigger 不满足参数时不消费）
    {
        const AnimationClip clip = constantClip(0.0f, 10.0f, true);
        StateMachine machine;
        const std::size_t a = machine.addState({"a", &clip});
        const std::size_t b = machine.addState({"b", &clip});
        StateMachine::TransitionDesc transition;
        transition.from_ = a;
        transition.to_ = b;
        transition.trigger_ = "dash";
        transition.float_param_ = "stamina";
        transition.float_op_ = StateMachine::CompareOp::GreaterEqual;
        transition.float_threshold_ = 10.0f;
        transition.fade_seconds_ = 0.0f;
        machine.addTransition(transition);
        machine.setInitialState(a);
        machine.update(0.1f);
        machine.setTrigger("dash");
        machine.setFloat("stamina", 5.0f);
        machine.update(0.1f);
        check(machine.currentState() == a, "trigger 满足但参数不足不转移");
        machine.setFloat("stamina", 12.0f);
        machine.update(0.1f);
        check(machine.currentState() == b, "trigger 未消费且参数满足后转移");
    }

    if (g_failures == 0) {
        std::printf("[OK] state_machine 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
