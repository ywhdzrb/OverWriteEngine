// 网络同步基础类型：世界快照（实体变换）与客户端输入命令。
// 设计为传输无关：编解码在 codec，缓冲/插值在 snapshot_buffer，UDP 在 socket。
#pragma once

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace ow::net {

// 一个实体的网络状态；id_ 由上层保证跨端稳定（不是场景句柄索引）。
struct EntityState {
    std::uint32_t id_ = 0;
    glm::vec3 position_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale_{1.0f};
};

// 服务器在某个 tick 的快照；acknowledged_input_ 是服务器已处理的最新输入 sequence，
// 客户端用它做预测回滚/重放。
struct WorldSnapshot {
    std::uint32_t tick_ = 0;
    std::uint32_t acknowledged_input_ = 0;
    std::vector<EntityState> entities_;
};

// 客户端输入：sequence 单调递增，服务器据此丢弃重复/乱序输入。
struct InputCommand {
    std::uint32_t sequence_ = 0;
    glm::vec2 move_{0.0f};       // 本地 X/Z 移动意图
    float yaw_delta_ = 0.0f;     // 视角增量（弧度）
    float pitch_delta_ = 0.0f;
    std::uint32_t buttons_ = 0;
};

// 服务器端输入去重门：只接受比上次更大的 sequence。
// sequence 不做回绕处理（32 位在常规会话内不会耗尽）。
class InputSequenceGate {
public:
    [[nodiscard]] bool accept(std::uint32_t sequence) noexcept {
        if (has_latest_ && sequence <= latest_) {
            return false;
        }
        latest_ = sequence;
        has_latest_ = true;
        return true;
    }
    [[nodiscard]] std::uint32_t latest() const noexcept {
        return latest_;
    }
    void reset() noexcept {
        has_latest_ = false;
        latest_ = 0;
    }

private:
    std::uint32_t latest_ = 0;
    bool has_latest_ = false;
};

} // namespace ow::net
