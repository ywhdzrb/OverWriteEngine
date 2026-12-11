// 物理世界实现：Jolt Physics 封装（刚体/约束/查询/角色）。
// Jolt 的全局分配器 / Factory / 类型注册是进程级单例，用引用计数让多个 World
// 共享一次初始化；每个 World 的 PhysicsSystem 与 JobSystem 相互独立。

#include "ow/physics/world.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/TriangleShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/RegisterTypes.h>

#include "ow/log.hpp"

namespace ow::physics {
namespace {

// Jolt 全局注册（分配器 / Factory / 类型）按引用计数初始化：第一个 World 注册，
// 最后一个析构时注销。锁同时保护注册状态，避免多线程并发创建/销毁 World 时
// 与 RegisterTypes/UnregisterTypes 竞争。
std::mutex g_jolt_mutex;
int g_jolt_users = 0;

void acquireJolt() {
    std::lock_guard<std::mutex> lock(g_jolt_mutex);
    if (g_jolt_users > 0) {
        ++g_jolt_users;
        return;
    }
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory();
    try {
        JPH::RegisterTypes();
    } catch (...) {
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
        throw;
    }
    g_jolt_users = 1;
}

void releaseJolt() noexcept {
    std::lock_guard<std::mutex> lock(g_jolt_mutex);
    if (g_jolt_users == 0) {
        return;
    }
    --g_jolt_users;
    if (g_jolt_users == 0) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

// JobSystem 线程数：负数自动，0 不建 worker（在调用线程执行），上限 64 防止误配。
int resolveJobThreads(int requested) {
    if (requested < 0) {
        const unsigned hardware = std::thread::hardware_concurrency();
        return static_cast<int>(hardware > 1U ? hardware - 1U : 1U);
    }
    return std::min(requested, 64);
}

// BodyId 的 World 标签：进程内单调递增（0 保留给未绑定句柄）。
std::uint32_t nextWorldTag() {
    static std::atomic<std::uint32_t> next{1};
    std::uint32_t tag = next.fetch_add(1, std::memory_order_relaxed);
    if (tag == 0) {
        tag = next.fetch_add(1, std::memory_order_relaxed);
    }
    return tag;
}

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
    bool ShouldCollide(JPH::ObjectLayer layer,
                       JPH::BroadPhaseLayer broadphase_layer) const override {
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

JPH::Vec3 toJolt(const glm::vec3& value) {
    return JPH::Vec3(value.x, value.y, value.z);
}

JPH::RVec3 toJoltPosition(const glm::vec3& value) {
    return JPH::RVec3(value.x, value.y, value.z);
}

JPH::Quat toJolt(const glm::quat& value) {
    return JPH::Quat(value.x, value.y, value.z, value.w);
}

glm::vec3 fromJolt(const JPH::Vec3& value) {
    return {value.GetX(), value.GetY(), value.GetZ()};
}

glm::vec3 fromJoltPosition(const JPH::RVec3& value) {
    return {static_cast<float>(value.GetX()), static_cast<float>(value.GetY()),
            static_cast<float>(value.GetZ())};
}

glm::quat fromJolt(const JPH::Quat& value) {
    return {value.GetW(), value.GetX(), value.GetY(), value.GetZ()};
}

// 由 ShapeDesc 构造 Jolt 形状（所有权转移给 BodyCreationSettings）
JPH::ShapeRefC createShape(const ShapeDesc& desc) {
    switch (desc.type_) {
        case ShapeType::Sphere:
            return JPH::ShapeRefC(new JPH::SphereShape(std::max(desc.radius_, 0.01f)));
        case ShapeType::Capsule: {
            const float half_cylinder = std::max(desc.half_height_, 0.01f);
            const float radius = std::max(desc.radius_, 0.01f);
            // 胶囊原点在中心；Body 位置即中心
            return JPH::ShapeRefC(new JPH::CapsuleShape(half_cylinder, radius));
        }
        case ShapeType::ConvexHull: {
            if (desc.points_.size() < 4) {
                break;  // 兜底为盒
            }
            std::vector<JPH::Vec3> points;
            points.reserve(desc.points_.size());
            for (const glm::vec3& point : desc.points_) {
                points.push_back(toJolt(point));
            }
            JPH::ConvexHullShapeSettings settings(points.data(),
                                                  static_cast<int>(points.size()));
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.IsValid()) {
                return result.Get();
            }
            break;
        }
        case ShapeType::Compound: {
            JPH::StaticCompoundShapeSettings settings;
            for (const ShapeDesc& child : desc.children_) {
                const JPH::ShapeRefC sub_shape = createShape(child);
                settings.AddShape(toJolt(child.local_position_),
                                  toJolt(child.local_rotation_), sub_shape.GetPtr());
            }
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.IsValid()) {
                return result.Get();
            }
            break;
        }
        case ShapeType::HeightField: {
            if (desc.height_samples_ < 2 ||
                desc.heights_.size() <
                    static_cast<std::size_t>(desc.height_samples_) * desc.height_samples_) {
                break;
            }
            JPH::HeightFieldShapeSettings settings(desc.heights_.data(), JPH::Vec3::sZero(),
                                                   toJolt(desc.height_scale_),
                                                   desc.height_samples_);
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.IsValid()) {
                return result.Get();
            }
            break;
        }
        case ShapeType::TriangleMesh: {
            if (desc.mesh_indices_.size() < 3 || desc.mesh_indices_.size() % 3 != 0) {
                break;
            }
            JPH::TriangleList triangles;
            triangles.reserve(desc.mesh_indices_.size() / 3);
            for (std::size_t i = 0; i + 2 < desc.mesh_indices_.size(); i += 3) {
                const std::uint32_t ia = desc.mesh_indices_[i];
                const std::uint32_t ib = desc.mesh_indices_[i + 1];
                const std::uint32_t ic = desc.mesh_indices_[i + 2];
                if (ia >= desc.mesh_vertices_.size() || ib >= desc.mesh_vertices_.size() ||
                    ic >= desc.mesh_vertices_.size()) {
                    return JPH::ShapeRefC(new JPH::BoxShape(JPH::Vec3(0.5f, 0.5f, 0.5f)));
                }
                triangles.push_back(JPH::Triangle(toJolt(desc.mesh_vertices_[ia]),
                                                  toJolt(desc.mesh_vertices_[ib]),
                                                  toJolt(desc.mesh_vertices_[ic])));
            }
            JPH::MeshShapeSettings settings(triangles);
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.IsValid()) {
                return result.Get();
            }
            break;
        }
        case ShapeType::Box:
        default:
            break;
    }
    return JPH::ShapeRefC(new JPH::BoxShape(JPH::Vec3(std::max(desc.half_extent_.x, 0.01f),
                                                     std::max(desc.half_extent_.y, 0.01f),
                                                     std::max(desc.half_extent_.z, 0.01f))));
}

} // namespace

