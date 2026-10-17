// 物理模拟插件：基于 Jolt Physics 的刚体模拟。
// 组件：physics_plugin::RigidBody（盒形刚体）。
// 实现：每帧同步场景实体 ↔ Jolt body（新建/移除），固定 1/60 步长推进，
//       将 body 位姿写回 Transform。地面为 y=0 无限静态平面。
// 说明：Jolt 全局状态（Factory/类型注册）随插件 onStart/onStop 成对管理；
//       物理实体的 Transform 由本插件接管，外部不要逐帧写入。

#include "physics_body.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include "physics_query.hpp"

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

namespace {

namespace layers {
constexpr JPH::ObjectLayer NON_MOVING = 0;
constexpr JPH::ObjectLayer MOVING = 1;
constexpr JPH::ObjectLayer NUM_LAYERS = 2;
} // namespace layers

namespace broadphase {
constexpr JPH::BroadPhaseLayer NON_MOVING(0);
constexpr JPH::BroadPhaseLayer MOVING(1);
constexpr std::uint32_t NUM_LAYERS = 2;
} // namespace broadphase

// 移动体与静态体碰撞；移动体之间互相碰撞；静态体之间不检查
class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer object1, JPH::ObjectLayer object2) const override {
        switch (object1) {
            case layers::NON_MOVING:
                return object2 == layers::MOVING;
            case layers::MOVING:
                return true;
            default:
                return false;
        }
    }
};

class BroadPhaseLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    BroadPhaseLayerInterfaceImpl() {
        object_to_broadphase_[layers::NON_MOVING] = broadphase::NON_MOVING;
        object_to_broadphase_[layers::MOVING] = broadphase::MOVING;
    }

    std::uint32_t GetNumBroadPhaseLayers() const override {
        return broadphase::NUM_LAYERS;
    }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return object_to_broadphase_[layer];
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        switch (static_cast<JPH::BroadPhaseLayer::Type>(layer)) {
            case static_cast<JPH::BroadPhaseLayer::Type>(broadphase::NON_MOVING):
                return "NON_MOVING";
            case static_cast<JPH::BroadPhaseLayer::Type>(broadphase::MOVING):
                return "MOVING";
            default:
                return "INVALID";
        }
    }
#endif

private:
    JPH::BroadPhaseLayer object_to_broadphase_[layers::NUM_LAYERS];
};

class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadphase_layer) const override {
        switch (layer) {
            case layers::NON_MOVING:
                return broadphase_layer == broadphase::MOVING;
            case layers::MOVING:
                return true;
            default:
                return false;
        }
    }
};

// 实体句柄 → 稳定 key（index + generation）
std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32) |
           static_cast<std::uint64_t>(handle.index);
}

// Jolt 世界：持有 PhysicsSystem、临时分配器与任务系统
class PhysicsWorld final {
public:
    PhysicsWorld()
        : temp_allocator_(16 * 1024 * 1024),
          job_system_(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                      static_cast<int>(std::max(1U, std::thread::hardware_concurrency() - 1U))) {
        physics_.Init(1024, 0, 1024, 1024, broadphase_layers_, object_vs_broadphase_,
                      object_vs_object_);

        // 地面：y=0 无限平面（静态体）
        JPH::BodyCreationSettings ground_settings(
            new JPH::PlaneShape(JPH::Plane(JPH::Vec3(0.0f, 1.0f, 0.0f), 0.0f)),
            JPH::RVec3::sZero(), JPH::Quat::sIdentity(), JPH::EMotionType::Static,
            layers::NON_MOVING);
        ground_body_ = physics_.GetBodyInterface().CreateAndAddBody(
            ground_settings, JPH::EActivation::DontActivate);
    }

