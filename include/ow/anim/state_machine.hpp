// 动画状态机：状态、触发器转移、交叉淡化、剪辑事件、骨骼遮罩叠加。
// 职责：在 Animator（单剪辑播放）之上提供状态层，驱动角色动画切换。
// 设计：
//   - 转移条件为字符串触发器（setTrigger），按转移添加顺序匹配；匹配后消费触发器
//   - 每个状态独立维护时间；切换时目标状态从 0 开始，旧状态在淡化期间继续推进
//   - 事件按 clip 时间轴触发：循环剪辑处理回绕，非循环剪辑只触发一次
//   - 遮罩叠加：applyMaskedOverlay 把叠加层 Pose 按骨骼权重混合到基础姿态
// 线程安全：非线程安全，每实例单线程使用。
// 用法：
//   StateMachine machine;
//   const size_t idle = machine.addState({"idle", &idle_clip});
//   const size_t run = machine.addState({"run", &run_clip});
//   machine.addTransition({idle, run, "start_run", 0.2f});
//   machine.addTransition({run, idle, "stop", 0.3f});
//   machine.setInitialState(idle);
//   machine.update(dt);
//   computeSkinningMatrices(skeleton, machine.pose(), matrices);

#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ow/anim/clip.hpp"
#include "ow/anim/skeleton.hpp"

namespace ow::anim {

struct ClipEvent {
    float time_ = 0.0f;
    std::string name_;
};

// 骨骼权重遮罩：0 = 不叠加，1 = 完全叠加
struct PoseMask {
    PoseMask() = default;
    explicit PoseMask(std::size_t bone_count, float weight = 1.0f);

    void resize(std::size_t bone_count, float weight = 1.0f);
    void set(std::size_t bone, float weight);
    [[nodiscard]] float weight(std::size_t bone) const noexcept;
    [[nodiscard]] std::size_t boneCount() const noexcept;

private:
    std::vector<float> weights_;
};

// 按遮罩把 overlay 混合到 base：out = mix(base, overlay, mask * weight)。
// out 可与 base 重合；尺寸不一致时取并集（缺失骨骼用单位姿态）。
void applyMaskedOverlay(const Pose& base, const Pose& overlay, const PoseMask& mask,
                        float weight, Pose& out);

class StateMachine {
public:
    static constexpr std::size_t kAnyState = static_cast<std::size_t>(-1);

    struct StateDesc {
        std::string name_;
        const AnimationClip* clip_ = nullptr;
        float speed_ = 1.0f;
    };

    // 浮点参数比较符
    enum class CompareOp { Less, LessEqual, Greater, GreaterEqual };

    struct TransitionDesc {
        std::size_t from_ = kAnyState;
        std::size_t to_ = 0;
        // 空串 = 无条件转移（update 时立即触发，仅当 from 匹配当前状态）
        std::string trigger_;
        float fade_seconds_ = 0.2f;
        // 参数条件（全部满足才触发；可与 trigger 叠加）
        std::string float_param_;
        CompareOp float_op_ = CompareOp::Greater;
        float float_threshold_ = 0.0f;
        std::string bool_param_;
        bool bool_value_ = true;

        // 常用构造：from/to/trigger/fade（参数条件后续按需设置）
        TransitionDesc() = default;
        TransitionDesc(std::size_t from, std::size_t to, std::string trigger = {},
                       float fade_seconds = 0.2f)
            : from_(from), to_(to), trigger_(std::move(trigger)),
              fade_seconds_(fade_seconds) {}
    };

    // 构建
    std::size_t addState(StateDesc state);  // 返回状态索引
    void addTransition(TransitionDesc transition);
    void addEvent(std::size_t state, ClipEvent event);
    void setInitialState(std::size_t state);

    // 参数（参数条件驱动转移）
    void setFloat(std::string_view name, float value);
    void setBool(std::string_view name, bool value);
    [[nodiscard]] float floatParam(std::string_view name) const;
    [[nodiscard]] bool boolParam(std::string_view name) const;

    // 运行
    void setTrigger(std::string_view name);  // 置位触发器；被匹配的转移消费
    void update(float dt);                   // 推进时间、检查转移、采样与混合

    [[nodiscard]] const Pose& pose() const noexcept;
    [[nodiscard]] std::size_t currentState() const noexcept;
    // 当前状态的本地播放时间（根运动/事件调试用）
    [[nodiscard]] float currentStateTime() const noexcept;
    [[nodiscard]] std::size_t stateCount() const noexcept;
    // 本帧触发的事件名（update 时清空重建）
    [[nodiscard]] std::span<const std::string> events() const noexcept;
    // 当前状态非循环且播放到尾部
    [[nodiscard]] bool finished() const noexcept;

private:
    void checkEvents(std::size_t state, float old_time, float new_time);
    void startTransition(const TransitionDesc& transition);
    [[nodiscard]] bool conditionsMet(const TransitionDesc& transition) const;

    std::vector<StateDesc> states_;
    std::vector<TransitionDesc> transitions_;
    std::vector<std::vector<ClipEvent>> state_events_;
    std::vector<float> state_times_;
    std::unordered_set<std::string> triggers_;
    std::unordered_map<std::string, float> float_params_;
    std::unordered_map<std::string, bool> bool_params_;

    std::size_t current_ = 0;
    std::size_t previous_ = kAnyState;
    float fade_elapsed_ = 0.0f;
    float fade_duration_ = 0.0f;

    Pose pose_;
    Pose previous_pose_;
    std::vector<std::string> events_;
};

} // namespace ow::anim