struct World::Impl {
    explicit Impl(const WorldDesc& desc)
        : desc_(desc),
          temp_allocator_(16 * 1024 * 1024),
          job_system_(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                      resolveJobThreads(desc.job_threads_)) {
        world_tag_ = nextWorldTag();
        physics_.Init(1024, 0, 1024, 1024, broadphase_layers_, object_vs_broadphase_,
                      object_vs_object_);
        physics_.SetGravity(toJolt(desc.gravity_));

        if (desc_.create_ground_plane_) {
            // 地面：y=0 无限平面（静态体）
            JPH::BodyCreationSettings ground_settings(
                new JPH::PlaneShape(JPH::Plane(JPH::Vec3(0.0f, 1.0f, 0.0f), 0.0f)),
                JPH::RVec3::sZero(), JPH::Quat::sIdentity(), JPH::EMotionType::Static,
                layers::NON_MOVING);
            ground_body_ = physics_.GetBodyInterface().CreateAndAddBody(
                ground_settings, JPH::EActivation::DontActivate);
        }
    }

    // 清理所有用户 body / 约束 / 锚点（World 析构时调用）
    void shutdown() {
        auto& body_interface = physics_.GetBodyInterface();
        for (auto& constraint : constraints_) {
            if (constraint != nullptr) {
                physics_.RemoveConstraint(constraint.GetPtr());
            }
        }
        constraints_.clear();
        for (const JPH::BodyID& anchor : anchor_bodies_) {
            if (!anchor.IsInvalid()) {
                body_interface.RemoveBody(anchor);
                body_interface.DestroyBody(anchor);
            }
        }
        anchor_bodies_.clear();

        for (const auto& [key, body] : user_bodies_) {
            (void)key;
            body_interface.RemoveBody(body);
            body_interface.DestroyBody(body);
        }
        user_bodies_.clear();
        body_users_.clear();

        if (!ground_body_.IsInvalid()) {
            body_interface.RemoveBody(ground_body_);
            body_interface.DestroyBody(ground_body_);
            ground_body_ = JPH::BodyID();
        }
    }

