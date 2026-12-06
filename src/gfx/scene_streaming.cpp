// 场景分块流送实现：距离触发、后台解析、主线程挂载/卸载、引用计数。

#include "ow/gfx/scene_streaming.hpp"

#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_loader.hpp"
#include "ow/gfx/image_decode.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/streamed_mesh_pool.hpp"

#include <chrono>

#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <utility>

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_loader.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/log.hpp"
#include "ow/scene/serialize.hpp"
#include "ow/task.hpp"

namespace ow::gfx {
namespace {

// "primitive:cube:<half>" → CPU 立方体数据（供引擎侧按资产名生成）
bool generatePrimitiveCube(const std::string& name, std::vector<Vertex>& vertices,
                           std::vector<std::uint32_t>& indices) {
    constexpr std::string_view kPrefix = "primitive:cube:";
    if (name.rfind(kPrefix, 0) != 0) {
        return false;
    }
    float half = 0.5f;
    try {
        half = std::stof(name.substr(kPrefix.size()));
    } catch (...) {
        return false;
    }
    if (!(half > 0.0f)) {
        return false;
    }
    const glm::vec3 white{1.0f};
    vertices = {
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, white},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, white},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{half, half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{-half, half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, -half, half}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}, white},
    };
    indices = {0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
               12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23};
    return true;
}

} // namespace

SceneStreamer::SceneStreamer(TaskScheduler& scheduler, scene::Scene& scene,
                             asset::AssetManager& assets)
    : loader_(std::make_unique<asset::AsyncLoader>(scheduler)), scene_(scene),
      assets_(assets) {}

SceneStreamer::~SceneStreamer() {
    // 卸载所有仍挂载/预热的块：释放实体并移除分块独占资产
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        if (cells_[index]->state_ != CellState::Unloaded) {
            unload(index);
        }
    }
}

void SceneStreamer::addCell(const glm::vec3& center, float radius, std::string scene_file,
                            std::vector<std::string> owned_assets, AssetPrepareFn prepare) {
    auto cell = std::make_unique<Cell>();
    cell->center_ = center;
    cell->radius_ = radius;
    cell->scene_file_ = std::move(scene_file);
    cell->owned_assets_ = std::move(owned_assets);
    cell->prepare_ = std::move(prepare);
    cells_.push_back(std::move(cell));
}

std::size_t SceneStreamer::cellCount() const noexcept {
    return cells_.size();
}

