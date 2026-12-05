// 场景分块流送实现：距离触发、后台解析、主线程挂载/卸载、引用计数。

#include "ow/gfx/scene_streaming.hpp"

#include <cmath>
#include <exception>
#include <format>
#include <utility>

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/log.hpp"
#include "ow/scene/serialize.hpp"
#include "ow/task.hpp"

namespace ow::gfx {

SceneStreamer::SceneStreamer(TaskScheduler& scheduler, scene::Scene& scene,
                             asset::AssetManager& assets)
    : loader_(std::make_unique<asset::AsyncLoader>(scheduler)), scene_(scene),
      assets_(assets) {}

SceneStreamer::~SceneStreamer() = default;  // loader_ 先析构：排空回调后 Cell 才销毁

void SceneStreamer::addCell(const glm::vec3& center, float radius, std::string scene_file) {
    auto cell = std::make_unique<Cell>();
    cell->center_ = center;
    cell->radius_ = radius;
    cell->scene_file_ = std::move(scene_file);
    cells_.push_back(std::move(cell));
}

std::size_t SceneStreamer::cellCount() const noexcept {
    return cells_.size();
}

void SceneStreamer::update(const glm::vec3& camera_position, float load_radius,
                           float unload_radius) {
    loader_->poll();
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        Cell& cell = *cells_[index];
        const float distance = distanceTo(cell, camera_position);
        if (cell.state_ == CellState::Unloaded && distance <= load_radius + cell.radius_) {
            submitLoad(index);
        } else if (cell.state_ == CellState::Loaded &&
                   distance > unload_radius + cell.radius_) {
            unload(index);
        }
    }
}

void SceneStreamer::waitAll() {
    loader_->waitAll();
}

SceneStreamer::Stats SceneStreamer::stats() const noexcept {
    Stats result;
    for (const std::unique_ptr<Cell>& cell : cells_) {
        if (cell->state_ == CellState::Loaded) {
            ++result.loaded_cells_;
            result.entities_ += cell->entities_.size();
        } else if (cell->state_ == CellState::Loading) {
            ++result.loading_cells_;
        }
    }
    return result;
}

float SceneStreamer::distanceTo(const Cell& cell, const glm::vec3& position) noexcept {
    return glm::length(cell.center_ - position);
}

void SceneStreamer::submitLoad(std::size_t index) {
    Cell* cell = cells_[index].get();
    cell->state_ = CellState::Loading;
    auto specs = std::make_shared<std::vector<MountSpec>>();
    const std::string path = cell->scene_file_;

    // 后台：解析场景文件为实体模板（纯 CPU，不触碰 Scene/GPU）
    loader_->submit(
        [specs, path] {
            scene::Scene temp;
            scene::loadSceneFile(temp, path);
            temp.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
                MountSpec spec;
                spec.transform_ = entity.transform();
                spec.visible_ = entity.visible();
                // 通用组件提取：按注册表编解码序列化为 JSON 文本，
                // 后台只做纯 CPU 转换，不触碰 GPU/主场景
                entity.forEachComponent([&](const scene::Component& component) {
                    const scene::ComponentRegistry::Info info =
                        scene::ComponentRegistry::describe(component);
                    if (info.name_.empty() || info.codec_.save_ == nullptr) {
                        OW_LOG_WARN("场景分块跳过不可序列化组件：{}",
                                    info.name_.empty() ? "未注册" : info.name_);
                        return;
                    }
                    try {
                        spec.components_.emplace_back(std::string(info.name_),
                                                      info.codec_.save_(component));
                    } catch (const std::exception& error) {
                        OW_LOG_WARN("场景分块组件序列化失败（{}）：{}", info.name_,
                                    error.what());
                    }
                });
                specs->push_back(std::move(spec));
            });
        },
        [this, index, specs, path](std::exception_ptr error) {
            Cell& target = *cells_[index];
            if (error) {
                OW_LOG_ERROR("场景分块加载失败（将重试）：{}", path);
                target.state_ = CellState::Unloaded;
                return;
            }
            mount(index, *specs);
            OW_LOG_INFO("场景分块已挂载：{}（{} 实体）", path, target.entities_.size());
        });
}

void SceneStreamer::mount(std::size_t index, const std::vector<MountSpec>& specs) {
    Cell& cell = *cells_[index];
    for (const MountSpec& spec : specs) {
        const life::Handle<scene::Entity> handle = scene_.createEntity();
        scene::Entity* entity = scene_.getEntity(handle);
        if (entity == nullptr) {
            continue;
        }
        entity->transform() = spec.transform_;
        entity->setVisible(spec.visible_);
        // 按注册名重建组件并恢复字段（序列化只保存资产名，指针由解析补充）
        for (const auto& [name, text] : spec.components_) {
            scene::Component* component = entity->createComponent(name);
            if (component == nullptr) {
                OW_LOG_WARN("场景分块组件类型未注册：{}", name);
                continue;
            }
            const scene::ComponentRegistry::Info info =
                scene::ComponentRegistry::describe(*component);
            if (info.codec_.load_ == nullptr) {
                OW_LOG_WARN("场景分块组件缺少反序列化编解码：{}", name);
                continue;
            }
            info.codec_.load_(*component, text);
        }
        // 共享资产引用按资产名解析：引用计数随实体生死自动增减
        gfx::resolveEntityAssets(*entity, assets_);
        cell.entities_.push_back(handle);
    }
    cell.state_ = CellState::Loaded;
}

void SceneStreamer::unload(std::size_t index) noexcept {
    Cell& cell = *cells_[index];
    for (const life::Handle<scene::Entity>& handle : cell.entities_) {
        scene_.destroyEntity(handle);
    }
    cell.entities_.clear();
    cell.state_ = CellState::Unloaded;
    // Pool 延迟回收：立即 collect 释放组件与资产引用（流送卸载的语义要求）
    scene_.collect();
}

} // namespace ow::gfx
