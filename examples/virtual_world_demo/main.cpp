// 虚拟大世界示例：流送分块 + 真实 cluster 几何 + GPU 逐簇剔除
// + 相机跟随 SDF clipmap + 屏幕空间 GI + 时间累积。
// 设计目标：
//   - 启动不等待：分块解析、资产上传、首次 SDF 构建都在帧循环内推进
//   - 每个流送分块携带 patch/cube 网格，挂载后按网格构建 cluster（真实虚拟几何）
//   - GPU 剔除默认开启；结尾用 CPU 逐簇路径做像素对照
//   - 自测模式（--frames N）断言：验证层零错误、CPU/GPU 像素一致、
//     主线程帧预算、流送/SDF/GI 全链路发生
// 运行：ow_virtual_world_demo [--frames N] [--no-validation]；ESC 退出。

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/clusterized_mesh.hpp>
#include <ow/gfx/gi_pass.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/post_process.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/gfx/sdf_clipmap.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

using ow::gfx::MeshCluster;
using ow::gfx::Vertex;

constexpr int kCellGrid = 5;             // 5×5 分块
constexpr float kCellSpacing = 30.0f;    // 分块间距（世界坐标）
constexpr float kLoadRadius = 36.0f;
constexpr float kUnloadRadius = 50.0f;
constexpr int kPatchGrid = 8;            // 每块地面 8×8 四边形 = 128 三角形