void SceneStreamer::update(const glm::vec3& camera_position, float load_radius,
                           float preload_radius, float unload_radius) {
    loader_->poll();
    // 预加载半径至少覆盖加载半径，避免语义倒挂
    preload_radius = std::max(preload_radius, load_radius);
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        Cell& cell = *cells_[index];
        const float distance = distanceTo(cell, camera_position);
        const bool in_load = distance <= load_radius + cell.radius_;
        const bool in_preload = distance <= preload_radius + cell.radius_;
        const bool outside_unload = distance > unload_radius + cell.radius_;

        // 已挂载/已预热的块远离后卸载（释放实体与资产引用）
        if ((cell.state_ == CellState::Loaded || cell.state_ == CellState::Preloaded) &&
            outside_unload) {
            unload(index);
            continue;
        }
        // 在途解析远离后不再挂载（完成时转 Preloaded 保留解析结果）
        if (cell.state_ == CellState::Preloading && outside_unload) {
            cell.want_mount_ = false;
            continue;
        }
        if (in_load) {
            cell.want_mount_ = true;
            if (cell.state_ == CellState::Unloaded) {
                cell.state_ = CellState::Queued;  // 进入优先级队列
            } else if (cell.state_ == CellState::Preloaded && cell.specs_ != nullptr &&
                       !cell.pending_assets_) {
                // 预加载命中且资产已就绪：直接挂载
                mount(index, *cell.specs_);
                cell.specs_.reset();
                cell.state_ = CellState::Loaded;
                OW_LOG_INFO("场景分块挂载（预加载命中）：{}（{} 实体）", cell.scene_file_,
                            cell.entities_.size());
            }
        } else if (in_preload && cell.state_ == CellState::Unloaded) {
            cell.want_mount_ = false;  // 纯预热：解析后不挂载
            cell.state_ = CellState::Queued;
        } else if (!in_load) {
            cell.want_mount_ = false;  // 离开加载半径：保留 Preloaded 规格
        }
    }

    // 优先级队列：等待解析的块按距离升序，每帧提交固定预算
    std::vector<std::pair<float, std::size_t>> queued;
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        if (cells_[index]->state_ == CellState::Queued) {
            queued.emplace_back(distanceTo(*cells_[index], camera_position), index);
        }
    }
    std::sort(queued.begin(), queued.end());

    // 分帧资产上传：在时间预算内推进各分块的 pending step
    const auto asset_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::microseconds(static_cast<long long>(asset_budget_ms_ * 1000.0f));
    for (auto& cell : cells_) {
        if (!cell->pending_assets_) {
            continue;
        }
        if (std::chrono::steady_clock::now() >= asset_deadline) {
            break;
        }
        if (cell->pending_assets_(assets_)) {
            cell->pending_assets_ = {};
        }
    }
    // 资产就绪且在加载半径内的预加载块：本帧挂载
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        Cell& cell = *cells_[index];
        if (cell.state_ != CellState::Preloaded || cell.specs_ == nullptr ||
            cell.pending_assets_ || !cell.want_mount_) {
            continue;
        }
        if (std::chrono::steady_clock::now() >= asset_deadline) {
            break;  // 本帧预算已用完：挂载延后到下一帧
        }
        if (distanceTo(cell, camera_position) <= load_radius + cell.radius_) {
            mount(index, *cell.specs_);
            OW_LOG_INFO("场景分块已挂载：{}（{} 实体）", cell.scene_file_,
                        cell.entities_.size());
        }
    }

    // 自适应预算：队列越长单帧提交越多（上限 4）；在途任务接近上限时暂停，
    // 相机跳变后大面积待加载也能在少量帧内完成，同时不压垮后台队列
    std::size_t submit_count = 0;
    if (!queued.empty()) {
        submit_count =
            std::clamp(queued.size(), std::size_t{1}, std::size_t{kMaxSubmitsPerUpdate});
        const std::size_t in_flight = loader_->pendingCount();
        if (in_flight >= kMaxInFlightPrepares) {
            submit_count = 0;
        } else {
            submit_count = std::min(submit_count, kMaxInFlightPrepares - in_flight);
        }
    }
    for (std::size_t i = 0; i < submit_count; ++i) {
        submitPrepare(queued[i].second);
    }
}

void SceneStreamer::update(const glm::vec3& camera_position, float load_radius,
                           float unload_radius) {
    update(camera_position, load_radius, load_radius, unload_radius);
}

void SceneStreamer::waitAll() {
    loader_->waitAll();
}

SceneStreamer::Stats SceneStreamer::stats() const noexcept {
    Stats result;
    for (const std::unique_ptr<Cell>& cell : cells_) {
        switch (cell->state_) {
        case CellState::Loaded:
            ++result.loaded_cells_;
            result.entities_ += cell->entities_.size();
            break;
        case CellState::Preloaded:
            ++result.preloaded_cells_;
            break;
        case CellState::Preloading:
            ++result.loading_cells_;
            break;
        case CellState::Queued:
            ++result.queued_cells_;
            break;
        case CellState::Unloaded:
            break;
        }
    }
    return result;
}

float SceneStreamer::distanceTo(const Cell& cell, const glm::vec3& position) noexcept {
    return glm::length(cell.center_ - position);
}

