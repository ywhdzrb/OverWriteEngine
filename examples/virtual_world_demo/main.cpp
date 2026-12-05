// 虚拟大世界示例：流送分块 + 真实 cluster 几何 + GPU 逐簇剔除
// + 相机跟随 SDF clipmap + 屏幕空间 GI + 时间累积。
// 设计目标：
//   - 启动不等待：分块解析、资产上传、首次 SDF 构建都在帧循环内推进
//   - 每个流送分块携带 patch/cube 网格，挂载后按网格构建 cluster（真实虚拟几何）
//   - GPU 剔除默认开启；结尾用 CPU 逐簇路径做像素对照
//   - 自测模式（--frames N）断言：验证层零错误、CPU/GPU 像素一致、
//     主线程帧预算、流送/SDF/GI 全链路发生
// 运行：ow_virtual_world_demo [--frames N] [--no-validation]；ESC 退出。

#include <imgui.h>

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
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
#include <limits>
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
constexpr float kLoadRadius = 28.0f;
constexpr float kUnloadRadius = 40.0f;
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

// 半精度 → float（GI 目标是 Rgba16Float）
float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = (half >> 15U) & 1U;
    const std::uint32_t exponent = (half >> 10U) & 0x1FU;
    const std::uint32_t mantissa = half & 0x3FFU;
    float value = 0.0f;
    if (exponent == 0U) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31U) {
        value = mantissa == 0U ? std::numeric_limits<float>::infinity()
                               : std::numeric_limits<float>::quiet_NaN();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400U),
                           static_cast<int>(exponent) - 25);
    }
    return sign != 0U ? -value : value;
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

            // 分块内的动态物理体：流送挂载后由 main 创建 Jolt box；
            // sdf_instance_id 在卸载/重载后保持不变
            const auto body = cell.createEntity();
            cell.getEntity(body)->transform().position_ =
                center + glm::vec3(2.0f, 3.0f, -2.0f);
            auto& body_component = cell.getEntity(body)->add<ow::gfx::MeshComponent>(
                nullptr, nullptr, "cube", "cell_body");
            body_component.sdf_instance_id_ =
                5000U + static_cast<std::uint64_t>(z * kCellGrid + x) * 10U + 1U;

            const auto tower = cell.createEntity();
            cell.getEntity(tower)->transform().position_ = center + glm::vec3(6.0f, 2.0f, 6.0f);
            cell.getEntity(tower)->transform().scale_ = {1.2f, 4.0f, 1.2f};
            cell.getEntity(tower)->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube",
                                                               "cube_mat_b");

            const auto add_variant =
                [&](const glm::vec3& offset, const glm::vec3& scale, const char* asset,
                    const char* material, std::uint64_t id) {
                    const auto variant = cell.createEntity();
                    cell.getEntity(variant)->transform().position_ = center + offset;
                    cell.getEntity(variant)->transform().scale_ = scale;
                    auto& component = cell.getEntity(variant)->add<ow::gfx::MeshComponent>(
                        nullptr, nullptr, asset, material);
                    component.sdf_instance_id_ = id;
                };

            if (x == 2 && z == 2) {
                // 中心分块保留完整 showcase：6001-6040
                add_variant({4.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, "sphere",
                             "cell_sphere", 6001U);
                add_variant({-4.0f, 3.0f, 0.0f}, {0.7f, 1.9f, 0.7f}, "sphere",
                             "cell_capsule", 6002U);
                add_variant({0.0f, 3.0f, -4.0f}, {0.8f, 0.8f, 0.8f}, "cube",
                             "cell_hull", 6003U);
                add_variant({0.0f, 3.0f, 4.0f}, {1.6f, 0.6f, 0.6f}, "cube",
                             "cell_compound", 6004U);
                add_variant({-8.0f, 4.0f, 4.0f}, {0.6f, 0.6f, 0.6f}, "cube",
                             "cell_distance_a", 6010U);
                add_variant({-8.0f, 6.0f, 4.0f}, {0.6f, 0.6f, 0.6f}, "cube",
                             "cell_distance_b", 6011U);
                add_variant({8.0f, 4.0f, 4.0f}, {0.5f, 0.5f, 0.5f}, "cube",
                             "cell_slider", 6020U);
                add_variant({8.0f, 4.0f, -4.0f}, {0.5f, 0.5f, 0.5f}, "cube",
                             "cell_sixdof", 6030U);
                add_variant({-8.0f, 4.0f, -4.0f}, {0.4f, 0.8f, 0.4f}, "cube",
                             "cell_swing", 6040U);
            } else {
                // 其余 24 个分块：每块一个形状 + 一个关节变体
                const int cell_index = z * kCellGrid + x;
                const std::uint64_t base =
                    7000U + static_cast<std::uint64_t>(cell_index) * 100U;
                switch (cell_index % 4) {
                    case 0:
                        add_variant({4.0f, 3.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, "sphere",
                                    "cell_sphere", base + 1U);
                        break;
                    case 1:
                        add_variant({4.0f, 3.0f, 0.0f}, {0.7f, 1.9f, 0.7f}, "sphere",
                                    "cell_capsule", base + 1U);
                        break;
                    case 2:
                        add_variant({4.0f, 3.0f, 0.0f}, {0.8f, 0.8f, 0.8f}, "cube",
                                    "cell_hull", base + 1U);
                        break;
                    default:
                        add_variant({4.0f, 3.0f, 0.0f}, {1.6f, 0.6f, 0.6f}, "cube",
                                    "cell_compound", base + 1U);
                        break;
                }
                switch ((cell_index / 4) % 4) {
                    case 0:
                        add_variant({-4.0f, 4.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, "cube",
                                    "cell_slider", base + 2U);
                        break;
                    case 1:
                        add_variant({-4.0f, 4.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, "cube",
                                    "cell_sixdof", base + 2U);
                        break;
                    case 2:
                        add_variant({-4.0f, 4.0f, 0.0f}, {0.4f, 0.8f, 0.4f}, "cube",
                                    "cell_swing", base + 2U);
                        break;
                    default:
                        add_variant({-8.0f, 4.0f, 4.0f}, {0.6f, 0.6f, 0.6f}, "cube",
                                    "cell_distance_a", base + 2U);
                        add_variant({-8.0f, 6.0f, 4.0f}, {0.6f, 0.6f, 0.6f}, "cube",
                                    "cell_distance_b", base + 3U);
                        break;
                }
            }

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
        const auto sphere_mesh = gfx::Mesh::createSphere(*device, 0.5f, 8, 6);
        assets.add("sphere", sphere_mesh);
        auto cube_material_a = std::make_shared<gfx::Material>();
        cube_material_a->base_color_ = glm::vec3(0.75f, 0.35f, 0.18f);
        cube_material_a->specular_ = 0.2f;
        assets.add("cube_mat_a", cube_material_a);
        auto cube_material_b = std::make_shared<gfx::Material>();
        cube_material_b->base_color_ = glm::vec3(0.2f, 0.45f, 0.7f);
        cube_material_b->specular_ = 0.2f;
        assets.add("cube_mat_b", cube_material_b);
        assets.add("cell_body", cube_material_a);
        assets.add("cell_sphere", cube_material_b);
        assets.add("cell_capsule", cube_material_a);
        assets.add("cell_hull", cube_material_b);
        assets.add("cell_compound", cube_material_a);
        assets.add("cell_distance_a", cube_material_b);
        assets.add("cell_distance_b", cube_material_a);
        assets.add("cell_slider", cube_material_b);
        assets.add("cell_sixdof", cube_material_a);
        assets.add("cell_swing", cube_material_b);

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

        // 中央只保留一个自发光测试刚体（GI 像素变化用）；其余动态 box 在
        // SceneStreamer 分块内，挂载时创建、卸载时销毁。
        physics::World physics_world({.gravity_ = {0.0f, -9.81f, 0.0f},
                                      .create_ground_plane_ = true});
        const auto dynamic_box_clusters =
            gfx::buildMeshClusters(cube_mesh->cpuVertices(), cube_mesh->cpuIndices(), 8);
        auto glow_material = std::make_shared<gfx::Material>();
        glow_material->base_color_ = glm::vec3(0.8f, 0.4f, 0.2f);
        glow_material->emission_ = glm::vec3(2.0f, 0.2f, 0.1f);
        const auto glow_box_handle = scene.createEntity();
        auto& glow_box_entity = *scene.getEntity(glow_box_handle);
        glow_box_entity.transform().position_ = {2.0f, 3.0f, 6.0f};
        auto& glow_box_component = glow_box_entity.add<gfx::MeshComponent>(
            cube_mesh, glow_material, "cube", "cube_mat_a");
        glow_box_component.clusters_ = dynamic_box_clusters;
        physics::BodyDesc glow_box_desc{};
        glow_box_desc.shape_.half_extent_ = {0.5f, 0.5f, 0.5f};
        glow_box_desc.position_ = {2.0f, 3.0f, 6.0f};
        glow_box_desc.friction_ = 0.7f;
        glow_box_desc.restitution_ = 0.1f;
        const physics::BodyId glow_box_body = physics_world.createBody(glow_box_desc, 1U);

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

        // 流送分块内的物理体：挂载时创建、卸载时销毁；稳定 SDF ID 随
        // MeshComponent::sdf_instance_id_ 跨重载保持。
        struct StreamedPhysics {
            life::Handle<scene::Entity> handle_;
            physics::BodyId body_;
            physics::BodyId anchor_;
            std::uint64_t sdf_id_ = 0;
            std::string kind_;
            std::uint32_t joint_ = 0;
            bool present_ = false;
        };
        std::vector<StreamedPhysics> streamed_physics;
        std::uint64_t next_streamed_user_data = 1000U;
        std::size_t streamed_spawns = 0;
        std::size_t streamed_unloads = 0;
        const auto is_showcase = [](const std::string& kind) {
            return kind == "cell_sphere" || kind == "cell_capsule" || kind == "cell_hull" ||
                   kind == "cell_compound" || kind == "cell_distance_a" ||
                   kind == "cell_distance_b" || kind == "cell_slider" ||
                   kind == "cell_sixdof" || kind == "cell_swing";
        };
        const auto scan_streamed_physics = [&]() {
            for (auto& entry : streamed_physics) {
                entry.present_ = false;
            }
            scene.forEachEntity([&](life::Handle<scene::Entity> handle,
                                    scene::Entity& entity) {
                auto* component = entity.get<gfx::MeshComponent>();
                if (component == nullptr || component->sdf_instance_id_ == 0) {
                    return;
                }
                const std::string& kind = component->material_name_;
                if (kind != "cell_body" && !is_showcase(kind)) {
                    return;
                }
                for (auto& entry : streamed_physics) {
                    if (entry.handle_ == handle) {
                        entry.present_ = true;
                        return;
                    }
                }
                physics::BodyDesc desc{};
                desc.position_ = entity.transform().position_;
                desc.friction_ = 0.7f;
                desc.restitution_ = 0.1f;
                const glm::vec3 scale = entity.transform().scale_;
                physics::BodyId anchor{};
                std::uint32_t joint = 0;
                if (kind == "cell_sphere") {
                    desc.shape_.type_ = physics::ShapeType::Sphere;
                    desc.shape_.radius_ = 0.5f * scale.x;
                } else if (kind == "cell_capsule") {
                    desc.shape_.type_ = physics::ShapeType::Capsule;
                    desc.shape_.radius_ = 0.35f;
                    desc.shape_.half_height_ = 0.6f;
                } else if (kind == "cell_hull") {
                    desc.shape_.type_ = physics::ShapeType::ConvexHull;
                    desc.shape_.points_ = {{-0.3f, 0.0f, -0.3f}, {0.3f, 0.0f, -0.3f},
                                           {0.0f, 0.6f, 0.3f}, {0.0f, 0.0f, 0.3f}};
                } else if (kind == "cell_compound") {
                    desc.shape_.type_ = physics::ShapeType::Compound;
                    physics::ShapeDesc child{};
                    child.type_ = physics::ShapeType::Box;
                    child.half_extent_ = {0.3f, 0.3f, 0.3f};
                    physics::ShapeDesc child_b = child;
                    child_b.local_position_ = {0.6f, 0.0f, 0.0f};
                    desc.shape_.children_ = {child, child_b};
                } else {
                    desc.shape_.half_extent_ = scale * 0.5f;
                }
                if (kind == "cell_swing") {
                    desc.gravity_ = false;
                }
                if (kind == "cell_slider" || kind == "cell_sixdof" ||
                    kind == "cell_swing") {
                    physics::BodyDesc anchor_desc{};
                    anchor_desc.shape_.half_extent_ = {0.1f, 0.1f, 0.1f};
                    anchor_desc.position_ = desc.position_;
                    anchor_desc.dynamic_ = false;
                    anchor = physics_world.createBody(anchor_desc,
                                                      next_streamed_user_data++);
                }
                const physics::BodyId body =
                    physics_world.createBody(desc, next_streamed_user_data++);
                if (kind == "cell_slider") {
                    physics::JointDesc joint_desc{};
                    joint_desc.type_ = physics::JointDesc::Type::Slider;
                    joint_desc.body_a_ = body;
                    joint_desc.anchor_a_ = desc.position_;
                    joint_desc.anchor_b_ = desc.position_;
                    joint_desc.axis_ = {0.0f, 1.0f, 0.0f};
                    joint_desc.limits_min_ = -3.0f;
                    joint_desc.limits_max_ = 0.0f;
                    joint = physics_world.createJoint(joint_desc);
                } else if (kind == "cell_sixdof") {
                    physics::JointDesc joint_desc{};
                    joint_desc.type_ = physics::JointDesc::Type::SixDof;
                    joint_desc.body_a_ = body;
                    joint_desc.anchor_a_ = desc.position_;
                    joint_desc.anchor_b_ = desc.position_;
                    joint = physics_world.createJoint(joint_desc);
                } else if (kind == "cell_swing") {
                    physics::JointDesc joint_desc{};
                    joint_desc.type_ = physics::JointDesc::Type::SwingTwist;
                    joint_desc.body_a_ = body;
                    joint_desc.anchor_a_ = desc.position_;
                    joint_desc.anchor_b_ = desc.position_;
                    joint_desc.axis_ = {0.0f, 1.0f, 0.0f};
                    joint_desc.swing_limit_degrees_ = 20.0f;
                    joint_desc.twist_min_degrees_ = -15.0f;
                    joint_desc.twist_max_degrees_ = 15.0f;
                    joint = physics_world.createJoint(joint_desc);
                }
                streamed_physics.push_back({handle, body, anchor,
                                            component->sdf_instance_id_, kind, joint, true});
                ++streamed_spawns;
            });
            for (auto& a : streamed_physics) {
                if (a.kind_ != "cell_distance_a" || a.joint_ != 0) {
                    continue;
                }
                for (auto& b : streamed_physics) {
                    if (b.kind_ != "cell_distance_b" || b.joint_ != 0 || !b.present_ ||
                        b.sdf_id_ / 100U != a.sdf_id_ / 100U) {
                        continue;
                    }
                    physics::JointDesc joint_desc{};
                    joint_desc.type_ = physics::JointDesc::Type::Distance;
                    joint_desc.body_a_ = a.body_;
                    joint_desc.body_b_ = b.body_;
                    joint_desc.anchor_a_ = physics_world.bodyPosition(a.body_);
                    joint_desc.anchor_b_ = physics_world.bodyPosition(b.body_);
                    joint_desc.min_distance_ = 1.8f;
                    joint_desc.max_distance_ = 2.2f;
                    const std::uint32_t id = physics_world.createJoint(joint_desc);
                    a.joint_ = b.joint_ = id;
                    break;
                }
            }
            for (auto it = streamed_physics.begin(); it != streamed_physics.end();) {
                if (!it->present_) {
                    physics_world.destroyBody(it->body_);
                    if (it->anchor_.valid()) {
                        physics_world.destroyBody(it->anchor_);
                    }
                    it = streamed_physics.erase(it);
                    ++streamed_unloads;
                } else {
                    ++it;
                }
            }
        };

        // 被 SDF clipmap 逐帧跟踪的动态实例 ID（中央 + 当前/上一帧流送体）
        const auto sdf_instance_id = [](life::Handle<scene::Entity> handle) {
            return ((static_cast<std::uint64_t>(handle.index) << 32) ^
                    static_cast<std::uint64_t>(handle.generation)) +
                   1U;
        };
        std::vector<std::uint64_t> central_dynamic_ids;
        central_dynamic_ids.push_back(sdf_instance_id(glow_box_handle));
        central_dynamic_ids.push_back(sdf_instance_id(plank_handle));
        central_dynamic_ids.push_back(sdf_instance_id(character_handle));
        std::vector<std::uint64_t> previous_streamed_ids;
        const auto collect_dynamic_ids = [&]() {
            std::vector<std::uint64_t> ids = central_dynamic_ids;
            for (const StreamedPhysics& entry : streamed_physics) {
                ids.push_back(entry.sdf_id_);
            }
            ids.insert(ids.end(), previous_streamed_ids.begin(),
                       previous_streamed_ids.end());
            std::sort(ids.begin(), ids.end());
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
            return ids;
        };

        // SDF clipmap：首次构建在后台，先用"远离表面"的占位体积启动渲染。        // SDF clipmap：首次构建在后台，先用"远离表面"的占位体积启动渲染。
        constexpr std::uint32_t kSdfResolution = 32;
        constexpr float kSdfExtent = 32.0f;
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
        std::vector<float> zero_emission(
            static_cast<std::size_t>(kSdfResolution) * kSdfResolution * kSdfResolution * 4U,
            0.0f);
        rhi::TextureDesc emission_desc = sdf_desc;
        emission_desc.pixels_ = std::as_bytes(std::span(zero_emission));
        auto emission_texture =
            std::make_shared<gfx::Texture>(device->createTexture(emission_desc));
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
        bool cluster_gpu = true;
        bool world_gi_enabled = true;
        gfx::RendererStats last_stats{};
        float last_frame_ms = 0.0f;
        std::unique_ptr<debug::DebugOverlay> overlay;
        try {
            overlay = std::make_unique<debug::DebugOverlay>(*device, window);
            overlay->setVisible(true);
            overlay->setHud([]() {
                auto* draw = ImGui::GetBackgroundDrawList();
                draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235),
                              "OW 大世界：流送 + 物理 + SDF/GI + GPU 剔除");
                draw->AddText({20.0f, 42.0f}, IM_COL32(190, 200, 215, 210),
                              "Space GI / C GPU剔除 / W 世界GI / ESC 退出");
            });
            overlay->setPanel([&]() {
                ImGui::Begin("OW 大世界");
                ImGui::Text("帧 %.2f ms  FPS %.0f", last_frame_ms,
                            last_frame_ms > 0.0f ? 1000.0f / last_frame_ms : 0.0f);
                ImGui::Text("实体 %zu  draw %u", scene.entityCount(),
                            last_stats.draw_calls_);
                ImGui::Text("cluster 可见 %u / %u", last_stats.cluster_visible_,
                            last_stats.cluster_total_);
                ImGui::Text("流送块 %zu  流送物理 %zu", streamer.stats().loaded_cells_,
                            streamed_physics.size());
                ImGui::Text("物理体 %zu  SDF 应用 %d  动态 SDF %d",
                            physics_world.bodyCount(), sdf_applies, dynamic_sdf_updates);
                ImGui::Text("GI %s  GPU 剔除 %s  世界 GI %s", gi_enabled ? "开" : "关",
                            cluster_gpu ? "开" : "关", world_gi_enabled ? "开" : "关");
                ImGui::End();
            });
        } catch (const std::exception& error) {
            OW_LOG_WARN("覆盖层不可用：{}", error.what());
        }
        const auto start_time = std::chrono::steady_clock::now();
        auto last_frame_time = start_time;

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
            if (input.keyPressed(input::Key::C)) {
                cluster_gpu = !cluster_gpu;
                renderer.setGpuClusterCulling(cluster_gpu);
            }
            if (input.keyPressed(input::Key::W)) {
                world_gi_enabled = !world_gi_enabled;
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
            streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
            scan_streamed_physics();
            physics_world.step(1.0f / 60.0f);
            {
                auto* glow = scene.getEntity(glow_box_handle);
                glow->transform().position_ = physics_world.bodyPosition(glow_box_body);
                glow->transform().rotation_ = physics_world.bodyRotation(glow_box_body);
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
            for (const StreamedPhysics& streamed : streamed_physics) {
                auto* visual = scene.getEntity(streamed.handle_);
                visual->transform().position_ = physics_world.bodyPosition(streamed.body_);
                visual->transform().rotation_ = physics_world.bodyRotation(streamed.body_);
            }
            clusterize_scene();
            const std::size_t loaded_cells = streamer.stats().loaded_cells_;
            if (loaded_cells > 0 && first_cell_frame < 0) {
                first_cell_frame = frame;
            }
            max_loaded_cells = std::max(max_loaded_cells, loaded_cells);
            const auto dynamic_update_ids = collect_dynamic_ids();
            if (clipmap.update(camera.position(), scene, dynamic_update_ids)) {
                if (clipmap.lastRebuildStats().dynamic_update_) {
                    ++dynamic_sdf_updates;
                }
                device->updateTexture(sdf_texture->rhiTexture(),
                                      std::as_bytes(std::span(clipmap.volume().pixels_)));
                device->updateTexture(emission_texture->rhiTexture(),
                                      std::as_bytes(std::span(clipmap.volume().emission_)));
                sdf_bounds_min = clipmap.volume().bounds_min_;
                sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
                renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                                     sdf_bounds_min + sdf_bounds_size);
                ++sdf_applies;
                if (first_sdf_frame < 0) {
                    first_sdf_frame = frame;
                }
            }
            previous_streamed_ids.clear();
            for (const StreamedPhysics& streamed : streamed_physics) {
                previous_streamed_ids.push_back(streamed.sdf_id_);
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
            renderer.setWorldGi(world_gi_enabled ? gi_pass.worldGiTexture() : nullptr,
                                gi_pass.worldGiBoundsMin(), gi_pass.worldGiBoundsSize());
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
            renderer.drawSky(commands);
            const gfx::RendererStats stats = renderer.render(commands, extent, scene, camera);
            last_stats = stats;
            commands.endPass();
            (void)stats;

            gi_pass.render(commands, *depth_target, sdf_texture->rhiTexture(), sdf_bounds_min,
                           sdf_bounds_size, camera.projectionMatrix() * camera.viewMatrix(),
                           camera.position(), &emission_texture->rhiTexture());
            ++gi_frames;

            post_process.prepare(commands, *color_target);
            device->beginSwapchainPass();
            post_process.composite(commands, *color_target);
            if (overlay) {
                overlay->beginFrame();
                overlay->setStats(
                    {.fps_ = last_frame_ms > 0.0f ? 1000.0f / last_frame_ms : 0.0f,
                     .frame_ms_ = last_frame_ms,
                     .draw_calls_ = last_stats.draw_calls_,
                     .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
                overlay->endFrame(commands);
            }
            device->endSwapchainPass();
            device->endFrame();

            const auto frame_end = std::chrono::steady_clock::now();
            last_frame_ms =
                std::chrono::duration<double, std::milli>(frame_end - last_frame_time).count();
            last_frame_time = frame_end;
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

            std::size_t settled_streamed = 0;
            for (const StreamedPhysics& streamed : streamed_physics) {
                const float y = physics_world.bodyPosition(streamed.body_).y;
                if (y > 0.3f && y < 1.0f) {
                    ++settled_streamed;
                }
            }
            float max_streamed_speed = 0.0f;
            physics_world.forEachDynamicBody([&](const physics::BodySnapshot& snapshot) {
                if (snapshot.user_data_ >= 1000U &&
                    snapshot.user_data_ < next_streamed_user_data) {
                    max_streamed_speed =
                        std::max(max_streamed_speed, glm::length(snapshot.linear_velocity_));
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
            const glm::vec3 last_camera_position = camera.position();
            // 流送转换：选一个当前驻留的流送物理体，卸载再重载，验证稳定 ID、
            // 物理体重建和重载后的动态 SDF delta。
            if (!streamed_physics.empty()) {
                const auto showcase_target = std::find_if(
                    streamed_physics.begin(), streamed_physics.end(),
                    [](const StreamedPhysics& entry) { return entry.sdf_id_ >= 6000U; });
                const StreamedPhysics target =
                    showcase_target != streamed_physics.end() ? *showcase_target
                                                              : streamed_physics.front();
                const glm::vec3 target_position =
                    physics_world.bodyPosition(target.body_);
                camera.setPosition({200.0f, 1.6f, 200.0f});
                camera.setTarget({201.0f, 1.6f, 200.0f});
                for (int i = 0; i < 3; ++i) {
                    streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                    scan_streamed_physics();
                }
                const bool unloaded =
                    std::none_of(streamed_physics.begin(), streamed_physics.end(),
                                 [&](const StreamedPhysics& body) {
                                     return body.sdf_id_ == target.sdf_id_;
                                 });
                camera.setPosition(target_position + glm::vec3(0.0f, 1.6f, 0.0f));
                camera.setTarget(target_position);
                bool reloaded = false;
                for (int i = 0; i < 200 && !reloaded; ++i) {
                    streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                    streamer.waitAll();
                    streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                    scan_streamed_physics();
                    reloaded = std::any_of(
                        streamed_physics.begin(), streamed_physics.end(),
                        [&](const StreamedPhysics& body) {
                            return body.sdf_id_ == target.sdf_id_;
                        });
                }
                std::printf("[INFO] 流送转换：卸载=%d 重载=%d，稳定 ID=%llu\n",
                            static_cast<int>(unloaded), static_cast<int>(reloaded),
                            static_cast<unsigned long long>(target.sdf_id_));
                check(unloaded, "分块卸载移除流送刚体");
                check(reloaded, "分块重载恢复同一稳定 SDF ID 与物理体");
                (void)clipmap.update(clipmap.center(), scene, collect_dynamic_ids());
                clipmap.wait();
                const auto& transition_stats = clipmap.lastRebuildStats();
                check(transition_stats.dynamic_update_ ||
                          transition_stats.modified_instances_ > 0U,
                      "流送重载后动态 SDF 仍可更新");
                // 回到主循环末尾位置，重新驻留分块，供后续 GI/SDF 测试
                camera.setPosition(last_camera_position);
                camera.setTarget({0.0f, 2.0f, 0.0f});
                for (int i = 0; i < 40 && streamer.stats().loaded_cells_ < 3U; ++i) {
                    streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                    streamer.waitAll();
                    streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                    scan_streamed_physics();
                }
            } else {
                check(false, "流送转换前存在驻留物理体");
            }

            // 多分块动态 SDF：移动两个不同分块的刚体，同体积 delta 后与全量重建逐位比较
            {
                camera.setPosition({15.0f, 8.0f, 15.0f});
                camera.setTarget({0.0f, 2.0f, 0.0f});
                (void)clipmap.update(camera.position(), scene);
                clipmap.wait();
                std::vector<const StreamedPhysics*> picks;
                std::uint64_t first_group = ~0ULL;
                for (const StreamedPhysics& entry : streamed_physics) {
                    if (!entry.body_.valid()) {
                        continue;
                    }
                    const std::uint64_t group = entry.sdf_id_ / 100U;
                    if (picks.empty()) {
                        picks.push_back(&entry);
                        first_group = group;
                    } else if (group != first_group && picks.size() < 2U) {
                        picks.push_back(&entry);
                        break;
                    }
                }
                for (const StreamedPhysics* pick : picks) {
                    const glm::vec3 moved =
                        physics_world.bodyPosition(pick->body_) + glm::vec3(0.0f, 2.0f, 0.0f);
                    physics_world.setBodyTransform(
                        pick->body_, moved, physics_world.bodyRotation(pick->body_));
                    auto* visual = scene.getEntity(pick->handle_);
                    if (visual != nullptr) {
                        visual->transform().position_ = moved;
                        visual->transform().rotation_ =
                            physics_world.bodyRotation(pick->body_);
                    }
                }
                (void)clipmap.update(camera.position(), scene, collect_dynamic_ids());
                clipmap.wait();
                const auto& multi_stats = clipmap.lastRebuildStats();
                const std::vector<gfx::SdfMeshInstance> multi_instances =
                    gfx::collectSceneSdfInstances(scene);
                const gfx::SdfVolume multi_full = gfx::buildSceneSdf(
                    multi_instances, clipmap.volume().bounds_min_,
                    clipmap.volume().bounds_max_, kSdfResolution, kSdfMaxDistance);
                const bool multi_same =
                    clipmap.volume().pixels_.size() == multi_full.pixels_.size() &&
                    std::memcmp(clipmap.volume().pixels_.data(),
                                multi_full.pixels_.data(),
                                multi_full.pixels_.size() * sizeof(float)) == 0 &&
                    clipmap.volume().nearest_ == multi_full.nearest_;
                std::printf("[INFO] 多分块动态 SDF：修改实例 %zu，与全量一致=%d\n",
                            multi_stats.modified_instances_,
                            static_cast<int>(multi_same));
                check(picks.size() == 2U, "找到两个不同分块的动态刚体");
                check(multi_stats.modified_instances_ >= 2U,
                      "多分块动态 SDF 标记多个实例");
                check(multi_same, "多分块动态 SDF 与全量重建逐位一致");
            }

            // 动态 SDF/GI：把自发光 box0 放到相机前方，建立覆盖它的体积，
            // 记录 GI；再把 box 移出体积，按稳定 ID 做同体积 delta，断言 SDF
            // 和 GI 像素都发生变化。
            // 先在中央区域驻留分块，保证 GI 探测下方有地面。
            camera.setPosition({0.0f, 1.6f, 14.0f});
            camera.setTarget({0.0f, 2.0f, 0.0f});
            for (int i = 0; i < 40 && streamer.stats().loaded_cells_ < 2U; ++i) {
                streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                streamer.waitAll();
                streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                scan_streamed_physics();
            }
            physics_world.setBodyTransform(glow_box_body, {2.0f, 0.5f, 6.0f},
                                           glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            {
                auto* glow = scene.getEntity(glow_box_handle);
                glow->transform().position_ = {2.0f, 0.5f, 6.0f};
                glow->transform().rotation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            camera.setPosition({0.0f, 8.0f, 14.0f});
            camera.setTarget({0.0f, 2.0f, 0.0f});
            (void)clipmap.update(camera.position(), scene);
            clipmap.wait();
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().pixels_)));
            device->updateTexture(emission_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().emission_)));
            sdf_bounds_min = clipmap.volume().bounds_min_;
            sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
            renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                                 sdf_bounds_min + sdf_bounds_size);
            const std::vector<float> sdf_before = clipmap.volume().pixels_;

            const auto run_gi_probe = [&](int frames) {
                gi_pass.resetHistory();
                for (int i = 0; i < frames; ++i) {
                    device->beginFrame();
                    rhi::CommandList& commands = device->commandList();
                    rhi::RenderTarget* targets[] = {color_target.get()};
                    rhi::RenderPassDesc pass{};
                    pass.color_targets_ = targets;
                    pass.depth_target_ = depth_target.get();
                    commands.beginPass(pass);
                    (void)renderer.render(commands, extent, scene, camera);
                    commands.endPass();
                    gi_pass.render(commands, *depth_target, sdf_texture->rhiTexture(),
                                   sdf_bounds_min, sdf_bounds_size,
                                   camera.projectionMatrix() * camera.viewMatrix(),
                                   camera.position(), &emission_texture->rhiTexture());
                    device->endFrame();
                }
                device->waitIdle();
                std::vector<std::byte> pixels;
                device->readTexture(gi_pass.result(), pixels);
                return pixels;
            };
            const auto mean_gi = [](const std::vector<std::byte>& pixels) {
                double sum = 0.0;
                std::size_t count = 0;
                for (std::size_t i = 0; i + 1U < pixels.size(); i += 8U) {
                    std::uint16_t raw = 0;
                    std::memcpy(&raw, pixels.data() + i, sizeof(raw));
                    sum += static_cast<double>(halfToFloat(raw));
                    ++count;
                }
                return count == 0 ? 0.0 : sum / static_cast<double>(count);
            };
            const std::vector<std::byte> gi_before = run_gi_probe(12);

            // 自发光 box 移出 SDF 体积
            physics_world.setBodyTransform(glow_box_body, {2.0f, 0.5f, -20.0f},
                                           glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            {
                auto* glow = scene.getEntity(glow_box_handle);
                glow->transform().position_ = {2.0f, 0.5f, -20.0f};
                glow->transform().rotation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            const auto gi_dynamic_ids = collect_dynamic_ids();
            (void)clipmap.update(camera.position(), scene, gi_dynamic_ids);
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
            device->updateTexture(emission_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().emission_)));
            sdf_bounds_min = clipmap.volume().bounds_min_;
            sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
            renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                                 sdf_bounds_min + sdf_bounds_size);
            ++sdf_applies;

            const std::vector<std::byte> gi_after = run_gi_probe(12);
            const double mean_before = mean_gi(gi_before);
            const double mean_after = mean_gi(gi_after);
            double max_gi_diff = 0.0;
            std::size_t changed_gi_pixels = 0;
            const std::size_t compare_bytes = std::min(gi_before.size(), gi_after.size());
            for (std::size_t i = 0; i + 1U < compare_bytes; i += 8U) {
                std::uint16_t raw_before = 0;
                std::uint16_t raw_after = 0;
                std::memcpy(&raw_before, gi_before.data() + i, sizeof(raw_before));
                std::memcpy(&raw_after, gi_after.data() + i, sizeof(raw_after));
                const double diff = std::abs(static_cast<double>(halfToFloat(raw_before)) -
                                             static_cast<double>(halfToFloat(raw_after)));
                max_gi_diff = std::max(max_gi_diff, diff);
                if (diff > 0.05) {
                    ++changed_gi_pixels;
                }
            }
            std::printf("[INFO] GI 动态：before=%.4f after=%.4f 最大差=%.4f 变化像素=%zu\n",
                        mean_before, mean_after, max_gi_diff, changed_gi_pixels);
            check(std::abs(mean_after - mean_before) > 0.002,
                  "移动刚体改变平均 GI");
            check(max_gi_diff > 0.1 && changed_gi_pixels > 50,
                  "移动刚体改变 GI 像素分布");

            // 固定相机、关闭 GI（时间累积会让两帧不同），只比较 cluster 绘制路径
            // 确保中央 showcase 分块驻留，并让形状/关节在物理下落地
            const auto find_showcase = [&](std::uint64_t id) -> const StreamedPhysics* {
                for (const StreamedPhysics& entry : streamed_physics) {
                    if (entry.sdf_id_ == id && entry.body_.valid()) {
                        return &entry;
                    }
                }
                return nullptr;
            };
            // 站在中心与 (4,4) 变体分块之间，保证至少两个变体分块驻留
            camera.setPosition({15.0f, 1.6f, 15.0f});
            camera.setTarget({0.0f, 1.6f, 0.0f});
            for (int i = 0; i < 40 && find_showcase(6001U) == nullptr; ++i) {
                streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                streamer.waitAll();
                streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                scan_streamed_physics();
            }
            // 多跑几帧让相邻变体分块也完成挂载
            for (int i = 0; i < 10; ++i) {
                streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                streamer.waitAll();
                streamer.update(camera.position(), kLoadRadius, kUnloadRadius);
                scan_streamed_physics();
            }
            for (int i = 0; i < 90; ++i) {
                physics_world.step(1.0f / 60.0f);
                for (const StreamedPhysics& entry : streamed_physics) {
                    auto* visual = scene.getEntity(entry.handle_);
                    if (visual == nullptr) {
                        continue;
                    }
                    visual->transform().position_ =
                        physics_world.bodyPosition(entry.body_);
                    visual->transform().rotation_ =
                        physics_world.bodyRotation(entry.body_);
                }
            }
            clusterize_scene();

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
            check(gi_pass.worldGiTexture() != nullptr, "GPU 世界 GI 缓存纹理已创建");
            check(gi_frames > 0, "GI pass 运行");
            check(clusterized_entities > 0, "流送网格构建了 cluster");
            const auto find_streamed = [&](std::uint64_t id) -> const StreamedPhysics* {
                for (const StreamedPhysics& entry : streamed_physics) {
                    if (entry.sdf_id_ == id && entry.body_.valid()) {
                        return &entry;
                    }
                }
                return nullptr;
            };
            const StreamedPhysics* s_sphere = find_streamed(6001U);
            const StreamedPhysics* s_capsule = find_streamed(6002U);
            const StreamedPhysics* s_hull = find_streamed(6003U);
            const StreamedPhysics* s_compound = find_streamed(6004U);
            const StreamedPhysics* s_distance_a = find_streamed(6010U);
            const StreamedPhysics* s_distance_b = find_streamed(6011U);
            const StreamedPhysics* s_slider = find_streamed(6020U);
            const StreamedPhysics* s_sixdof = find_streamed(6030U);
            const StreamedPhysics* s_swing = find_streamed(6040U);
            std::vector<std::uint64_t> variant_groups;
            for (const StreamedPhysics& entry : streamed_physics) {
                if (entry.sdf_id_ >= 6000U) {
                    variant_groups.push_back(entry.sdf_id_ / 100U);
                }
            }
            std::sort(variant_groups.begin(), variant_groups.end());
            variant_groups.erase(std::unique(variant_groups.begin(), variant_groups.end()),
                                 variant_groups.end());
            check(variant_groups.size() >= 2U, "多分块 Jolt 形状/关节变体驻留");
            const bool showcase_loaded = s_sphere != nullptr && s_capsule != nullptr &&
                                         s_hull != nullptr && s_compound != nullptr &&
                                         s_distance_a != nullptr && s_distance_b != nullptr &&
                                         s_slider != nullptr && s_sixdof != nullptr &&
                                         s_swing != nullptr;
            check(showcase_loaded, "流送分块内 Jolt 全形状/关节已创建");
            check(s_sphere != nullptr && s_sphere->sdf_id_ == 6001U &&
                      s_capsule != nullptr && s_capsule->sdf_id_ == 6002U &&
                      s_hull != nullptr && s_hull->sdf_id_ == 6003U &&
                      s_compound != nullptr && s_compound->sdf_id_ == 6004U &&
                      s_slider != nullptr && s_slider->sdf_id_ == 6020U,
                  "流送全形状重载后稳定 SDF ID 保持");
            check(gpu_stats.cluster_total_ >=
                      static_cast<std::uint32_t>(streamed_physics.size() + 3U) * 2U,
                  "动态刚体 cluster 参与 GPU 剔除");
            check(physics_world.bodyCount() >= streamed_physics.size() + 3U,
                  "Jolt 动态刚体与 Hinge 锚点已创建");
            check(s_slider != nullptr && s_sixdof != nullptr && s_swing != nullptr &&
                      s_distance_a != nullptr && s_distance_a->joint_ != 0U &&
                      s_slider->joint_ != 0U && s_sixdof->joint_ != 0U &&
                      s_swing->joint_ != 0U,
                  "流送 Distance/Slider/SixDof/SwingTwist 关节创建成功");
            std::size_t streamed_joint_count = 0;
            for (const StreamedPhysics& entry : streamed_physics) {
                if (entry.joint_ != 0) {
                    ++streamed_joint_count;
                }
            }
            check(streamed_joint_count >= 5U, "流送关节覆盖 Distance/Slider/SixDof/SwingTwist");
            check(hinge_joint != 0U, "Hinge 关节创建成功");
            check(glm::length(plank_position - glm::vec3(1.5f, 5.5f, 0.0f)) > 0.5f,
                  "Hinge 木板在重力下摆动");
            check(character_position.x > 8.5f, "角色控制器水平移动");
            check(character_grounded, "角色贴地");
            check(streamed_spawns > 0U, "流送分块内动态刚体已创建");
            check(!streamed_physics.empty(), "流送分块物理体随相机驻留");
            check(settled_streamed > 0U, "流送动态刚体落地并稳定");
            if (showcase_loaded) {
                const glm::vec3 sphere_p = physics_world.bodyPosition(s_sphere->body_);
                const glm::vec3 capsule_p = physics_world.bodyPosition(s_capsule->body_);
                const glm::vec3 hull_p = physics_world.bodyPosition(s_hull->body_);
                const glm::vec3 compound_p = physics_world.bodyPosition(s_compound->body_);
                const float distance_length =
                    glm::length(physics_world.bodyPosition(s_distance_b->body_) -
                                physics_world.bodyPosition(s_distance_a->body_));
                const glm::vec3 slider_p = physics_world.bodyPosition(s_slider->body_);
                const glm::vec3 sixdof_p = physics_world.bodyPosition(s_sixdof->body_);
                const glm::vec3 swing_p = physics_world.bodyPosition(s_swing->body_);
                std::printf("[INFO] 流送展示：sphere y=%.2f capsule y=%.2f hull y=%.2f "
                            "compound y=%.2f distance=%.2f slider y=%.2f sixdof y=%.2f "
                            "swing y=%.2f\n",
                            sphere_p.y, capsule_p.y, hull_p.y, compound_p.y,
                            distance_length, slider_p.y, sixdof_p.y, swing_p.y);
                check(sphere_p.y > 0.2f && sphere_p.y < 1.5f, "流送 Sphere 落体稳定");
                check(capsule_p.y > 0.5f && capsule_p.y < 2.0f, "流送 Capsule 落体稳定");
                check(hull_p.y > -0.5f && hull_p.y < 2.0f, "流送 ConvexHull 落体稳定");
                check(compound_p.y > -0.5f && compound_p.y < 2.0f, "流送 Compound 落体稳定");
                check(distance_length > 1.5f && distance_length < 2.5f,
                      "流送 Distance 关节保持约 2m");
                check(slider_p.y < 3.5f, "流送 Slider 滑向下限");
                check(std::abs(sixdof_p.y - 4.0f) < 0.3f, "流送 SixDof 保持锚点");
                check(std::abs(swing_p.y - 4.0f) < 0.3f, "流送 SwingTwist 保持锚点");
            }
            check(dynamic_sdf_updates > 0 || dynamic_stats.dynamic_update_,
                  "刚体/角色移动触发 SDF 重建");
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

            {
                std::vector<std::byte> gi_pixels;
                device->readTexture(gi_pass.result(), gi_pixels);
                bool finite = !gi_pixels.empty();
                float max_gi = 0.0f;
                for (std::size_t i = 0; i + 1U < gi_pixels.size(); i += 8U) {
                    std::uint16_t raw = 0;
                    std::memcpy(&raw, gi_pixels.data() + i, sizeof(raw));
                    const float value = halfToFloat(raw);
                    if (!std::isfinite(value)) {
                        finite = false;
                    }
                    max_gi = std::max(max_gi, value);
                }
                std::printf("[INFO] GI 稳定性：最大 %.2f，有限=%d\n", max_gi,
                            static_cast<int>(finite));
                check(finite && max_gi < 1000.0f, "长时 GI 无 NaN/发散");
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