    ~PhysicsWorld() {
        // Jolt 约定：先 RemoveBody（从宽相移除）再 DestroyBody——
        // Debug 构建下对未移除的 body 调用 DestroyBody 会触发断言
        auto& body_interface = physics_.GetBodyInterface();
        for (const auto& [key, body] : bodies_) {
            (void)key;
            body_interface.RemoveBody(body);
            body_interface.DestroyBody(body);
        }
        body_interface.RemoveBody(ground_body_);
        body_interface.DestroyBody(ground_body_);
    }

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    // 同步场景：新刚体实体创建 body，消失/移除组件的实体销毁 body
    void syncEntities(ow::scene::Scene& scene) {
        std::unordered_set<std::uint64_t> alive;
        scene.forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity> handle, ow::scene::Entity& entity) {
                auto* body_component = entity.get<physics_plugin::RigidBody>();
                if (body_component == nullptr) {
                    return;
                }
                const std::uint64_t key = entityKey(handle);
                alive.insert(key);
                if (bodies_.find(key) == bodies_.end()) {
                    createBody(key, entity, *body_component);
                }
            });

        for (auto it = bodies_.begin(); it != bodies_.end();) {
            if (alive.count(it->first) == 0) {
                auto& body_interface = physics_.GetBodyInterface();
                body_interface.RemoveBody(it->second);
                body_interface.DestroyBody(it->second);
                it = bodies_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void step(float delta_seconds) {
        accumulator_ += delta_seconds;
        constexpr float FIXED_STEP = 1.0f / 60.0f;
        int steps = 0;
        while (accumulator_ >= FIXED_STEP && steps < 8) {
            (void)physics_.Update(FIXED_STEP, 1, &temp_allocator_, &job_system_);
            accumulator_ -= FIXED_STEP;
            ++steps;
        }
    }

    // 物理位姿写回变换（物理实体由本插件接管 Transform）
    void writeBack(ow::scene::Scene& scene) {
        auto& body_interface = physics_.GetBodyInterface();
        scene.forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity> handle, ow::scene::Entity& entity) {
                const auto it = bodies_.find(entityKey(handle));
                if (it == bodies_.end()) {
                    return;
                }
                const JPH::RVec3 position = body_interface.GetCenterOfMassPosition(it->second);
                const JPH::Quat rotation = body_interface.GetRotation(it->second);
                entity.transform().position_ = {static_cast<float>(position.GetX()),
                                                static_cast<float>(position.GetY()),
                                                static_cast<float>(position.GetZ())};
                entity.transform().rotation_ =
                    glm::quat(rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ());
            });
    }

    [[nodiscard]] std::size_t bodyCount() const noexcept {
        return bodies_.size();
    }

    // 球体与场景刚体是否重叠（相机/角色碰撞查询）
    [[nodiscard]] bool overlapSphere(const glm::vec3& center, float radius) const {
        const JPH::SphereShape sphere(radius);
        const JPH::CollideShapeSettings settings;
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
        physics_.GetNarrowPhaseQuery().CollideShape(
            &sphere, JPH::Vec3::sReplicate(1.0f),
            JPH::RMat44::sTranslation(JPH::RVec3(center.x, center.y, center.z)), settings,
            JPH::RVec3::sZero(), collector);
        return collector.HadHit();
    }

private:
    void createBody(std::uint64_t key, ow::scene::Entity& entity,
                    const physics_plugin::RigidBody& configuration) {
        const auto& transform = entity.transform();
        JPH::BodyCreationSettings settings(
            new JPH::BoxShape(JPH::Vec3(configuration.half_extent_.x, configuration.half_extent_.y,
                                        configuration.half_extent_.z)),
            JPH::RVec3(transform.position_.x, transform.position_.y, transform.position_.z),
            JPH::Quat(transform.rotation_.x, transform.rotation_.y, transform.rotation_.z,
                      transform.rotation_.w),
            JPH::EMotionType::Dynamic, layers::MOVING);
        settings.mRestitution = configuration.restitution_;
        settings.mFriction = configuration.friction_;
        settings.mLinearVelocity = JPH::Vec3(configuration.initial_velocity_.x,
                                             configuration.initial_velocity_.y,
                                             configuration.initial_velocity_.z);
        settings.mGravityFactor = configuration.gravity_ ? 1.0f : 0.0f;

        bodies_[key] = physics_.GetBodyInterface().CreateAndAddBody(
            settings, JPH::EActivation::Activate);
    }

    BroadPhaseLayerInterfaceImpl broadphase_layers_;
    ObjectVsBroadPhaseLayerFilterImpl object_vs_broadphase_;
    ObjectLayerPairFilterImpl object_vs_object_;

    JPH::TempAllocatorImpl temp_allocator_;
    JPH::JobSystemThreadPool job_system_;
    JPH::PhysicsSystem physics_;

    JPH::BodyID ground_body_;
    std::unordered_map<std::uint64_t, JPH::BodyID> bodies_;
    float accumulator_ = 0.0f;
};

// 当前活跃的物理世界（供 physics_query 导出函数使用；插件生命周期内有效）
PhysicsWorld* g_active_world = nullptr;

struct PhysicsModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        world_ = std::make_unique<PhysicsWorld>();
        g_active_world = world_.get();
        OW_LOG_INFO("[physics] Jolt 物理启动（固定步长 1/60，重力 -9.81 m/s²）");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr || world_ == nullptr) {
            return;
        }
        world_->syncEntities(*context.scene);
        world_->step(delta_seconds);
        world_->writeBack(*context.scene);
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        g_active_world = nullptr;
        world_.reset();
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
        OW_LOG_INFO("[physics] Jolt 物理关闭");
    }

private:
    std::unique_ptr<PhysicsWorld> world_;
};

} // namespace

namespace physics_plugin {

bool overlapSphere(const glm::vec3& center, float radius) {
    return g_active_world != nullptr && g_active_world->overlapSphere(center, radius);
}

} // namespace physics_plugin

OW_PLUGIN(physics, PhysicsModule);
OW_REGISTER_COMPONENT(physics_body, physics_plugin::RigidBody);