void SceneStreamer::submitPrepare(std::size_t index) {
    Cell* cell = cells_[index].get();
    cell->state_ = CellState::Preloading;
    auto specs = std::make_shared<std::vector<MountSpec>>();
    auto prepared_assets = std::make_shared<std::function<bool(asset::AssetManager&)>>();
    const std::string path = cell->scene_file_;
    const AssetPrepareFn prepare = cell->prepare_;
    rhi::Device* primitive_device = primitive_device_;
    StreamedMeshPool* primitive_pool = primitive_pool_;

    // 后台：解析场景文件为实体模板（纯 CPU，不触碰 Scene/GPU），
    // 再执行分块资产准备（应用回调优先；否则引擎按图元资产名生成）
    loader_->submit(
        [specs, path, prepare, prepared_assets, primitive_device, primitive_pool] {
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

            if (prepare) {
                *prepared_assets = prepare();
            } else if (primitive_pool != nullptr && primitive_device != nullptr) {
                // 引擎侧图元：扫描 mesh 组件的 asset 名并生成 CPU 数据
                struct PartJob {
                    std::shared_ptr<std::vector<Vertex>> vertices_;
                    std::shared_ptr<std::vector<std::uint32_t>> indices_;
                    std::shared_ptr<ModelMaterial> material_;
                };
                struct PrimitiveJob {
                    std::string name_;
                    std::string material_name_;
                    std::vector<PartJob> parts_;
                };
                const auto has_model_extension = [](const std::string& name) {
                    const auto ends = [&name](std::string_view suffix) {
                        return name.size() >= suffix.size() &&
                               name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
                    };
                    return ends(".obj") || ends(".gltf") || ends(".glb") || ends(".fbx");
                };
                auto jobs = std::make_shared<std::vector<PrimitiveJob>>();
                for (const MountSpec& spec : *specs) {
                    for (const auto& [component_name, json_text] : spec.components_) {
                        if (component_name != "mesh") {
                            continue;
                        }
                        try {
                            const scene::Json json = scene::Json::parse(json_text);
                            const std::string asset = json.value("asset", std::string{});
                            const std::string material_name =
                                json.value("material", std::string{});
                            std::vector<PartJob> part_jobs;
                            auto vertices = std::make_shared<std::vector<Vertex>>();
                            auto indices = std::make_shared<std::vector<std::uint32_t>>();
                            if (generatePrimitiveCube(asset, *vertices, *indices)) {
                                part_jobs.push_back({std::move(vertices), std::move(indices),
                                                     nullptr});
                            } else if (has_model_extension(asset)) {
                                for (const SubMeshData& part : loadModelParts(asset)) {
                                    if (part.geometry_.vertices_.empty() ||
                                        part.geometry_.indices_.empty()) {
                                        continue;
                                    }
                                    part_jobs.push_back(
                                        {std::make_shared<std::vector<Vertex>>(
                                             part.geometry_.vertices_),
                                         std::make_shared<std::vector<std::uint32_t>>(
                                             part.geometry_.indices_),
                                         std::make_shared<ModelMaterial>(part.material_)});
                                }
                            }
                            if (!part_jobs.empty()) {
                                jobs->push_back({asset, material_name, std::move(part_jobs)});
                            }
                        } catch (...) {
                            // 非 JSON 或解析失败：挂载时按普通资产解析
                        }
                    }
                }
                if (!jobs->empty()) {
                    struct State {
                        std::size_t next_ = 0;
                        std::shared_ptr<Mesh> mesh_;
                        // 分帧材质上传：material_ 非空时 texture_stage_ 指向下一张贴图
                        std::shared_ptr<Material> material_;
                        std::size_t material_part_ = 0;
                        std::size_t texture_stage_ = 0;
                        bool model_material_ = false;
                    };
                    auto state = std::make_shared<State>();
                    *prepared_assets = [jobs, state, primitive_device, primitive_pool, specs](
                                           asset::AssetManager& assets) -> bool {
                        while (state->next_ < jobs->size()) {
                            const PrimitiveJob& job = (*jobs)[state->next_];
                            const std::size_t part_count = job.parts_.size();
                            const std::string material_base = job.material_name_.empty()
                                                                  ? job.name_ + ".mat"
                                                                  : job.material_name_;
                            const auto part_mesh_name = [&](std::size_t i) {
                                return part_count > 1
                                           ? job.name_ + "#" + std::to_string(i)
                                           : job.name_;
                            };
                            const auto part_material_name = [&](std::size_t i) {
                                return part_count > 1
                                           ? material_base + "#" + std::to_string(i)
                                           : material_base;
                            };
                            for (std::size_t i = 0; i < part_count; ++i) {
                                // 正在分帧上传的材质属于 material_part_；
                                // 之前的 part 资产已注册，直接跳过
                                if (state->material_ != nullptr && i < state->material_part_) {
                                    continue;
                                }
                                const PartJob& part = job.parts_[i];
                                const std::string mesh_name = part_mesh_name(i);
                                if (assets.find<Mesh>(mesh_name) == nullptr) {
                                    if (state->mesh_ == nullptr) {
                                        state->mesh_ = Mesh::createStreamed(
                                            *primitive_device, *primitive_pool,
                                            static_cast<std::uint32_t>(
                                                part.vertices_->size()),
                                            static_cast<std::uint32_t>(
                                                part.indices_->size()));
                                    }
                                    if (!state->mesh_->uploadVertexRange(0, *part.vertices_)) {
                                        return false;
                                    }
                                    if (!state->mesh_->uploadIndexRange(0, *part.indices_)) {
                                        return false;
                                    }
                                    state->mesh_->finalizeStreamed(
                                        static_cast<std::uint32_t>(part.vertices_->size()),
                                        static_cast<std::uint32_t>(part.indices_->size()));
                                    assets.add<Mesh>(mesh_name, state->mesh_);
                                    state->mesh_.reset();
                                }
                                const std::string material_name = part_material_name(i);
                                if (assets.find<Material>(material_name) == nullptr) {
                                    if (state->material_ == nullptr) {
                                        state->material_ = std::make_shared<Material>();
                                        state->material_->base_color_ = glm::vec3(0.8f);
                                        state->material_part_ = i;
                                        state->texture_stage_ = 0;
                                        // 识别加载器的默认空材质（OBJ 无 MTL 时）：
                                        // 空名 + 白色 + 默认 PBR 参数 + 无贴图
                                        const bool has_model_material =
                                            part.material_ != nullptr &&
                                            (!part.material_->name_.empty() ||
                                             part.material_->albedo_image_ != nullptr ||
                                             part.material_->normal_image_ != nullptr ||
                                             part.material_->metallic_roughness_image_ != nullptr ||
                                             part.material_->emissive_image_ != nullptr ||
                                             part.material_->emissive_color_ != glm::vec3(0.0f) ||
                                             (part.material_->base_color_ != glm::vec4(1.0f)) ||
                                             part.material_->metallic_ != 0.0f ||
                                             part.material_->roughness_ != 0.5f ||
                                             part.material_->alpha_cutoff_ != 0.0f ||
                                             part.material_->alpha_blend_);
                                        state->model_material_ = has_model_material;
                                        if (has_model_material) {
                                            const ModelMaterial& source = *part.material_;
                                            auto material = state->material_;
                                            material->base_color_ = glm::vec3(source.base_color_);
                                            material->metallic_ = source.metallic_;
                                            material->roughness_ = source.roughness_;
                                            material->alpha_cutoff_ = source.alpha_cutoff_;
                                            material->double_sided_ = source.double_sided_;
                                            // glTF BLEND：alpha 必须小于 1 才会走透明 pass；
                                            // 贴图 alpha 由着色器乘进输出
                                            if (source.alpha_blend_) {
                                                material->alpha_ =
                                                    std::min(source.base_color_.a, 0.99f);
                                            }
                                            if (source.emissive_image_ != nullptr) {
                                                material->emissive_factor_ =
                                                    source.emissive_color_;
                                            } else if (source.emissive_color_ != glm::vec3(0.0f)) {
                                                // 无贴图：renderer 会用 emission_ 生成 1x1 HDR 纹理
                                                material->emission_ = source.emissive_color_;
                                            }
                                        } else if (material_name.rfind("color:", 0) == 0) {
                                            float channels[3] = {0.8f, 0.8f, 0.8f};
                                            std::sscanf(material_name.c_str() + 6, "%f,%f,%f",
                                                        &channels[0], &channels[1], &channels[2]);
                                            state->material_->base_color_ =
                                                glm::vec3(channels[0], channels[1], channels[2]);
                                        }
                                    }
                                    auto material = state->material_;
                                    const ModelMaterial* source = part.material_.get();
                                    const auto stage_texture =
                                        [&](const std::shared_ptr<ModelImage>& image, bool srgb,
                                            std::shared_ptr<Texture>& target,
                                            const char* suffix) -> bool {
                                            if (!state->model_material_ || source == nullptr ||
                                                target != nullptr || image == nullptr ||
                                                image->pixels_.empty()) {
                                                return false;
                                            }
                                            target = createTextureFromImage(
                                                *primitive_device, *image, srgb);
                                            assets.add<Texture>(material_name + suffix, target);
                                            return true;
                                        };
                                    bool uploaded_texture = false;
                                    while (state->texture_stage_ < 5 && !uploaded_texture) {
                                        const std::size_t stage = state->texture_stage_++;
                                        if (!state->model_material_ || source == nullptr) {
                                            continue;
                                        }
                                        switch (stage) {
                                        case 0:
                                            uploaded_texture = stage_texture(
                                                source->albedo_image_, true, material->albedo_,
                                                ".albedo");
                                            break;
                                        case 1:
                                            uploaded_texture = stage_texture(
                                                source->normal_image_, false, material->normal_,
                                                ".normal");
                                            break;
                                        case 2:
                                            uploaded_texture = stage_texture(
                                                source->metallic_roughness_image_, false,
                                                material->metallic_roughness_, ".orm");
                                            break;
                                        case 3:
                                            uploaded_texture = stage_texture(
                                                source->occlusion_image_, false,
                                                material->occlusion_, ".occlusion");
                                            break;
                                        case 4:
                                            uploaded_texture = stage_texture(
                                                source->emissive_image_, true, material->emissive_,
                                                ".emissive");
                                            break;
                                        default:
                                            break;
                                        }
                                    }
                                    if (uploaded_texture) {
                                        return false;  // 下一帧继续下一张贴图
                                    }
                                    // 材质贴图全部就绪：计算 SDF 代表色并注册
                                    if (state->model_material_ && source != nullptr &&
                                        source->emissive_image_ != nullptr) {
                                        const ModelImage& image = *source->emissive_image_;
                                        const std::size_t pixels = static_cast<std::size_t>(
                                                                      image.width_) *
                                                                  image.height_;
                                        glm::vec3 average{0.0f};
                                        if (pixels > 0) {
                                            // 只采样最多 64K 个像素做 SDF 代表色，
                                            // 避免 4K 自发光贴图在主线程逐像素扫描
                                            const std::size_t step =
                                                std::max<std::size_t>(1, pixels / 65536);
                                            double red = 0.0;
                                            double green = 0.0;
                                            double blue = 0.0;
                                            std::size_t sampled = 0;
                                            for (std::size_t p = 0; p < pixels; p += step) {
                                                const auto rgba = imagePixel8(
                                                    image,
                                                    static_cast<std::uint32_t>(p % image.width_),
                                                    static_cast<std::uint32_t>(p / image.width_));
                                                red += rgba[0];
                                                green += rgba[1];
                                                blue += rgba[2];
                                                ++sampled;
                                            }
                                            const double scale =
                                                1.0 / (static_cast<double>(sampled) * 255.0);
                                            average = glm::vec3(
                                                static_cast<float>(red * scale),
                                                static_cast<float>(green * scale),
                                                static_cast<float>(blue * scale));
                                        }
                                        material->emission_ =
                                            average * source->emissive_color_;
                                    }
                                    assets.add<Material>(material_name, material);
                                    state->material_.reset();
                                    state->texture_stage_ = 0;
                                    state->model_material_ = false;
                                    return false;  // 每个新材质让出一次
                                }
                            }
                            if (part_count > 1) {
                                // 多材质保留：同一实体写入子网格列表
                                for (std::size_t s = 0; s < specs->size(); ++s) {
                                    MountSpec& spec = (*specs)[s];
                                    for (auto& entry : spec.components_) {
                                        if (entry.first != "mesh") {
                                            continue;
                                        }
                                        const scene::Json json = scene::Json::parse(entry.second);
                                        if (json.value("asset", std::string{}) != job.name_) {
                                            continue;
                                        }
                                        scene::Json mesh_json;
                                        scene::Json submeshes = scene::Json::array();
                                        for (std::size_t i = 0; i < part_count; ++i) {
                                            scene::Json part_json;
                                            part_json["asset"] = part_mesh_name(i);
                                            part_json["material"] = part_material_name(i);
                                            submeshes.push_back(std::move(part_json));
                                        }
                                        mesh_json["submeshes"] = std::move(submeshes);
                                        entry.second = mesh_json.dump();
                                        break;
                                    }
                                }
                            }
                            ++state->next_;
                        }
                        return true;
                    };
                }
            }
            },
        [this, index, specs, path, prepared_assets](std::exception_ptr error) {
            Cell& target = *cells_[index];
            if (error) {
                OW_LOG_ERROR("场景分块加载失败（将重试）：{}", path);
                target.state_ = CellState::Unloaded;
                return;
            }
            target.specs_ = specs;
            target.pending_assets_ = std::move(*prepared_assets);
            if (target.want_mount_ && !target.pending_assets_) {
                // 无资产准备：保持原有行为，解析完成立即挂载
                mount(index, *specs);
                target.specs_.reset();
                target.state_ = CellState::Loaded;
                OW_LOG_INFO("场景分块已挂载：{}（{} 实体）", path, target.entities_.size());
            } else {
                target.state_ = CellState::Preloaded;
                OW_LOG_INFO("场景分块解析完成：{}（{} 实体，资产{}）", path, specs->size(),
                            target.pending_assets_ ? "待上传" : "就绪");
            }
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
    cell.specs_.reset();
    cell.pending_assets_ = {};  // 丢弃未注册的准备结果
    cell.want_mount_ = false;
    cell.state_ = CellState::Unloaded;
    // Pool 延迟回收：立即 collect 释放组件与资产引用（流送卸载的语义要求）
    scene_.collect();
    // 分块独占资产：移除注册表引用，若无其他持有者则立即释放
    for (const std::string& name : cell.owned_assets_) {
        assets_.remove(name);
    }
}

} // namespace ow::gfx