    // 帧推进（固定步长）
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

    // 反查 user_data：用于触发区/插件查找实体 body
    std::uint64_t userDataOf(const JPH::BodyID& body) const {
        const auto it = body_users_.find(body.GetIndexAndSequenceNumber());
        return it != body_users_.end() ? it->second : 0;
    }

    WorldDesc desc_;
    std::uint32_t world_tag_ = 0;
    BroadPhaseLayerInterfaceImpl broadphase_layers_;
    ObjectVsBroadPhaseLayerFilterImpl object_vs_broadphase_;
    ObjectLayerPairFilterImpl object_vs_object_;

    JPH::TempAllocatorImpl temp_allocator_;
    JPH::JobSystemThreadPool job_system_;
    JPH::PhysicsSystem physics_;

    JPH::BodyID ground_body_ = JPH::BodyID();
    std::unordered_map<std::uint64_t, JPH::BodyID> user_bodies_;
    std::unordered_map<std::uint32_t, std::uint64_t> body_users_;
    std::vector<JPH::Ref<JPH::Constraint>> constraints_;
    std::vector<JPH::BodyID> anchor_bodies_;  // 与 constraints_ 一一对应
    float accumulator_ = 0.0f;
};

struct Character::Impl {
    JPH::PhysicsSystem* physics = nullptr;
    JPH::TempAllocator* temp_allocator = nullptr;
    glm::vec3 gravity_{0.0f, -9.81f, 0.0f};
    std::unique_ptr<JPH::CharacterVirtual> character;
    glm::vec3 horizontal_velocity_{0.0f};
    float jump_speed_ = 0.0f;
    bool jump_requested_ = false;
    float gravity_scale_ = 1.0f;
};

World::World(const WorldDesc& desc) {
    acquireJolt();
    try {
        impl_ = std::make_unique<Impl>(desc);
    } catch (...) {
        releaseJolt();
        throw;
    }
}

World::~World() {
    if (impl_ != nullptr) {
        impl_->shutdown();
        impl_.reset();
    }
    releaseJolt();
}

void World::step(float delta_seconds) {
    impl_->step(delta_seconds);
}

bool World::ownsBody(BodyId body) const noexcept {
    return body.valid() && body.world_ == impl_->world_tag_ &&
           impl_->body_users_.find(body.value_) != impl_->body_users_.end();
}

