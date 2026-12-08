// 射线悬挂车辆插件：底盘刚体 + 逐轮射线悬挂/轮胎力，输入油门/刹车/转向。
// 不依赖 Jolt 车辆控制器；全部通过引擎物理公共 API 施加力与冲量。

#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

namespace physics_vehicle {

struct WheelDesc {
    // 底盘本地坐标：车轮悬挂上端点（建议位于底盘底部略下方，避免射线打到自身）
    glm::vec3 offset_{0.0f};
    float radius_ = 0.3f;
    float suspension_rest_ = 0.25f;  // 悬挂最大压缩行程
    float stiffness_ = 90000.0f;     // N/m
    float damping_ = 6000.0f;        // N·s/m
    float friction_ = 1.0f;          // 轮胎摩擦系数
    bool steer_ = false;
    bool drive_ = true;
};

struct VehicleComponent final : ow::scene::Component {
    glm::vec3 half_extent_{1.0f, 0.35f, 0.6f};
    std::vector<WheelDesc> wheels_;
    float engine_force_ = 20000.0f;  // 总驱动力（N）
    float brake_force_ = 24000.0f;
    float max_speed_ = 30.0f;        // m/s
    float drag_ = 0.35f;             // 空气阻力系数（1/s）
    float rolling_resistance_ = 0.8f;

    // 输入（每帧由游戏设置）
    float throttle_ = 0.0f;          // -1..1
    float brake_ = 0.0f;             // 0..1
    float steer_degrees_ = 0.0f;

    // 运行时输出：四个车轮中心的世界变换
    std::vector<glm::mat4> wheel_matrices_;
};

class VehicleSystem {
public:
    VehicleSystem() = default;
    ~VehicleSystem() = default;
    VehicleSystem(const VehicleSystem&) = delete;
    VehicleSystem& operator=(const VehicleSystem&) = delete;

    // 在物理 step 之前调用：同步实体变换并施加悬挂/轮胎力。
    void update(ow::physics::World& world, ow::scene::Scene& scene, float delta_seconds);

    void shutdown(ow::physics::World& world);

    [[nodiscard]] std::size_t vehicleCount() const noexcept;

private:
    struct State {
        ow::physics::BodyId body_{};
        std::vector<glm::mat4> wheels_;
    };

    ow::physics::World* world_ = nullptr;
    std::unordered_map<std::uint64_t, State> states_;
};

} // namespace physics_vehicle
