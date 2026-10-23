// 触发区域插件：每帧用盒形重叠查询更新 TriggerBox::occupied_。
// 依赖：Context.physics（主程序注入的 ow::physics::World）。

#include "trigger_box.hpp"

#include <stdexcept>

#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

namespace {

struct SensorModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        if (context.physics == nullptr) {
            throw std::runtime_error("physics_sensor 需要 Context.physics");
        }
        world_ = context.physics;
        OW_LOG_INFO("[physics_sensor] 触发区域插件启动");
    }

    void onUpdate(const ow::plugin::Context& context, float /*delta_seconds*/) override {
        if (world_ == nullptr || context.scene == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* trigger = entity.get<physics_plugin::TriggerBox>();
                if (trigger == nullptr) {
                    return;
                }
                const glm::mat4 matrix = entity.transform().matrix();
                const glm::vec3 center(matrix[3]);
                // 用 Transform 的旋转（矩阵提取会被非均匀缩放污染）
                const glm::quat rotation = entity.transform().rotation_;
                const auto overlaps =
                    world_->overlapBoxUsers(center, trigger->half_extent_, rotation);
                trigger->occupied_ = !overlaps.empty();
                trigger->overlap_count_ = static_cast<int>(overlaps.size());
            });
    }

    void onStop(const ow::plugin::Context& /*context*/) override {
        world_ = nullptr;
        OW_LOG_INFO("[physics_sensor] 触发区域插件关闭");
    }

private:
    ow::physics::World* world_ = nullptr;
};

} // namespace

namespace physics_plugin {

void toJson(const TriggerBox& trigger, ow::scene::Json& json) {
    json["half_extent"] = {trigger.half_extent_.x, trigger.half_extent_.y,
                           trigger.half_extent_.z};
}

void fromJson(TriggerBox& trigger, const ow::scene::Json& json) {
    const auto value = json.find("half_extent");
    if (value == json.end() || !value->is_array() || value->size() != 3) {
        return;
    }
    trigger.half_extent_ = {(*value)[0].get<float>(), (*value)[1].get<float>(),
                            (*value)[2].get<float>()};
}

} // namespace physics_plugin

OW_PLUGIN(physics_sensor, SensorModule);
OW_REGISTER_COMPONENT_SERIALIZED(trigger_box, physics_plugin::TriggerBox);
