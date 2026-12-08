// 预碎裂破坏插件实现：碎块刚体生成、径向冲量、矩阵同步与生命周期清理。

#include "fracture_component.hpp"

#define GLM_ENABLE_EXPERIMENTAL
#include <cmath>
#include <unordered_set>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <ow/plugin/plugin.hpp>
#include <ow/scene/serialize.hpp>

namespace {

std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) |
           static_cast<std::uint64_t>(handle.index);
}

} // namespace

namespace physics_fracture {

std::size_t FractureSystem::shatter(ow::physics::World& world, ow::scene::Scene& scene,
                                    ow::life::Handle<ow::scene::Entity> entity,
                                    const glm::vec3& origin, float strength) {
    ow::scene::Entity* root = scene.getEntity(entity);
    if (root == nullptr) {
        return 0;
    }
    auto* component = root->get<FractureComponent>();
    if (component == nullptr || component->shattered_ || component->pieces_.empty()) {
        return 0;
    }
    if (world_ != &world) {
        states_.clear();
        world_ = &world;
    }

    glm::vec3 root_position{0.0f};
    glm::quat root_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 root_scale{1.0f};
    glm::vec3 skew{0.0f};
    glm::vec4 perspective{0.0f};
    glm::decompose(scene.worldMatrix(entity), root_scale, root_rotation, root_position, skew,
                   perspective);
    if (glm::dot(root_rotation, root_rotation) < 1e-8f) {
        root_rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    } else {
        root_rotation = glm::normalize(root_rotation);
    }

    const std::uint64_t key = entityKey(entity);
    State& state = states_[key];
    state.bodies_.reserve(component->pieces_.size());
    state.matrices_.reserve(component->pieces_.size());
    const float safe_strength = std::max(0.0f, strength);
    for (std::size_t index = 0; index < component->pieces_.size(); ++index) {
        const PieceDesc& piece = component->pieces_[index];
        const glm::vec3 position = root_position + root_rotation * piece.offset_;
        const glm::quat rotation = glm::normalize(root_rotation * piece.rotation_);

        ow::physics::BodyDesc desc{};
        desc.shape_.type_ = ow::physics::ShapeType::Box;
        desc.shape_.half_extent_ = glm::max(glm::abs(piece.half_extent_), glm::vec3(0.01f));
        desc.position_ = position;
        desc.rotation_ = rotation;
        desc.friction_ = std::max(0.0f, piece.friction_);
        desc.restitution_ = 0.15f;
        glm::vec3 direction = position - origin;
        if (glm::dot(direction, direction) < 1e-6f) {
            direction = {0.0f, 1.0f, 0.0f};
        }
        direction = glm::normalize(direction);
        // 冲量受质量影响很大；碎块直接给初速度，保证不同尺寸的物体散开程度一致
        desc.initial_velocity_ =
            direction * (safe_strength * component->impulse_scale_ * 0.75f);
        const std::uint64_t piece_user_data =
            key ^ (static_cast<std::uint64_t>(index + 1U) * 0x9E3779B97F4A7C15ULL);
        const ow::physics::BodyId body = world.createBody(desc, piece_user_data);
        if (!body.valid()) {
            continue;
        }
        state.bodies_.push_back(body);
        state.matrices_.push_back(glm::translate(glm::mat4(1.0f), position) *
                                  glm::mat4_cast(rotation));
    }
    component->shattered_ = true;
    component->piece_matrices_ = state.matrices_;
    return state.bodies_.size();
}

void FractureSystem::update(ow::physics::World& world, ow::scene::Scene& scene) {
    if (world_ != &world) {
        states_.clear();
        world_ = &world;
    }
    std::unordered_set<std::uint64_t> seen;
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            ow::scene::Entity& entity) {
        auto* component = entity.get<FractureComponent>();
        if (component == nullptr || !component->shattered_) {
            return;
        }
        const std::uint64_t key = entityKey(handle);
        seen.insert(key);
        const auto found = states_.find(key);
        if (found == states_.end()) {
            return;
        }
        State& state = found->second;
        state.matrices_.resize(state.bodies_.size());
        for (std::size_t index = 0; index < state.bodies_.size(); ++index) {
            const glm::vec3 position = world.bodyPosition(state.bodies_[index]);
            const glm::quat rotation = world.bodyRotation(state.bodies_[index]);
            state.matrices_[index] =
                glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
        }
        component->piece_matrices_ = state.matrices_;
    });

    for (auto iterator = states_.begin(); iterator != states_.end();) {
        if (seen.contains(iterator->first)) {
            ++iterator;
            continue;
        }
        destroyState(world, iterator->second);
        iterator = states_.erase(iterator);
    }
}