struct Options {
    int frames = 0;
    bool validation = true;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--help") {
            std::printf("用法：ow_virtual_world_demo [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

struct Geometry {
    std::vector<Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

// 以原点为中心的地面网格（尺寸正好覆盖一个分块，相邻块无缝）
Geometry makePatch() {
    const float half = kCellSpacing * 0.5f;
    Geometry data;
    data.vertices_.reserve((kPatchGrid + 1) * (kPatchGrid + 1));
    for (int z = 0; z <= kPatchGrid; ++z) {
        for (int x = 0; x <= kPatchGrid; ++x) {
            const float fx = static_cast<float>(x) / kPatchGrid;
            const float fz = static_cast<float>(z) / kPatchGrid;
            Vertex vertex;
            vertex.position_ = {fx * kCellSpacing - half, 0.0f, fz * kCellSpacing - half};
            vertex.normal_ = {0.0f, 1.0f, 0.0f};
            vertex.uv_ = {fx, fz};
            vertex.color_ = {0.45f, 0.5f, 0.42f};
            data.vertices_.push_back(vertex);
        }
    }
    data.indices_.reserve(kPatchGrid * kPatchGrid * 6);
    for (int z = 0; z < kPatchGrid; ++z) {
        for (int x = 0; x < kPatchGrid; ++x) {
            const std::uint32_t i0 =
                static_cast<std::uint32_t>(z * (kPatchGrid + 1) + x);
            const std::uint32_t i1 = i0 + 1;
            const std::uint32_t i2 = i0 + static_cast<std::uint32_t>(kPatchGrid + 1);
            const std::uint32_t i3 = i2 + 1;
            data.indices_.insert(data.indices_.end(), {i0, i2, i1, i1, i2, i3});
        }
    }
    return data;
}

std::string cellPath(int x, int z) {
    return "/tmp/opencode/virtual_world_cells/cell_" + std::to_string(x) + "_" +
           std::to_string(z) + ".json";
}

glm::vec3 cellCenter(int x, int z) {
    return {static_cast<float>(x - kCellGrid / 2) * kCellSpacing, 0.0f,
            static_cast<float>(z - kCellGrid / 2) * kCellSpacing};
}

// 生成 25 个分块场景文件。位置写世界坐标（流送挂载不叠加分块中心）。
void generateCellFiles() {
    std::filesystem::create_directories("/tmp/opencode/virtual_world_cells");
    for (int z = 0; z < kCellGrid; ++z) {
        for (int x = 0; x < kCellGrid; ++x) {
            ow::scene::Scene cell;
            const glm::vec3 center = cellCenter(x, z);

            const auto patch = cell.createEntity();
            cell.getEntity(patch)->transform().position_ = center;
            cell.getEntity(patch)->add<ow::gfx::MeshComponent>(nullptr, nullptr, "patch",
                                                               "patch_mat");

            const auto tower_a = cell.createEntity();
            cell.getEntity(tower_a)->transform().position_ = center + glm::vec3(-6.0f, 2.0f, -6.0f);
            cell.getEntity(tower_a)->transform().scale_ = {1.8f, 4.0f, 1.8f};
            cell.getEntity(tower_a)->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube",
                                                                 "cube_mat_a");

            const auto tower_b = cell.createEntity();
            cell.getEntity(tower_b)->transform().position_ = center + glm::vec3(6.0f, 1.2f, 6.0f);
            cell.getEntity(tower_b)->transform().scale_ = {1.2f, 2.4f, 1.2f};
            cell.getEntity(tower_b)->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube",
                                                                 "cube_mat_b");

            ow::scene::saveSceneFile(cell, cellPath(x, z));
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    using namespace ow;

    const Options options = parseOptions(argc, argv);
    generateCellFiles();

    try {
        gfx::Platform platform;
        gfx::Window window("OW 虚拟大世界", 960, 540);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = options.validation,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            OW_LOG_ERROR("Vulkan 设备创建失败");
            return 1;
        }

        asset::AssetManager assets;
        const Geometry patch_geometry = makePatch();
        const auto patch_mesh = std::make_shared<gfx::Mesh>(
            *device, patch_geometry.vertices_, patch_geometry.indices_);
        assets.add("patch", patch_mesh);
        auto patch_material = std::make_shared<gfx::Material>();
        patch_material->base_color_ = glm::vec3(0.45f, 0.5f, 0.42f);
        patch_material->specular_ = 0.15f;
        assets.add("patch_mat", patch_material);

        const auto cube_mesh = gfx::Mesh::createCube(*device);
        assets.add("cube", cube_mesh);
        auto cube_material_a = std::make_shared<gfx::Material>();
        cube_material_a->base_color_ = glm::vec3(0.75f, 0.35f, 0.18f);
        cube_material_a->specular_ = 0.2f;
        assets.add("cube_mat_a", cube_material_a);
        auto cube_material_b = std::make_shared<gfx::Material>();
        cube_material_b->base_color_ = glm::vec3(0.2f, 0.45f, 0.7f);
        cube_material_b->specular_ = 0.2f;
        assets.add("cube_mat_b", cube_material_b);

        TaskScheduler scheduler(3);
        scene::Scene scene;
        gfx::SceneStreamer streamer(scheduler, scene, assets);
        streamer.setAssetUploadBudgetMs(1.0f);
        for (int z = 0; z < kCellGrid; ++z) {
            for (int x = 0; x < kCellGrid; ++x) {
                streamer.addCell(cellCenter(x, z), 16.0f, cellPath(x, z));
            }
        }

        gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
        renderer.setSunDirection(glm::normalize(glm::vec3(0.35f, 0.85f, 0.4f)));
        renderer.setSunColor({1.0f, 0.97f, 0.92f}, 1.5f);
        renderer.setAmbient({0.08f, 0.09f, 0.12f});

        gfx::Camera camera;
        camera.setPerspective(50.0f, 0.1f, 300.0f);
        camera.setAspectRatio(static_cast<float>(device->extent().width_) /
                              static_cast<float>(device->extent().height_));
        camera.setPosition({22.0f, 10.0f, 0.0f});
        camera.setTarget({0.0f, 2.0f, 0.0f});

        // 动态刚体：8 个 box 从空中落到物理地面，参与 GPU cluster 剔除与 SDF/GI。
        // 只使用 Jolt World，不依赖玩法插件；一个 box 用自发光材质验证材质→SDF 通道。
        constexpr int kDynamicBoxes = 8;
        std::vector<glm::vec3> box_spawns = {
            {-6.0f, 4.0f, -6.0f}, {-2.0f, 5.0f, -6.0f}, {2.0f, 6.0f, -6.0f},
            {6.0f, 4.0f, -6.0f},  {-6.0f, 5.0f, 6.0f},  {-2.0f, 6.0f, 6.0f},
            {2.0f, 4.0f, 6.0f},   {6.0f, 5.0f, 6.0f}};
        physics::World physics_world({.gravity_ = {0.0f, -9.81f, 0.0f},
                                      .create_ground_plane_ = true});
        const auto dynamic_box_clusters =
            gfx::buildMeshClusters(cube_mesh->cpuVertices(), cube_mesh->cpuIndices(), 8);
        auto glow_material = std::make_shared<gfx::Material>();
        glow_material->base_color_ = glm::vec3(0.8f, 0.4f, 0.2f);
        glow_material->emission_ = glm::vec3(2.0f, 0.2f, 0.1f);
        std::vector<life::Handle<scene::Entity>> box_handles;
        std::vector<physics::BodyId> box_bodies;
        for (int i = 0; i < kDynamicBoxes; ++i) {
            const auto handle = scene.createEntity();
            auto& entity = *scene.getEntity(handle);
            entity.transform().position_ = box_spawns[static_cast<std::size_t>(i)];
            auto& component = entity.add<gfx::MeshComponent>(
                cube_mesh, i == 0 ? glow_material : cube_material_a, "cube", "cube_mat_a");
            component.clusters_ = dynamic_box_clusters;
            physics::BodyDesc body_desc{};
            body_desc.shape_.type_ = physics::ShapeType::Box;
            body_desc.shape_.half_extent_ = {0.5f, 0.5f, 0.5f};
            body_desc.position_ = box_spawns[static_cast<std::size_t>(i)];
            body_desc.friction_ = 0.7f;
            body_desc.restitution_ = 0.1f;
            box_bodies.push_back(physics_world.createBody(body_desc,
                                                          static_cast<std::uint64_t>(i) + 1U));
            box_handles.push_back(handle);
        }

        // Hinge：静态锚点 + 水平木板，重力使其绕 Z 轴摆下
        const auto hinge_anchor_handle = scene.createEntity();
        scene.getEntity(hinge_anchor_handle)->transform().position_ = {0.0f, 6.0f, 0.0f};
        physics::BodyDesc anchor_desc{};
        anchor_desc.shape_.half_extent_ = {0.1f, 0.1f, 0.1f};
        anchor_desc.position_ = {0.0f, 6.0f, 0.0f};
        anchor_desc.dynamic_ = false;
        const physics::BodyId hinge_anchor = physics_world.createBody(anchor_desc, 100U);

        const auto plank_handle = scene.createEntity();
        auto& plank_entity = *scene.getEntity(plank_handle);
        plank_entity.transform().position_ = {1.5f, 5.5f, 0.0f};
        plank_entity.transform().scale_ = {3.0f, 0.3f, 0.4f};
        auto& plank_component = plank_entity.add<gfx::MeshComponent>(
            cube_mesh, cube_material_b, "cube", "cube_mat_b");
        plank_component.clusters_ = dynamic_box_clusters;
        physics::BodyDesc plank_desc{};
        plank_desc.shape_.half_extent_ = {1.5f, 0.15f, 0.2f};
        plank_desc.position_ = {1.5f, 5.5f, 0.0f};
        plank_desc.friction_ = 0.4f;
        plank_desc.restitution_ = 0.1f;
        const physics::BodyId plank_body = physics_world.createBody(plank_desc, 101U);
        physics::JointDesc hinge{};
        hinge.type_ = physics::JointDesc::Type::Hinge;
        hinge.body_a_ = hinge_anchor;
        hinge.body_b_ = plank_body;
        hinge.anchor_a_ = {0.0f, 5.5f, 0.0f};
        hinge.anchor_b_ = {0.0f, 5.5f, 0.0f};
        hinge.axis_ = {0.0f, 0.0f, 1.0f};
        const std::uint32_t hinge_joint = physics_world.createJoint(hinge);

        // 角色控制器 + 可视化胶囊（box 网格）
        const auto character_handle = scene.createEntity();
        auto& character_entity = *scene.getEntity(character_handle);
        character_entity.transform().position_ = {8.0f, 0.85f, 0.0f};
        character_entity.transform().scale_ = {0.7f, 1.7f, 0.7f};
        auto& character_component = character_entity.add<gfx::MeshComponent>(
            cube_mesh, cube_material_a, "cube", "cube_mat_a");
        character_component.clusters_ = dynamic_box_clusters;
        auto character = physics_world.createCharacter(
            {.position_ = {8.0f, 0.1f, 0.0f}, .radius_ = 0.35f, .height_ = 1.7f});

        // 被 SDF clipmap 逐帧跟踪的动态实例 ID
        const auto sdf_instance_id = [](life::Handle<scene::Entity> handle) {
            return ((static_cast<std::uint64_t>(handle.index) << 32) ^
                    static_cast<std::uint64_t>(handle.generation)) +
                   1U;
        };
        std::vector<std::uint64_t> dynamic_instance_ids;
        for (const auto& handle : box_handles) {
            dynamic_instance_ids.push_back(sdf_instance_id(handle));
        }
        dynamic_instance_ids.push_back(sdf_instance_id(plank_handle));
        dynamic_instance_ids.push_back(sdf_instance_id(character_handle));

        // SDF clipmap：首次构建在后台，先用"远离表面"的占位体积启动渲染。
        constexpr std::uint32_t kSdfResolution = 32;
        constexpr float kSdfExtent = 24.0f;
        constexpr float kSdfMaxDistance = 3.0f;
        gfx::SceneSdfClipmap clipmap(scheduler, {
                                                    .resolution_ = kSdfResolution,
                                                    .extent_ = kSdfExtent,
                                                    .recenter_fraction_ = 0.25f,
                                                    .sdf_max_distance_ = kSdfMaxDistance,
                                                });
        rhi::TextureDesc sdf_desc{};
        sdf_desc.size_ = {kSdfResolution, kSdfResolution};
        sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
        sdf_desc.volume_ = true;
        sdf_desc.depth_ = kSdfResolution;
        sdf_desc.generateMipmaps_ = false;
        std::vector<float> fallback_pixels(
            static_cast<std::size_t>(kSdfResolution) * kSdfResolution * kSdfResolution * 4U,
            kSdfMaxDistance);
        for (std::size_t i = 0; i < fallback_pixels.size(); i += 4U) {
            fallback_pixels[i + 1U] = 0.4f;
            fallback_pixels[i + 2U] = 0.42f;
            fallback_pixels[i + 3U] = 0.4f;
        }
        sdf_desc.pixels_ = std::as_bytes(std::span(fallback_pixels));
        auto sdf_texture = std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));
        glm::vec3 sdf_bounds_min = glm::vec3(-kSdfExtent * 0.5f);
        glm::vec3 sdf_bounds_size = glm::vec3(kSdfExtent);
        renderer.setSceneSdf(sdf_texture, glm::min(sdf_bounds_min, sdf_bounds_min + sdf_bounds_size),
                             glm::max(sdf_bounds_min, sdf_bounds_min + sdf_bounds_size));

        rhi::Extent2D extent = device->extent();
        auto color_target = device->createRenderTarget(
            {.size_ = extent, .format_ = device->swapchainFormat()});
        auto depth_target = device->createRenderTarget(
            {.size_ = extent, .format_ = rhi::RenderTargetFormat::Depth32Float});
        gfx::GiPass gi_pass(*device, OW_SHADER_DIR, extent);
        gfx::PostProcess post_process(*device, OW_SHADER_DIR, extent);
        window.setRelativeMouseMode(false);

        // 分块挂载后按网格构建 cluster（同网格只算一次）
        struct ClusterCacheEntry {
            std::uint64_t revision_ = 0;
            std::vector<MeshCluster> clusters_;
        };
        std::unordered_map<const gfx::Mesh*, ClusterCacheEntry> cluster_cache;
        std::size_t clusterized_entities = 0;
        const auto clusterize_scene = [&]() {
            scene.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& entity) {
                auto* component = entity.get<gfx::MeshComponent>();
                if (component == nullptr || component->mesh_ == nullptr ||
                    !component->clusters_.empty()) {
                    return;
                }
                const std::span<const Vertex> vertices = component->mesh_->cpuVertices();
                const std::span<const std::uint32_t> indices = component->mesh_->cpuIndices();
                if (vertices.empty() || indices.empty()) {
                    return;
                }
                const gfx::Mesh* mesh = component->mesh_.get();
                auto& cached = cluster_cache[mesh];
                if (cached.clusters_.empty() ||
                    cached.revision_ != component->mesh_->revision()) {
                    cached.clusters_ = gfx::buildMeshClusters(vertices, indices, 8);
                    cached.revision_ = component->mesh_->revision();
                }
                component->clusters_ = cached.clusters_;
                ++clusterized_entities;
            });
        };

        input::Input input;
        std::vector<double> main_thread_ms;
        std::size_t max_loaded_cells = 0;
        int first_cell_frame = -1;
        int first_sdf_frame = -1;
        int sdf_applies = 0;
        int dynamic_sdf_updates = 0;
        int gi_frames = 0;
        int frame = 0;
        bool gi_enabled = true;
        const auto start_time = std::chrono::steady_clock::now();

        while (!window.closeRequested()) {
            input.beginFrame();
            gfx::WindowEvent event;
            while (window.pollEvent(event)) {
                input.processEvent(event);
            }
            if (input.keyPressed(input::Key::Escape)) {
                window.requestClose();
                break;
            }
            if (input.keyPressed(input::Key::Space)) {
                gi_enabled = !gi_enabled;
            }

            const float angle = options.frames > 0
                                    ? static_cast<float>(frame) * 0.055f
                                    : std::chrono::duration<float>(
                                          std::chrono::steady_clock::now() - start_time)
                                              .count() *
                                          0.14f;
            camera.setPosition({std::cos(angle) * 22.0f, 10.0f, std::sin(angle) * 22.0f});
            camera.setTarget({0.0f, 2.0f, 0.0f});

            // 主线程每帧工作：流送推进 + 新分块 cluster 化 + SDF 提交/应用。
            // 冷启动不等待：首次分块解析和首次 SDF 构建都在这里异步推进。
            const auto main_start = std::chrono::steady_clock::now();
            physics_world.step(1.0f / 60.0f);
            for (std::size_t i = 0; i < box_handles.size(); ++i) {
                auto* box = scene.getEntity(box_handles[i]);
                box->transform().position_ = physics_world.bodyPosition(box_bodies[i]);
                box->transform().rotation_ = physics_world.bodyRotation(box_bodies[i]);
            }
            {
                auto* plank = scene.getEntity(plank_handle);
                plank->transform().position_ = physics_world.bodyPosition(plank_body);
                plank->transform().rotation_ = physics_world.bodyRotation(plank_body);
            }
            character->setVelocity({2.0f, 0.0f, 0.0f});
            character->update(1.0f / 60.0f);
            {
                auto* visual = scene.getEntity(character_handle);
                visual->transform().position_ =
                    character->position() + glm::vec3(0.0f, 0.85f, 0.0f);
            }
            streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
            clusterize_scene();
            const std::size_t loaded_cells = streamer.stats().loaded_cells_;
            if (loaded_cells > 0 && first_cell_frame < 0) {
                first_cell_frame = frame;
            }
            max_loaded_cells = std::max(max_loaded_cells, loaded_cells);
            if (clipmap.update(camera.position(), scene, dynamic_instance_ids)) {
                if (clipmap.lastRebuildStats().dynamic_update_) {
                    ++dynamic_sdf_updates;
                }
                device->updateTexture(sdf_texture->rhiTexture(),
                                      std::as_bytes(std::span(clipmap.volume().pixels_)));
                sdf_bounds_min = clipmap.volume().bounds_min_;
                sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
                renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                                     sdf_bounds_min + sdf_bounds_size);
                ++sdf_applies;
                if (first_sdf_frame < 0) {
                    first_sdf_frame = frame;
                }
            }
            main_thread_ms.push_back(std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now() - main_start)
                                         .count());

            if (!device->beginFrame()) {
                continue;
            }
            if (device->extent().width_ != color_target->size().width_ ||
                device->extent().height_ != color_target->size().height_) {
                device->waitIdle();
                extent = device->extent();
                color_target = device->createRenderTarget(
                    {.size_ = extent, .format_ = device->swapchainFormat()});
                depth_target = device->createRenderTarget(
                    {.size_ = extent, .format_ = rhi::RenderTargetFormat::Depth32Float});
                gi_pass.resize(extent);
                post_process.resize(extent);
                camera.setAspectRatio(static_cast<float>(extent.width_) /
                                      static_cast<float>(extent.height_));
            }

            rhi::CommandList& commands = device->commandList();
            renderer.setGiTexture(gi_enabled && gi_pass.frameIndex() > 0 ? &gi_pass.result()
                                                                        : nullptr);
            renderer.renderShadow(commands, scene, camera);
            renderer.prepareClusterCulling(commands, scene, camera);

            std::array<rhi::RenderTarget*, 1> targets{color_target.get()};
            rhi::RenderPassDesc scene_pass{};
            scene_pass.color_targets_ = targets;
            scene_pass.depth_target_ = depth_target.get();
            scene_pass.clear_color_ = {
                .red_ = 0.04f, .green_ = 0.05f, .blue_ = 0.07f, .alpha_ = 1.0f};
            commands.beginPass(scene_pass);
            const gfx::RendererStats stats = renderer.render(commands, extent, scene, camera);
            commands.endPass();
            (void)stats;

            gi_pass.render(commands, *depth_target, sdf_texture->rhiTexture(), sdf_bounds_min,
                           sdf_bounds_size, camera.projectionMatrix() * camera.viewMatrix(),
                           camera.position());
            ++gi_frames;

            post_process.prepare(commands, *color_target);
            device->beginSwapchainPass();
            post_process.composite(commands, *color_target);
            device->endSwapchainPass();
            device->endFrame();

            ++frame;
            if (options.frames > 0 && frame >= options.frames) {
                break;
            }
        }

        // 结尾等待异步任务，应用最后一个 SDF 体积，再做 CPU/GPU 像素对照。
        streamer.waitAll();
        streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
        clusterize_scene();
        clipmap.wait();
        if (clipmap.hasVolume()) {
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().pixels_)));
            sdf_bounds_min = clipmap.volume().bounds_min_;
            sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
            renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                                 sdf_bounds_min + sdf_bounds_size);
            ++sdf_applies;
        }
        device->waitIdle();

            std::size_t settled_boxes = 0;
            for (const physics::BodyId body : box_bodies) {
                const float y = physics_world.bodyPosition(body).y;
                if (y > 0.35f && y < 0.9f) {
                    ++settled_boxes;
                }
            }
            float max_box_speed = 0.0f;
            physics_world.forEachDynamicBody([&](const physics::BodySnapshot& snapshot) {
                if (snapshot.user_data_ >= 1U &&
                    snapshot.user_data_ <= static_cast<std::uint64_t>(kDynamicBoxes)) {
                    max_box_speed =
                        std::max(max_box_speed, glm::length(snapshot.linear_velocity_));
                }
            });
            const glm::vec3 plank_position = physics_world.bodyPosition(plank_body);
            const glm::vec3 character_position = character->position();
            const bool character_grounded = character->onGround();
            bool material_emission_in_sdf = false;
            const std::vector<gfx::SdfMeshInstance> final_instances =
                gfx::collectSceneSdfInstances(scene);
            for (const gfx::SdfMeshInstance& instance : final_instances) {
                if (instance.emission_.x > 1.5f) {
                    material_emission_in_sdf = true;
                    break;
                }
            }
            std::printf("[INFO] 物理：落地 %zu/%d，box 最大速度 %.3f m/s，动态体 %zu，"
                        "木板 (%.2f,%.2f,%.2f)，角色 (%.2f,%.2f,%.2f) 贴地=%d\n",
                        settled_boxes, kDynamicBoxes, max_box_speed,
                        physics_world.bodyCount(), plank_position.x, plank_position.y,
                        plank_position.z, character_position.x, character_position.y,
                        character_position.z, static_cast<int>(character_grounded));

        int failures = 0;
        const auto check = [&](bool condition, const char* name) {
            if (condition) {
                std::printf("[OK] %s\n", name);
            } else {
                std::printf("[FAIL] %s\n", name);
                ++failures;
            }
        };

        if (options.frames > 0) {
            // 动态 SDF：相机靠近世界中心建立覆盖动态体的体积，移动一个 box，
            // 在同一体积上做 delta 重建，断言 SDF 变化且只更新移动实例。
            camera.setPosition({0.0f, 8.0f, 14.0f});
            camera.setTarget({0.0f, 2.0f, 0.0f});
            (void)clipmap.update(camera.position(), scene);
            clipmap.wait();
            const std::vector<float> sdf_before = clipmap.volume().pixels_;
            std::size_t moved_box = box_bodies.size();
            for (std::size_t i = 0; i < box_bodies.size(); ++i) {
                if (physics_world.bodyPosition(box_bodies[i]).z > 0.0f) {
                    moved_box = i;
                    break;
                }
            }
            if (moved_box < box_bodies.size()) {
                const glm::vec3 moved_position =
                    physics_world.bodyPosition(box_bodies[moved_box]) +
                    glm::vec3(0.0f, 2.0f, 0.0f);
                physics_world.setBodyTransform(
                    box_bodies[moved_box], moved_position,
                    physics_world.bodyRotation(box_bodies[moved_box]));
                auto* moved_entity = scene.getEntity(box_handles[moved_box]);
                moved_entity->transform().position_ = moved_position;
                moved_entity->transform().rotation_ =
                    physics_world.bodyRotation(box_bodies[moved_box]);
            }
            (void)clipmap.update(camera.position(), scene, dynamic_instance_ids);
            clipmap.wait();
            const std::vector<float>& sdf_after = clipmap.volume().pixels_;
            const bool sdf_changed =
                sdf_before.size() == sdf_after.size() &&
                std::memcmp(sdf_before.data(), sdf_after.data(),
                            sdf_before.size() * sizeof(float)) != 0;
            const gfx::SceneSdfClipmap::RebuildStats& dynamic_stats =
                clipmap.lastRebuildStats();
            std::printf("[INFO] 动态 SDF：变化=%d，dynamic=%d，修改实例=%zu，复用=%zu\n",
                        static_cast<int>(sdf_changed),
                        static_cast<int>(dynamic_stats.dynamic_update_),
                        dynamic_stats.modified_instances_, dynamic_stats.reused_voxels_);
            check(sdf_changed, "移动刚体刷新 SDF 体积");
            check(dynamic_stats.dynamic_update_ &&
                      dynamic_stats.modified_instances_ >= 1U,
                  "动态实例触发同体积 delta");
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(sdf_after)));
            sdf_bounds_min = clipmap.volume().bounds_min_;
            sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
            renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                                 sdf_bounds_min + sdf_bounds_size);
            ++sdf_applies;

            // 固定相机、关闭 GI（时间累积会让两帧不同），只比较 cluster 绘制路径
            gi_enabled = false;
            renderer.setGiTexture(nullptr);
            camera.setPosition({0.0f, 10.0f, 22.0f});
            camera.setTarget({0.0f, 2.0f, 0.0f});
            const auto render_offscreen = [&](std::vector<std::byte>& pixels) {
                device->beginFrame();
                rhi::CommandList& commands = device->commandList();
                renderer.renderShadow(commands, scene, camera);
                renderer.prepareClusterCulling(commands, scene, camera);
                std::array<rhi::RenderTarget*, 1> targets{color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {
                    .red_ = 0.04f, .green_ = 0.05f, .blue_ = 0.07f, .alpha_ = 1.0f};
                commands.beginPass(pass);
                const gfx::RendererStats stats = renderer.render(commands, extent, scene, camera);
                commands.endPass();
                device->endFrame();
                device->waitIdle();
                device->readTexture(*color_target, pixels);
                return stats;
            };

            std::vector<std::byte> gpu_pixels;
            std::vector<std::byte> cpu_pixels;
            renderer.setGpuClusterCulling(true);
            gfx::RendererStats gpu_stats{};
            // 4 帧覆盖全部帧槽：计数缓冲按帧槽隔离，冻结相机后各槽结果一致
            for (int i = 0; i < 4; ++i) {
                gpu_stats = render_offscreen(gpu_pixels);
            }
            renderer.setGpuClusterCulling(false);
            const gfx::RendererStats cpu_stats = render_offscreen(cpu_pixels);

            std::printf("[INFO] GPU：cluster 可见 %u/%u，draw=%u；CPU：可见 %u，draw=%u\n",
                        gpu_stats.cluster_visible_, gpu_stats.cluster_total_,
                        gpu_stats.draw_calls_, cpu_stats.cluster_visible_,
                        cpu_stats.draw_calls_);
            {
                const gfx::Frustum debug_frustum = gfx::Frustum::fromMatrix(
                    camera.projectionMatrix() * camera.viewMatrix());
                std::size_t debug_sum = 0;
                int debug_entities = 0;
                std::size_t debug_expected_sum = 0;
                scene.forEachEntity([&](life::Handle<scene::Entity> handle,
                                        scene::Entity& entity) {
                    auto* component = entity.get<gfx::MeshComponent>();
                    if (component == nullptr || component->clusters_.empty()) {
                        return;
                    }
                    const std::uint32_t actual = renderer.debugClusterVisibleCount(handle);
                    const glm::mat4 model = entity.transform().matrix();
                    std::uint32_t expected = 0;
                    for (const MeshCluster& cluster : component->clusters_) {
                        const glm::vec3 center =
                            glm::vec3(model * glm::vec4(cluster.bounds_center_, 1.0f));
                        if (debug_frustum.intersectsSphere(center, cluster.bounds_radius_)) {
                            ++expected;
                        }
                    }
                    debug_sum += actual;
                    debug_expected_sum += expected;
                    ++debug_entities;
                    if (actual != expected && debug_entities <= 40) {
                        std::printf("[INFO] 不一致实体 %d：GPU %u / CPU %u / 簇 %zu\n",
                                    debug_entities, actual, expected,
                                    component->clusters_.size());
                    }
                });
                std::printf("[INFO] 逐实体可见簇：GPU 合计 %zu / CPU 合计 %zu（%d 个实体）\n",
                            debug_sum, debug_expected_sum, debug_entities);
                check(debug_sum == debug_expected_sum,
                      "逐实体 GPU 可见簇与 CPU 视锥一致");
            }
            std::printf("[INFO] 流送：最大常驻 %zu 块，首个分块第 %d 帧，首个 SDF 第 %d 帧，"
                        "SDF 应用 %d 次，GI %d 帧，cluster 化实体 %zu\n",
                        max_loaded_cells, first_cell_frame, first_sdf_frame, sdf_applies,
                        gi_frames, clusterized_entities);

            check(frame == options.frames, "帧循环按指定帧数完成");
            check(first_cell_frame >= 1, "首次分块加载延迟到帧循环（未在启动时阻塞）");
            check(first_sdf_frame >= 1, "首次 SDF 延迟到帧循环内完成");
            check(max_loaded_cells > 1, "流送加载多个分块");
            check(sdf_applies > 0, "SDF clipmap 体积应用到渲染器");
            check(gi_frames > 0, "GI pass 运行");
            check(clusterized_entities > 0, "流送网格构建了 cluster");
            check(gpu_stats.cluster_total_ >= static_cast<std::uint32_t>(kDynamicBoxes) * 2U,
                  "动态刚体 cluster 参与 GPU 剔除");
            check(physics_world.bodyCount() >=
                      static_cast<std::size_t>(kDynamicBoxes) + 2U,
                  "Jolt 动态刚体与 Hinge 锚点已创建");
            check(hinge_joint != 0U, "Hinge 关节创建成功");
            check(glm::length(plank_position - glm::vec3(1.5f, 5.5f, 0.0f)) > 0.5f,
                  "Hinge 木板在重力下摆动");
            check(character_position.x > 8.5f, "角色控制器水平移动");
            check(character_grounded, "角色贴地");
            check(settled_boxes >= static_cast<std::size_t>(kDynamicBoxes) - 1U,
                  "动态刚体落地并稳定");
            check(max_box_speed < 0.3f, "落地 box 速度接近零");
            check(dynamic_sdf_updates > 0, "刚体/角色移动触发 SDF 重建");
            check(material_emission_in_sdf, "材质自发光进入 SDF 实例");
            check(gpu_stats.cluster_total_ > 0, "GPU 路径包含 cluster 几何");
            check(gpu_stats.cluster_visible_ > 0 &&
                      gpu_stats.cluster_visible_ <= gpu_stats.cluster_total_,
                  "GPU 逐簇剔除产生可见簇");
            check(gpu_stats.cluster_visible_ == cpu_stats.cluster_visible_,
                  "GPU 可见簇统计与 CPU 视锥一致");
            std::size_t differing_pixels = 0;
            int max_delta = 0;
            int first_x = -1;
            int first_y = -1;
            if (gpu_pixels.size() == cpu_pixels.size()) {
                for (std::size_t i = 0; i < gpu_pixels.size(); i += 4U) {
                    bool differs = false;
                    for (std::size_t c = 0; c < 4U; ++c) {
                        const int a = std::to_integer<int>(gpu_pixels[i + c]);
                        const int b = std::to_integer<int>(cpu_pixels[i + c]);
                        if (a != b) {
                            differs = true;
                            max_delta = std::max(max_delta, std::abs(a - b));
                        }
                    }
                    if (differs) {
                        ++differing_pixels;
                        if (first_x < 0) {
                            first_x = static_cast<int>((i / 4U) % extent.width_);
                            first_y = static_cast<int>((i / 4U) / extent.width_);
                        }
                    }
                }
            }
            std::printf("[INFO] 像素差异：%zu 像素（最大通道差 %d），首个差异 (%d,%d)\n",
                        differing_pixels, max_delta, first_x, first_y);
            check(gpu_pixels.size() == cpu_pixels.size() && differing_pixels == 0,
                  "GPU/CPU cluster 路径像素完全一致");
            const double first_frame_ms =
                main_thread_ms.empty() ? 0.0 : main_thread_ms.front();
            std::sort(main_thread_ms.begin(), main_thread_ms.end());
            const double median_ms =
                main_thread_ms.empty() ? 0.0 : main_thread_ms[main_thread_ms.size() / 2];
            const double p95_ms =
                main_thread_ms.empty()
                    ? 0.0
                    : main_thread_ms[std::min(main_thread_ms.size() - 1,
                                              main_thread_ms.size() * 95U / 100U)];
            std::printf("[INFO] 主线程帧耗时：首帧 %.3f ms，中位 %.3f ms，p95 %.3f ms，"
                        "最大 %.3f ms\n",
                        first_frame_ms, median_ms, p95_ms,
                        main_thread_ms.empty() ? 0.0 : main_thread_ms.back());
            check(first_frame_ms < 5.0, "首帧上传/构建不阻塞（<5ms）");
            check(median_ms < 8.0, "主线程中位帧耗时 < 8ms");
            check(p95_ms < 80.0, "主线程 p95 帧耗时 < 80ms（含 SDF 上传尖峰）");
            if (options.validation) {
                const std::uint32_t validation_errors = device->validationErrorCount();
                if (validation_errors != 0) {
                    OW_LOG_ERROR("验证层上报 {} 条错误", validation_errors);
                }
                check(validation_errors == 0, "无 Vulkan 验证错误");
            }

            if (failures != 0) {
                std::printf("[FAIL] virtual_world 自测失败：%d 项\n", failures);
                return 1;
            }
            std::printf("[OK] virtual_world 全部用例通过\n");
        }
        OW_LOG_INFO("虚拟大世界示例退出");
        return 0;
    } catch (const std::exception& error) {
        OW_LOG_ERROR("虚拟大世界示例异常：{}", error.what());
        return 1;
    }
}
