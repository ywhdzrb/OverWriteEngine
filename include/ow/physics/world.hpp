// 物理世界：刚体 / 约束 / 查询 / 角色控制器（通用设施，不含玩法）。
// 后端：Jolt Physics。公共头不出现 Jolt 类型；句柄与描述结构是稳定契约。
// 设计：
//   - 同一进程只允许一个 World（Jolt 的 Factory/类型注册是全局单例）
//   - 固定步长 1/60 由 step() 内部累加，调用方只提供帧时间
//   - body 可带 user_data（通常打包场景实体句柄），供插件反查（findBody）
//   - 约束 / 角色由 World 创建并持有，句柄在 World 生命周期内有效
//   - 地面为可选的 y=0 无限静态平面（WorldDesc::create_ground_plane_）
// 线程安全：无。主线程使用；内部由 Jolt JobSystem 并行求解。

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace ow::physics {

// 刚体句柄：默认值无效；由 World::createBody 返回
struct BodyId {
    static constexpr std::uint32_t INVALID = 0xFFFFFFFFu;
    std::uint32_t value_ = INVALID;

    [[nodiscard]] bool valid() const noexcept {
        return value_ != INVALID;
    }
    friend constexpr bool operator==(const BodyId&, const BodyId&) = default;
};

// 碰撞形状类型
enum class ShapeType : std::uint8_t {
    Box,
    Sphere,
    Capsule,       // 轴向 Y
    ConvexHull,    // points_（>= 4 点）
    Compound,      // children_（子形状 + local_position_/local_rotation_）
    HeightField,   // heights_（height_samples_^2 行主序）+ height_scale_
    TriangleMesh,  // mesh_vertices_ + mesh_indices_（静态）
};

struct ShapeDesc {
    ShapeType type_ = ShapeType::Box;
    glm::vec3 half_extent_{0.5f};  // Box
    float radius_ = 0.5f;          // Sphere / Capsule
    float half_height_ = 0.5f;     // Capsule 圆柱段半高（总高 = 2*(half_height + radius)）

    // ConvexHull
    std::vector<glm::vec3> points_;
    // Compound：子形状列表（每个子形状用自身 local_position_/local_rotation_ 定位）
    std::vector<ShapeDesc> children_;
    glm::vec3 local_position_{0.0f};
    glm::quat local_rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    // HeightField：height_samples_ × height_samples_ 高度（行主序），
    // height_scale_ = (x 间距, y 高度缩放, z 间距)
    std::vector<float> heights_;
    std::uint32_t height_samples_ = 0;
    glm::vec3 height_scale_{1.0f, 1.0f, 1.0f};
    // TriangleMesh（静态碰撞）
    std::vector<glm::vec3> mesh_vertices_;
    std::vector<std::uint32_t> mesh_indices_;
};

struct BodyDesc {
    ShapeDesc shape_{};
    glm::vec3 position_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 initial_velocity_{0.0f};
    float restitution_ = 0.2f;
    float friction_ = 0.5f;
    bool gravity_ = true;
    // false = 静态体（锚点/门框/地形）；静态体之间默认不检查碰撞
    bool dynamic_ = true;
};

struct JointDesc {
    enum class Type : std::uint8_t {
        Distance,     // 绳/链条：两点距离限制在 [min, max]
        Hinge,        // 铰链：只允许绕轴旋转，可限制角度（支持速度马达）
        Slider,       // 滑块：沿轴平移，可限制范围（支持速度马达）
        SixDof,       // 六自由度：按轴锁定/自由（six_dof_linear_free_/angular_free_）
        SwingTwist,   // 摆动扭转：锥形摆动 + 扭转限制
    };

    Type type_ = Type::Distance;
    BodyId body_a_{};  // 必须有效
    BodyId body_b_{};  // 无效 = 固定到世界（在 anchor_b_ 处创建静态锚点）
    glm::vec3 anchor_a_{0.0f};  // 世界坐标（创建时确定，之后不随实体移动）
    glm::vec3 anchor_b_{0.0f};  // 世界坐标
    glm::vec3 axis_{0.0f, 1.0f, 0.0f};  // Hinge 旋转轴（世界坐标）
    float min_distance_ = 0.0f;
    float max_distance_ = 2.0f;
    float min_angle_degrees_ = -180.0f;
    float max_angle_degrees_ = 180.0f;

    // Hinge/Slider 速度马达
    bool motor_enabled_ = false;
    float motor_target_velocity_ = 0.0f;  // Hinge: rad/s；Slider: m/s
    float motor_max_force_ = 20.0f;       // Hinge: N·m；Slider: N
    // Slider 平移限制（米，沿 axis_）
    float limits_min_ = -1.0f;
    float limits_max_ = 1.0f;
    // SixDof：true = 该轴自由；false = 锁定在锚点
    bool six_dof_linear_free_[3] = {false, false, false};
    bool six_dof_angular_free_[3] = {false, false, false};
    // SwingTwist：摆动半锥角 / 扭转限制（度）
    float swing_limit_degrees_ = 45.0f;
    float twist_min_degrees_ = -30.0f;
    float twist_max_degrees_ = 30.0f;
};

struct WorldDesc {
    glm::vec3 gravity_{0.0f, -9.81f, 0.0f};
    bool create_ground_plane_ = true;
};

// 刚体快照：供浮力/风场等外部力场读取（回调期间只读，不得在回调里施加力）
struct BodySnapshot {
    BodyId id_{};
    std::uint64_t user_data_ = 0;
    glm::vec3 position_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linear_velocity_{0.0f};
    float mass_ = 1.0f;
};

struct CharacterDesc {    glm::vec3 position_{0.0f};  // 脚底位置
    float radius_ = 0.35f;
    float height_ = 1.7f;  // 胶囊总高（含两端半球）
    float max_slope_degrees_ = 50.0f;
    // 角色内部刚体的 user_data（触发区/查询用来识别角色；0 = 不参与识别）
    std::uint64_t user_data_ = 0;
};

// 角色控制器：CharacterVirtual（不做刚体弹跳，带斜坡/台阶处理）
class Character {
public:
    Character();
    ~Character();
    Character(const Character&) = delete;
    Character& operator=(const Character&) = delete;
    Character(Character&&) = delete;
    Character& operator=(Character&&) = delete;

    // 水平速度（m/s）；垂直分量由重力与跳跃决定
    void setVelocity(const glm::vec3& horizontal_velocity);
    // 请求跳跃：仅在着地时生效（速度 m/s）
    void requestJump(float speed);
    // 推进角色（每帧调用；与 World::step 独立）
    void update(float delta_seconds);
    // 角色内部速度（含垂直分量；调试用）
    [[nodiscard]] glm::vec3 velocity() const;
    [[nodiscard]] glm::vec3 position() const;
    [[nodiscard]] bool onGround() const;

private:
    friend class World;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 物理世界
class World {
public:
    explicit World(const WorldDesc& desc = WorldDesc{});
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    World(World&&) = delete;
    World& operator=(World&&) = delete;

    // 固定步长推进（内部累加，单帧最多补 8 步）
    void step(float delta_seconds);

    // 刚体
    [[nodiscard]] BodyId createBody(const BodyDesc& desc, std::uint64_t user_data = 0);
    void destroyBody(BodyId body);
    [[nodiscard]] BodyId findBody(std::uint64_t user_data) const;
    [[nodiscard]] glm::vec3 bodyPosition(BodyId body) const;
    [[nodiscard]] glm::quat bodyRotation(BodyId body) const;
    void setBodyTransform(BodyId body, const glm::vec3& position, const glm::quat& rotation);
    // 遍历动态刚体（不含地面/静态体/角色内部体）；回调内只读，不要施加力/改速度
    void forEachDynamicBody(const std::function<void(const BodySnapshot&)>& callback) const;
    // 持续力（下一物理步生效；用于风场/浮力等）
    void addForce(BodyId body, const glm::vec3& force);
    // 瞬时冲量（入水冲击等）
    void addImpulse(BodyId body, const glm::vec3& impulse);
    // 设置线速度（水体阻尼等）
    void setLinearVelocity(BodyId body, const glm::vec3& velocity);

    // 约束：返回句柄（0 = 失败/无效）
    [[nodiscard]] std::uint32_t createJoint(const JointDesc& desc);
    void destroyJoint(std::uint32_t joint);

    // 查询
    [[nodiscard]] bool overlapSphere(const glm::vec3& center, float radius) const;
    [[nodiscard]] bool overlapBox(const glm::vec3& center, const glm::vec3& half_extent,
                                  const glm::quat& rotation) const;
    // 盒形查询命中的 user_data 列表（不含地面静态体）
    [[nodiscard]] std::vector<std::uint64_t> overlapBoxUsers(const glm::vec3& center,
                                                             const glm::vec3& half_extent,
                                                             const glm::quat& rotation) const;
    [[nodiscard]] bool raycast(const glm::vec3& from, const glm::vec3& to,
                               float& out_distance) const;

    // 角色
    [[nodiscard]] std::unique_ptr<Character> createCharacter(const CharacterDesc& desc);

    [[nodiscard]] std::size_t bodyCount() const;
    [[nodiscard]] const glm::vec3& gravity() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ow::physics