void FractureSystem::shutdown(ow::physics::World& world) {
    if (world_ != &world) {
        states_.clear();
        world_ = nullptr;
        return;
    }
    for (auto& [key, state] : states_) {
        (void)key;
        destroyState(world, state);
    }
    states_.clear();
    world_ = nullptr;
}

std::size_t FractureSystem::bodyCount() const noexcept {
    std::size_t count = 0;
    for (const auto& [key, state] : states_) {
        (void)key;
        count += state.bodies_.size();
    }
    return count;
}

void FractureSystem::destroyState(ow::physics::World& world, State& state) {
    for (ow::physics::BodyId body : state.bodies_) {
        world.destroyBody(body);
    }
    state.bodies_.clear();
    state.matrices_.clear();
}

} // namespace physics_fracture

namespace {

struct FractureModule final : ow::plugin::Module {
    physics_fracture::FractureSystem system_;

    void onUpdate(const ow::plugin::Context& context, float /*delta_seconds*/) override {
        if (context.scene == nullptr || context.physics == nullptr) {
            return;
        }
        system_.update(*context.physics, *context.scene);
    }

    void onStop(const ow::plugin::Context& context) override {
        if (context.physics != nullptr) {
            system_.shutdown(*context.physics);
        }
    }
};

} // namespace

namespace physics_fracture {

void toJson(const FractureComponent& component, ow::scene::Json& json) {
    ow::scene::Json pieces = ow::scene::Json::array();
    for (const PieceDesc& piece : component.pieces_) {
        ow::scene::Json item;
        item["offset"] = {piece.offset_.x, piece.offset_.y, piece.offset_.z};
        item["rotation"] = {piece.rotation_.w, piece.rotation_.x, piece.rotation_.y,
                            piece.rotation_.z};
        item["half_extent"] = {piece.half_extent_.x, piece.half_extent_.y, piece.half_extent_.z};
        item["friction"] = piece.friction_;
        pieces.push_back(std::move(item));
    }
    json["pieces"] = std::move(pieces);
    json["impulse_scale"] = component.impulse_scale_;
}

void fromJson(FractureComponent& component, const ow::scene::Json& json) {
    component.pieces_.clear();
    component.piece_matrices_.clear();
    component.shattered_ = false;
    const auto pieces = json.find("pieces");
    if (pieces != json.end() && pieces->is_array()) {
        const auto read_vec3 = [](const ow::scene::Json& value, const glm::vec3& fallback) {
            if (!value.is_array() || value.size() != 3) {
                return fallback;
            }
            return glm::vec3{value[0].get<float>(), value[1].get<float>(),
                             value[2].get<float>()};
        };
        for (const auto& item : *pieces) {
            if (!item.is_object()) {
                continue;
            }
            PieceDesc piece;
            const auto offset = item.find("offset");
            if (offset != item.end()) {
                piece.offset_ = read_vec3(*offset, piece.offset_);
            }
            const auto rotation = item.find("rotation");
            if (rotation != item.end() && rotation->is_array() && rotation->size() == 4) {
                piece.rotation_ = glm::quat{(*rotation)[0].get<float>(),
                                            (*rotation)[1].get<float>(),
                                            (*rotation)[2].get<float>(),
                                            (*rotation)[3].get<float>()};
            }
            const auto half_extent = item.find("half_extent");
            if (half_extent != item.end()) {
                piece.half_extent_ = read_vec3(*half_extent, piece.half_extent_);
            }
            const auto friction = item.find("friction");
            if (friction != item.end() && friction->is_number()) {
                piece.friction_ = friction->get<float>();
            }
            component.pieces_.push_back(std::move(piece));
        }
    }
    const auto impulse_scale = json.find("impulse_scale");
    if (impulse_scale != json.end() && impulse_scale->is_number()) {
        component.impulse_scale_ = impulse_scale->get<float>();
    }
}

} // namespace physics_fracture

OW_PLUGIN(physics_fracture, FractureModule);
OW_REGISTER_COMPONENT_SERIALIZED(physics_fracture, physics_fracture::FractureComponent);