BodyId World::createBody(const BodyDesc& desc, std::uint64_t user_data) {
    auto& body_interface = impl_->physics_.GetBodyInterface();
    const JPH::ShapeRefC shape = createShape(desc.shape_);
    JPH::BodyCreationSettings settings(
        shape.GetPtr(), toJoltPosition(desc.position_), toJolt(desc.rotation_),
        desc.dynamic_ ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static,
        desc.dynamic_ ? layers::MOVING : layers::NON_MOVING);
    settings.mRestitution = desc.restitution_;
    settings.mFriction = desc.friction_;
    settings.mLinearVelocity = toJolt(desc.initial_velocity_);
    settings.mGravityFactor = desc.gravity_ ? 1.0f : 0.0f;
    settings.mAllowSleeping = true;

    const JPH::BodyID body = body_interface.CreateAndAddBody(
        settings, desc.dynamic_ ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    if (body.IsInvalid()) {
        throw std::runtime_error("物理刚体创建失败（可能超出 maxBodies）");
    }

    const BodyId handle{body.GetIndexAndSequenceNumber(), impl_->world_tag_};
    impl_->user_bodies_[user_data] = body;
    impl_->body_users_[body.GetIndexAndSequenceNumber()] = user_data;
    return handle;
}

void World::destroyBody(BodyId body) {
    if (!ownsBody(body)) {
        return;
    }
    const JPH::BodyID id(body.value_);
    auto& body_interface = impl_->physics_.GetBodyInterface();

    // 先清理引用该刚体的约束：约束持有 body 指针，body 销毁后继续求解会访问
    // 空 MotionProperties（Jolt 求解线程 SEGFAULT）
    for (std::size_t index = 0; index < impl_->constraints_.size(); ++index) {
        JPH::Ref<JPH::Constraint>& constraint = impl_->constraints_[index];
        if (constraint == nullptr) {
            continue;
        }
        auto* two_body = static_cast<JPH::TwoBodyConstraint*>(constraint.GetPtr());
        if (two_body == nullptr ||
            (two_body->GetBody1()->GetID() != id && two_body->GetBody2()->GetID() != id)) {
            continue;
        }
        impl_->physics_.RemoveConstraint(constraint.GetPtr());
        constraint = nullptr;
        // 约束创建时生成的世界锚点一并清理
        const JPH::BodyID anchor = impl_->anchor_bodies_[index];
        if (!anchor.IsInvalid()) {
            body_interface.RemoveBody(anchor);
            body_interface.DestroyBody(anchor);
            impl_->anchor_bodies_[index] = JPH::BodyID();
        }
    }
    impl_->body_users_.erase(id.GetIndexAndSequenceNumber());
    for (auto it = impl_->user_bodies_.begin(); it != impl_->user_bodies_.end(); ++it) {
        if (it->second == id) {
            impl_->user_bodies_.erase(it);
            break;
        }
    }
    body_interface.RemoveBody(id);
    body_interface.DestroyBody(id);
}

BodyId World::findBody(std::uint64_t user_data) const {
    const auto it = impl_->user_bodies_.find(user_data);
    if (it == impl_->user_bodies_.end()) {
        return {};
    }
    return BodyId{it->second.GetIndexAndSequenceNumber(), impl_->world_tag_};
}

glm::vec3 World::bodyPosition(BodyId body) const {
    if (!ownsBody(body)) {
        return {};
    }
    return fromJoltPosition(impl_->physics_.GetBodyInterface().GetCenterOfMassPosition(
        JPH::BodyID(body.value_)));
}

glm::quat World::bodyRotation(BodyId body) const {
    if (!ownsBody(body)) {
        return glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return fromJolt(impl_->physics_.GetBodyInterface().GetRotation(JPH::BodyID(body.value_)));
}

float World::bodyMass(BodyId body) const {
    if (!ownsBody(body)) {
        return 0.0f;
    }
    JPH::BodyLockRead lock(impl_->physics_.GetBodyLockInterface(), JPH::BodyID(body.value_));
    if (!lock.Succeeded()) {
        return 0.0f;
    }
    const JPH::MotionProperties* motion = lock.GetBody().GetMotionProperties();
    if (motion == nullptr) {
        return 0.0f;
    }
    const float inverse_mass = motion->GetInverseMass();
    return inverse_mass > 1.0e-8f ? 1.0f / inverse_mass : 0.0f;
}

glm::vec3 World::bodyLinearVelocity(BodyId body) const {
    if (!ownsBody(body)) {
        return glm::vec3(0.0f);
    }
    JPH::BodyLockRead lock(impl_->physics_.GetBodyLockInterface(), JPH::BodyID(body.value_));
    if (!lock.Succeeded()) {
        return glm::vec3(0.0f);
    }
    return fromJolt(lock.GetBody().GetLinearVelocity());
}

glm::vec3 World::bodyAngularVelocity(BodyId body) const {
    if (!ownsBody(body)) {
        return glm::vec3(0.0f);
    }
    JPH::BodyLockRead lock(impl_->physics_.GetBodyLockInterface(), JPH::BodyID(body.value_));
    if (!lock.Succeeded()) {
        return glm::vec3(0.0f);
    }
    return fromJolt(lock.GetBody().GetAngularVelocity());
}

void World::setBodyTransform(BodyId body, const glm::vec3& position,
                             const glm::quat& rotation) {
    if (!ownsBody(body)) {
        return;
    }
    impl_->physics_.GetBodyInterface().SetPositionAndRotation(
        JPH::BodyID(body.value_), toJoltPosition(position), toJolt(rotation),
        JPH::EActivation::Activate);
}

void World::addForce(BodyId body, const glm::vec3& force) {
    if (!ownsBody(body)) {
        return;
    }
    impl_->physics_.GetBodyInterface().AddForce(JPH::BodyID(body.value_), toJolt(force));
}

void World::forEachDynamicBody(
    const std::function<void(const BodySnapshot&)>& callback) const {
    for (const auto& [user_data, body_id] : impl_->user_bodies_) {
        JPH::BodyLockRead lock(impl_->physics_.GetBodyLockInterface(), body_id);
        if (!lock.Succeeded()) {
            continue;
        }
        const JPH::Body& body = lock.GetBody();
        if (!body.IsDynamic()) {
            continue;
        }
        BodySnapshot snapshot{};
        snapshot.id_ = BodyId{body_id.GetIndexAndSequenceNumber(), impl_->world_tag_};
        snapshot.user_data_ = user_data;
        snapshot.position_ = fromJoltPosition(body.GetCenterOfMassPosition());
        snapshot.rotation_ = fromJolt(body.GetRotation());
        snapshot.linear_velocity_ = fromJolt(body.GetLinearVelocity());
        const JPH::MotionProperties* motion = body.GetMotionProperties();
        snapshot.mass_ = motion != nullptr
                             ? 1.0f / std::max(motion->GetInverseMass(), 1e-6f)
                             : 0.0f;
        callback(snapshot);
    }
}

void World::addForceAtPosition(BodyId body, const glm::vec3& force,
                               const glm::vec3& position) {
    if (!ownsBody(body)) {
        return;
    }
    impl_->physics_.GetBodyInterface().AddForce(JPH::BodyID(body.value_), toJolt(force),
                                                toJoltPosition(position));
}

void World::addImpulseAtPosition(BodyId body, const glm::vec3& impulse,
                                 const glm::vec3& position) {
    if (!ownsBody(body)) {
        return;
    }
    impl_->physics_.GetBodyInterface().AddImpulse(JPH::BodyID(body.value_), toJolt(impulse),
                                                  toJoltPosition(position));
}

void World::addImpulse(BodyId body, const glm::vec3& impulse) {
    if (!ownsBody(body)) {
        return;
    }
    impl_->physics_.GetBodyInterface().AddImpulse(JPH::BodyID(body.value_), toJolt(impulse));
}

void World::setLinearVelocity(BodyId body, const glm::vec3& velocity) {
    if (!ownsBody(body)) {
        return;
    }
    impl_->physics_.GetBodyInterface().SetLinearVelocity(JPH::BodyID(body.value_),
                                                         toJolt(velocity));
}

std::uint32_t World::createJoint(const JointDesc& desc) {
    if (!ownsBody(desc.body_a_) ||
        (desc.body_b_.valid() && !ownsBody(desc.body_b_))) {
        return 0;
    }

    JPH::BodyInterface& body_interface = impl_->physics_.GetBodyInterface();
    JPH::BodyID body_a_id(desc.body_a_.value_);
    JPH::BodyID body_b_id = desc.body_b_.valid() ? JPH::BodyID(desc.body_b_.value_)
                                                 : JPH::BodyID();
    JPH::BodyID anchor_body = JPH::BodyID();

    if (!desc.body_b_.valid()) {
        // 世界锚点：静态传感器小球（不参与碰撞响应，只作为约束的另一端）
        JPH::BodyCreationSettings anchor_settings(
            new JPH::SphereShape(0.02f), toJoltPosition(desc.anchor_b_),
            JPH::Quat::sIdentity(), JPH::EMotionType::Static, layers::NON_MOVING);
        anchor_settings.mIsSensor = true;
        anchor_body = body_interface.CreateAndAddBody(anchor_settings,
                                                      JPH::EActivation::DontActivate);
        if (anchor_body.IsInvalid()) {
            return 0;
        }
        body_b_id = anchor_body;
    }

    JPH::Constraint* constraint = nullptr;
    {
        // 同一线程不能嵌套持有两个 PerBody 写锁：用批量锁一次锁住两端
        const JPH::BodyID body_ids[2] = {body_a_id, body_b_id};
        JPH::BodyLockMultiWrite lock(impl_->physics_.GetBodyLockInterface(), body_ids, 2);
        JPH::Body* body_a = lock.GetBody(0);
        JPH::Body* body_b = lock.GetBody(1);
        if (body_a == nullptr || body_b == nullptr) {
            if (!anchor_body.IsInvalid()) {
                body_interface.RemoveBody(anchor_body);
                body_interface.DestroyBody(anchor_body);
            }
            return 0;
        }

        glm::vec3 axis = desc.axis_;
        if (glm::dot(axis, axis) < 1e-6f) {
            axis = {0.0f, 1.0f, 0.0f};
        }
        axis = glm::normalize(axis);
        // 与轴垂直的参考法线（Hinge/SwingTwist 要求两个轴正交）
        glm::vec3 normal = glm::cross(axis, glm::vec3{0.0f, 1.0f, 0.0f});
        if (glm::dot(normal, normal) < 1e-6f) {
            normal = glm::cross(axis, glm::vec3{1.0f, 0.0f, 0.0f});
        }
        normal = glm::normalize(normal);

        switch (desc.type_) {
            case JointDesc::Type::Distance: {
                JPH::DistanceConstraintSettings settings;
                settings.mSpace = JPH::EConstraintSpace::WorldSpace;
                settings.mPoint1 = toJoltPosition(desc.anchor_a_);
                settings.mPoint2 = toJoltPosition(desc.anchor_b_);
                settings.mMinDistance = std::max(desc.min_distance_, 0.0f);
                settings.mMaxDistance = std::max(desc.max_distance_, settings.mMinDistance);
                constraint = new JPH::DistanceConstraint(*body_a, *body_b, settings);
                break;
            }
            case JointDesc::Type::Hinge: {
                JPH::HingeConstraintSettings settings;
                settings.mSpace = JPH::EConstraintSpace::WorldSpace;
                settings.mPoint1 = toJoltPosition(desc.anchor_a_);
                settings.mPoint2 = toJoltPosition(desc.anchor_b_);
                settings.mHingeAxis1 = toJolt(axis);
                settings.mHingeAxis2 = toJolt(axis);
                settings.mNormalAxis1 = toJolt(normal);
                settings.mNormalAxis2 = toJolt(normal);
                settings.mLimitsMin =
                    glm::radians(std::clamp(desc.min_angle_degrees_, -180.0f, 0.0f));
                settings.mLimitsMax =
                    glm::radians(std::clamp(desc.max_angle_degrees_, 0.0f, 180.0f));
                settings.mMaxFrictionTorque = 0.0f;
                settings.mMotorSettings =
                    JPH::MotorSettings(10.0f, 2.0f, desc.motor_max_force_, desc.motor_max_force_);
                auto* hinge = new JPH::HingeConstraint(*body_a, *body_b, settings);
                if (desc.motor_enabled_) {
                    hinge->SetMotorState(JPH::EMotorState::Velocity);
                    hinge->SetTargetAngularVelocity(desc.motor_target_velocity_);
                }
                constraint = hinge;
                break;
            }
            case JointDesc::Type::Slider: {
                JPH::SliderConstraintSettings settings;
                settings.mSpace = JPH::EConstraintSpace::WorldSpace;
                // Slider 的约束从 body1 求解，body1 应为较重的一端；
                // 世界锚点（静态体，无限质量）必须作为 body1，否则动态体被拉向锚点
                const bool anchor_swap = !desc.body_b_.valid();
                JPH::Body* slider_body1 = anchor_swap ? body_b : body_a;
                JPH::Body* slider_body2 = anchor_swap ? body_a : body_b;
                settings.mPoint1 = toJoltPosition(anchor_swap ? desc.anchor_b_ : desc.anchor_a_);
                settings.mPoint2 = toJoltPosition(anchor_swap ? desc.anchor_a_ : desc.anchor_b_);
                settings.SetSliderAxis(toJolt(axis));
                settings.mLimitsMin = desc.limits_min_;
                settings.mLimitsMax = std::max(desc.limits_max_, desc.limits_min_);
                settings.mMotorSettings =
                    JPH::MotorSettings(10.0f, 2.0f, desc.motor_max_force_, desc.motor_max_force_);
                auto* slider = new JPH::SliderConstraint(*slider_body1, *slider_body2, settings);
                if (desc.motor_enabled_) {
                    slider->SetMotorState(JPH::EMotorState::Velocity);
                    slider->SetTargetVelocity(desc.motor_target_velocity_);
                }
                constraint = slider;
                break;
            }
            case JointDesc::Type::SixDof: {
                JPH::SixDOFConstraintSettings settings;
                settings.mSpace = JPH::EConstraintSpace::WorldSpace;
                settings.mPosition1 = toJoltPosition(desc.anchor_a_);
                settings.mPosition2 = toJoltPosition(desc.anchor_b_);
                using EAxis = JPH::SixDOFConstraintSettings::EAxis;
                for (int i = 0; i < 3; ++i) {
                    const auto translation =
                        static_cast<EAxis>(static_cast<int>(EAxis::TranslationX) + i);
                    const auto rotation =
                        static_cast<EAxis>(static_cast<int>(EAxis::RotationX) + i);
                    // 自由轴 = 限制范围 -inf..inf；锁定 = 0..0
                    settings.SetLimitedAxis(translation, desc.six_dof_linear_free_[i] ? -1e30f : 0.0f,
                                            desc.six_dof_linear_free_[i] ? 1e30f : 0.0f);
                    settings.SetLimitedAxis(rotation, desc.six_dof_angular_free_[i] ? -1e30f : 0.0f,
                                            desc.six_dof_angular_free_[i] ? 1e30f : 0.0f);
                }
                constraint = new JPH::SixDOFConstraint(*body_a, *body_b, settings);
                break;
            }
            case JointDesc::Type::SwingTwist: {
                JPH::SwingTwistConstraintSettings settings;
                settings.mSpace = JPH::EConstraintSpace::WorldSpace;
                settings.mPosition1 = toJoltPosition(desc.anchor_a_);
                settings.mPosition2 = toJoltPosition(desc.anchor_b_);
                settings.mTwistAxis1 = toJolt(axis);
                settings.mTwistAxis2 = toJolt(axis);
                settings.mPlaneAxis1 = toJolt(normal);
                settings.mPlaneAxis2 = toJolt(normal);
                settings.mSwingType = JPH::ESwingType::Cone;
                const float swing =
                    glm::radians(std::clamp(desc.swing_limit_degrees_, 0.0f, 180.0f));
                settings.mNormalHalfConeAngle = swing;
                settings.mPlaneHalfConeAngle = swing;
                settings.mTwistMinAngle =
                    glm::radians(std::clamp(desc.twist_min_degrees_, -180.0f, 0.0f));
                settings.mTwistMaxAngle =
                    glm::radians(std::clamp(desc.twist_max_degrees_, 0.0f, 180.0f));
                constraint = new JPH::SwingTwistConstraint(*body_a, *body_b, settings);
                break;
            }
        }
    }

    if (constraint == nullptr) {
        return 0;
    }
    impl_->physics_.AddConstraint(constraint);
    impl_->constraints_.push_back(JPH::Ref<JPH::Constraint>(constraint));
    impl_->anchor_bodies_.push_back(anchor_body);
    return static_cast<std::uint32_t>(impl_->constraints_.size());  // 句柄 = 索引 + 1
}

void World::destroyJoint(std::uint32_t joint) {
    if (joint == 0 || joint > impl_->constraints_.size()) {
        return;
    }
    const std::size_t index = joint - 1;
    JPH::Ref<JPH::Constraint>& constraint = impl_->constraints_[index];
    if (constraint != nullptr) {
        impl_->physics_.RemoveConstraint(constraint.GetPtr());
        constraint = nullptr;
    }
    const JPH::BodyID anchor = impl_->anchor_bodies_[index];
    if (!anchor.IsInvalid()) {
        auto& body_interface = impl_->physics_.GetBodyInterface();
        body_interface.RemoveBody(anchor);
        body_interface.DestroyBody(anchor);
        impl_->anchor_bodies_[index] = JPH::BodyID();
    }
}

bool World::overlapSphere(const glm::vec3& center, float radius) const {
    const JPH::SphereShape sphere(radius);
    const JPH::CollideShapeSettings settings;
    JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
    impl_->physics_.GetNarrowPhaseQuery().CollideShape(
        &sphere, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(toJoltPosition(center)),
        settings, JPH::RVec3::sZero(), collector);
    return collector.HadHit();
}

bool World::overlapBox(const glm::vec3& center, const glm::vec3& half_extent,
                       const glm::quat& rotation) const {
    return !overlapBoxUsers(center, half_extent, rotation).empty();
}

std::vector<std::uint64_t> World::overlapBoxUsers(const glm::vec3& center,
                                                  const glm::vec3& half_extent,
                                                  const glm::quat& rotation) const {
    const JPH::BoxShape box(JPH::Vec3(std::max(half_extent.x, 0.01f),
                                      std::max(half_extent.y, 0.01f),
                                      std::max(half_extent.z, 0.01f)));
    const JPH::CollideShapeSettings settings;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
    const JPH::RMat44 transform =
        JPH::RMat44::sRotationTranslation(toJolt(rotation), toJoltPosition(center));
    impl_->physics_.GetNarrowPhaseQuery().CollideShape(&box, JPH::Vec3::sReplicate(1.0f),
                                                       transform, settings, JPH::RVec3::sZero(),
                                                       collector);

    std::vector<std::uint64_t> users;
    users.reserve(collector.mHits.size());
    for (const JPH::CollideShapeResult& hit : collector.mHits) {
        const std::uint64_t user = impl_->userDataOf(hit.mBodyID2);
        if (user != 0) {
            users.push_back(user);
        }
    }
    return users;
}

bool World::raycast(const glm::vec3& from, const glm::vec3& to, float& out_distance) const {
    const glm::vec3 delta = to - from;
    const float length = glm::length(delta);
    if (length < 1e-6f) {
        return false;
    }
    const JPH::RRayCast ray(toJoltPosition(from), toJolt(delta));
    JPH::RayCastResult result;
    if (!impl_->physics_.GetNarrowPhaseQuery().CastRay(ray, result)) {
        return false;
    }
    out_distance = result.mFraction * length;
    return true;
}

std::unique_ptr<Character> World::createCharacter(const CharacterDesc& desc) {
    auto character = std::make_unique<Character>();
    character->impl_->physics = &impl_->physics_;
    character->impl_->temp_allocator = &impl_->temp_allocator_;
    character->impl_->gravity_ = impl_->desc_.gravity_;

    const float radius = std::max(desc.radius_, 0.05f);
    const float total_height = std::max(desc.height_, radius * 2.0f + 0.1f);
    const float half_cylinder = std::max((total_height - radius * 2.0f) * 0.5f, 0.01f);
    // 胶囊底部在原点（脚底）：中心上移 radius + half_cylinder
    const JPH::Vec3 center_offset(0.0f, radius + half_cylinder, 0.0f);
    const auto* capsule = new JPH::CapsuleShape(half_cylinder, radius);
    const auto* offset_shape =
        new JPH::RotatedTranslatedShape(center_offset, JPH::Quat::sIdentity(), capsule);

    JPH::CharacterVirtualSettings settings;
    settings.mMaxSlopeAngle = glm::radians(std::clamp(desc.max_slope_degrees_, 1.0f, 89.0f));
    settings.mShape = offset_shape;
    settings.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
    settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -radius);
    // 内部刚体：让角色能被触发区/查询感知，也能推开动态物体
    settings.mInnerBodyShape = offset_shape;
    settings.mInnerBodyLayer = layers::MOVING;

    character->impl_->character = std::make_unique<JPH::CharacterVirtual>(
        &settings, toJoltPosition(desc.position_), JPH::Quat::sIdentity(), desc.user_data_,
        &impl_->physics_);
    OW_LOG_INFO("角色创建：半径 {:.2f}，总高 {:.2f}", radius, total_height);
    return character;
}

std::size_t World::bodyCount() const {
    return impl_->user_bodies_.size();
}

const glm::vec3& World::gravity() const noexcept {
    return impl_->desc_.gravity_;
}

Character::Character() : impl_(std::make_unique<Impl>()) {}

Character::~Character() = default;

void Character::setVelocity(const glm::vec3& horizontal_velocity) {
    impl_->horizontal_velocity_ = horizontal_velocity;
}

void Character::setVerticalVelocity(float speed) {
    if (impl_->character == nullptr) {
        return;
    }
    const JPH::Vec3 velocity = impl_->character->GetLinearVelocity();
    impl_->character->SetLinearVelocity(
        JPH::Vec3(velocity.GetX(), speed, velocity.GetZ()));
}

void Character::setGravityScale(float scale) {
    impl_->gravity_scale_ = std::clamp(scale, 0.0f, 4.0f);
}

void Character::requestJump(float speed) {
    impl_->jump_speed_ = speed;
    impl_->jump_requested_ = true;
}

void Character::update(float delta_seconds) {
    if (impl_->character == nullptr || impl_->physics == nullptr) {
        return;
    }
    JPH::CharacterVirtual& character = *impl_->character;
    JPH::Vec3 velocity = character.GetLinearVelocity();
    float vertical = velocity.GetY();
    if (character.IsSupported() && vertical < 0.0f) {
        vertical = 0.0f;
    }
    if (impl_->jump_requested_) {
        if (character.IsSupported()) {
            vertical = impl_->jump_speed_;
        }
        impl_->jump_requested_ = false;
    }
    vertical += impl_->gravity_.y * impl_->gravity_scale_ * delta_seconds;

    character.SetLinearVelocity(
        JPH::Vec3(impl_->horizontal_velocity_.x, vertical, impl_->horizontal_velocity_.z));

    JPH::CharacterVirtual::ExtendedUpdateSettings settings;
    JPH::BroadPhaseLayerFilter broadphase_filter;
    JPH::ObjectLayerFilter object_filter;
    JPH::BodyFilter body_filter;
    JPH::ShapeFilter shape_filter;
    character.ExtendedUpdate(delta_seconds, toJolt(impl_->gravity_), settings, broadphase_filter,
                             object_filter, body_filter, shape_filter, *impl_->temp_allocator);
}

glm::vec3 Character::velocity() const {
    if (impl_->character == nullptr) {
        return {};
    }
    return fromJolt(impl_->character->GetLinearVelocity());
}

glm::vec3 Character::position() const {
    if (impl_->character == nullptr) {
        return {};
    }
    return fromJoltPosition(impl_->character->GetPosition());
}

bool Character::onGround() const {
    return impl_->character != nullptr && impl_->character->IsSupported();
}

} // namespace ow::physics
