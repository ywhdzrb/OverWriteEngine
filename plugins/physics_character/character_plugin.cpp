// 角色控制器插件：CharacterBody 组件 ↔ ow::physics::Character 同步。
// 依赖：Context.physics（主程序注入的 ow::physics::World）。
// 角色内部刚体带实体 key 作为 user_data，触发区可以检测到角色。

#include "character_body.hpp"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_map>

#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

namespace {

std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) | handle.index;
}

struct CharacterModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        if (context.physics == nullptr) {
            throw std::runtime_error("physics_character 需要 Context.physics");
        }
        world_ = context.physics;
        OW_LOG_INFO("[physics_character] 角色控制器插件启动");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (world_ == nullptr || context.scene == nullptr) {
            return;
        }
        ow::scene::Scene& scene = *context.scene;

        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                ow::scene::Entity& entity) {
            auto* body = entity.get<physics_plugin::CharacterBody>();
            if (body == nullptr) {
                return;
            }
            const std::uint64_t key = entityKey(handle);
            auto it = characters_.find(key);
            if (it == characters_.end()) {
                ow::physics::CharacterDesc desc{};
                desc.position_ = entity.transform().position_;
                desc.radius_ = body->radius_;
                desc.height_ = body->height_;
                desc.user_data_ = key;  // 触发区/查询用
                auto character = world_->createCharacter(desc);
                if (character == nullptr) {
                    OW_LOG_ERROR("[physics_character] 角色创建失败");
                    return;
                }
                it = characters_.emplace(key, std::move(character)).first;
            }

            ow::physics::Character& character = *it->second;
            character.setVelocity(body->velocity_);
            if (body->jump_requested_) {
                character.requestJump(body->jump_speed_);
                body->jump_requested_ = false;
            }
            character.update(delta_seconds);

            entity.transform().position_ = character.position();
            body->on_ground_ = character.onGround();
            body->velocity_y_ = character.velocity().y;
        });

        // 实体销毁/组件移除：回收角色
        for (auto it = characters_.begin(); it != characters_.end();) {
            const ow::scene::Entity* entity = scene.getEntity(
                ow::life::Handle<ow::scene::Entity>{static_cast<std::uint32_t>(it->first),
                                                    static_cast<std::uint32_t>(it->first >> 32U)});
            if (entity == nullptr || entity->get<physics_plugin::CharacterBody>() == nullptr) {
                it = characters_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void onStop(const ow::plugin::Context& /*context*/) override {
        characters_.clear();
        world_ = nullptr;
        OW_LOG_INFO("[physics_character] 角色控制器插件关闭");
    }

private:
    ow::physics::World* world_ = nullptr;
    std::unordered_map<std::uint64_t, std::unique_ptr<ow::physics::Character>> characters_;
};

} // namespace

namespace physics_plugin {

void toJson(const CharacterBody& body, ow::scene::Json& json) {
    json["radius"] = body.radius_;
    json["height"] = body.height_;
    json["jump_speed"] = body.jump_speed_;
}

void fromJson(CharacterBody& body, const ow::scene::Json& json) {
    body.radius_ = json.value("radius", body.radius_);
    body.height_ = json.value("height", body.height_);
    body.jump_speed_ = json.value("jump_speed", body.jump_speed_);
}

} // namespace physics_plugin

OW_PLUGIN(physics_character, CharacterModule);
OW_REGISTER_COMPONENT_SERIALIZED(character_body, physics_plugin::CharacterBody);
