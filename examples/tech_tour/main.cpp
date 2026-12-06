// 技术漫游示例：第一人称步行展示虚拟几何 / SDF GI / Jolt 物理 / 动态 SDF。
// 场景固定（不流送），约 160 实体：
//   - 北侧：Nanite 风格塔（中心高密度球 + 48 个 cube，全部走 GPU 逐簇剔除）
//   - 东侧：GI 回廊（彩色自发光柱，SDF 反弹照亮顶棚与地面）
//   - 西侧：物理展示（27 箱堆叠 + 两个 Hinge 摆锤 + 动态球）
//   - 南侧：材质球（金属 / 粗糙 / 玻璃 / 自发光）
//   - 外围：24 根实例化远景柱
//
// 运行：ow_tech_tour [--frames N] [--no-validation]
//   --frames N        渲染 N 帧后自动退出（自测：角色前进、断言物理/SDF/GI）
//   --no-validation   关闭 Vulkan 验证层
// 操作：
//   左键点击       捕获鼠标（第一人称视角）
//   WASD / Shift   移动 / 冲刺
//   Space          跳跃
//   F1             开关面板并释放鼠标
//   1 / 2 / 3      切换 GPU 逐簇剔除 / 屏幕 GI / 世界 GI
//   R              回到出生点
//   ESC            退出
//
// 退出码：验证层上报 error 时为 1，干净退出为 0。

#include <imgui.h>

#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/clusterized_mesh.hpp>
#include <ow/gfx/frustum.hpp>
#include <ow/gfx/gi_pass.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/post_process.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/sdf_clipmap.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/task.hpp>
#include <ow_engine.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct Options {
    int frames_ = 0;
    bool validation_ = true;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            options.frames_ = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--no-validation") == 0) {
            options.validation_ = false;
        }
    }
    return options;
}

struct Geometry {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

// 以原点为中心的地面网格，尺寸 size × size，每边 divisions 格。
Geometry makeGround(float size, int divisions) {
    const float half = size * 0.5f;
    Geometry data;
    data.vertices_.reserve((divisions + 1) * (divisions + 1));
    for (int z = 0; z <= divisions; ++z) {
        for (int x = 0; x <= divisions; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(divisions);
            const float fz = static_cast<float>(z) / static_cast<float>(divisions);
            ow::gfx::Vertex vertex;
            vertex.position_ = {fx * size - half, 0.0f, fz * size - half};
            vertex.normal_ = {0.0f, 1.0f, 0.0f};
            vertex.uv_ = {fx, fz};
            vertex.color_ = {0.8f, 0.8f, 0.8f};
            data.vertices_.push_back(vertex);
        }
    }
    data.indices_.reserve(static_cast<std::size_t>(divisions) * divisions * 6);
    for (int z = 0; z < divisions; ++z) {
        for (int x = 0; x < divisions; ++x) {
            const std::uint32_t i0 =
                static_cast<std::uint32_t>(z * (divisions + 1) + x);
            const std::uint32_t i1 = i0 + 1U;
            const std::uint32_t i2 = i0 + static_cast<std::uint32_t>(divisions + 1);
            const std::uint32_t i3 = i2 + 1U;
            data.indices_.insert(data.indices_.end(),
                                 {i0, i2, i1, i1, i2, i3});
        }
    }
    return data;
}

// 物理实体与刚体的绑定：每帧把刚体位姿写回 Transform
struct PhysicsLink {
    ow::life::Handle<ow::scene::Entity> handle_{};
    ow::physics::BodyId body_{};
};

int run(const Options& options) {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 技术漫游", 1280, 720);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation_,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        OW_LOG_ERROR("Vulkan 设备创建失败");
        return 1;
    }

    scene::Scene scene;
    physics::World physics_world({.gravity_ = {0.0f, -9.81f, 0.0f},
                                  .create_ground_plane_ = true});

    gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
    renderer.setSunColor({1.0f, 0.95f, 0.88f}, 2.4f);
    renderer.setSunDirection(glm::normalize(glm::vec3(0.55f, -0.75f, 0.4f)));
    renderer.setAmbient({0.14f, 0.15f, 0.19f});
    renderer.setShadowDistance(70.0f);

    // 网格与材质
    const auto cube_mesh = gfx::Mesh::createCube(*device);
    const auto sphere_mesh = gfx::Mesh::createSphere(*device, 0.5f, 24, 12);
    const auto tower_mesh = gfx::Mesh::createSphere(*device, 0.5f, 32, 16);
    const Geometry ground_geometry = makeGround(80.0f, 24);
    const auto ground_mesh = std::make_shared<gfx::Mesh>(
        *device, ground_geometry.vertices_, ground_geometry.indices_);

    auto make_material = [](glm::vec3 base, float metallic, float roughness,
                            glm::vec3 emission = glm::vec3(0.0f)) {
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = base;
        material->metallic_ = metallic;
        material->roughness_ = roughness;
        material->emission_ = emission;
        material->shading_ = gfx::ShadingModel::Pbr;
        return material;
    };

    auto ground_material = make_material({0.26f, 0.27f, 0.30f}, 0.0f, 0.8f);
    // 地面用 Lambert：PBR 的 SDF AO 在贴地大平面上会把环境项压到 0，
    // 近处地面只剩阴影中的直射光，视觉上接近全黑
    ground_material->shading_ = gfx::ShadingModel::Lambert;
    // 展示球用 Lambert：无环境探针时 PBR 金属的镜面项会反射默认黑色环境，
    // 球面出现随视角滑动的黑块（视觉上的“光影果冻”）
    const auto metal_material = make_material({0.82f, 0.78f, 0.68f}, 0.0f, 0.7f);
    const auto copper_material = make_material({0.78f, 0.34f, 0.16f}, 0.0f, 0.7f);
    metal_material->shading_ = gfx::ShadingModel::Lambert;
    copper_material->shading_ = gfx::ShadingModel::Lambert;
    const auto teal_material = make_material({0.12f, 0.55f, 0.65f}, 0.7f, 0.25f);
    const auto wood_material = make_material({0.42f, 0.26f, 0.12f}, 0.0f, 0.7f);
    const auto rough_material = make_material({0.55f, 0.52f, 0.48f}, 0.0f, 0.95f);
    const auto glass_material = make_material({0.55f, 0.72f, 0.85f}, 0.0f, 0.35f);
    glass_material->alpha_ = 0.35f;
    glass_material->double_sided_ = true;
    glass_material->roughness_ = 0.2f;
    glass_material->shading_ = gfx::ShadingModel::Lambert;
    const auto glow_red = make_material({0.5f, 0.05f, 0.04f}, 0.0f, 0.5f,
                                        {4.5f, 0.35f, 0.22f});
    const auto glow_cyan = make_material({0.04f, 0.45f, 0.5f}, 0.0f, 0.5f,
                                         {0.25f, 3.6f, 4.4f});
    const auto glow_amber = make_material({0.55f, 0.32f, 0.05f}, 0.0f, 0.5f,
                                          {4.6f, 2.4f, 0.3f});

    const auto ground_clusters =
        gfx::buildMeshClusters(ground_mesh->cpuVertices(), ground_mesh->cpuIndices(), 8);
    const auto cube_clusters =
        gfx::buildMeshClusters(cube_mesh->cpuVertices(), cube_mesh->cpuIndices(), 8);
    const auto sphere_clusters =
        gfx::buildMeshClusters(sphere_mesh->cpuVertices(), sphere_mesh->cpuIndices(), 8);
    const auto tower_clusters = gfx::buildMeshClusters(
        tower_mesh->cpuVertices(), tower_mesh->cpuIndices(), 8);

    auto add_entity = [&](const std::shared_ptr<gfx::Mesh>& mesh,
                          const std::shared_ptr<gfx::Material>& material,
                          const glm::vec3& position, const glm::vec3& scale,
                          float yaw_degrees = 0.0f) {
        const auto handle = scene.createEntity();
        auto& entity = *scene.getEntity(handle);
        entity.transform().position_ = position;
        entity.transform().scale_ = scale;
        if (yaw_degrees != 0.0f) {
            entity.transform().rotation_ =
                glm::angleAxis(glm::radians(yaw_degrees), glm::vec3(0.0f, 1.0f, 0.0f));
        }
        entity.add<gfx::MeshComponent>(mesh, material);
        return handle;
    };

    auto clusterize = [&](life::Handle<scene::Entity> handle,
                          const std::vector<gfx::MeshCluster>& clusters) {
        scene.getEntity(handle)->get<gfx::MeshComponent>()->clusters_ = clusters;
    };

    // 地面（唯一的静态大网格，走 cluster 路径）
    const auto ground_handle =
        add_entity(ground_mesh, ground_material, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
    clusterize(ground_handle, ground_clusters);

    std::vector<PhysicsLink> physics_links;
    auto add_physics_box = [&](const glm::vec3& position, const glm::vec3& half_extent,
                               const std::shared_ptr<gfx::Material>& material,
                               bool dynamic, std::uint64_t sdf_id) {
        const auto handle = add_entity(cube_mesh, material, position,
                                       half_extent * 2.0f);
        physics::BodyDesc desc{};
        desc.shape_.type_ = physics::ShapeType::Box;
        desc.shape_.half_extent_ = half_extent;
        desc.position_ = position;
        desc.dynamic_ = dynamic;
        desc.friction_ = 0.6f;
        desc.restitution_ = 0.1f;
        const physics::BodyId body =
            physics_world.createBody(desc, static_cast<std::uint64_t>(physics_links.size() + 1));
        if (sdf_id != 0) {
            scene.getEntity(handle)->get<gfx::MeshComponent>()->sdf_instance_id_ = sdf_id;
        }
        physics_links.push_back({handle, body});
        return handle;
    };

    // 北侧 Nanite 塔：中心高密度球 + 8 层 × 6 个环绕 cube
    const auto tower_center = add_entity(tower_mesh, copper_material,
                                         {0.0f, 7.0f, -18.0f}, {9.0f, 9.0f, 9.0f});
    clusterize(tower_center, tower_clusters);
    const auto tower_top = add_entity(sphere_mesh, glow_amber,
                                      {0.0f, 15.0f, -18.0f}, {1.2f, 1.2f, 1.2f});
    clusterize(tower_top, sphere_clusters);
    for (int layer = 0; layer < 8; ++layer) {
        for (int i = 0; i < 6; ++i) {
            const float angle = (static_cast<float>(i) / 6.0f) * 6.2831853f +
                                static_cast<float>(layer) * 0.42f;
            const glm::vec3 position = {
                std::cos(angle) * 6.2f, 1.8f + static_cast<float>(layer) * 1.55f,
                -18.0f + std::sin(angle) * 6.2f};
            const auto handle = add_entity(
                cube_mesh, (layer + i) % 2 == 0 ? copper_material : teal_material,
                position, {0.7f, 1.1f, 0.7f}, glm::degrees(angle));
            clusterize(handle, cube_clusters);
        }
    }

    // 东侧 GI 回廊：两排自发光柱 + 顶棚
    for (int i = 0; i < 5; ++i) {
        const float z = -8.0f + static_cast<float>(i) * 4.0f;
        add_entity(cube_mesh, (i % 3 == 0) ? glow_red : (i % 3 == 1 ? glow_cyan : glow_amber),
                   {16.0f, 3.0f, z}, {0.5f, 6.0f, 0.5f});
        add_entity(cube_mesh, (i % 3 == 1) ? glow_red : (i % 3 == 2 ? glow_cyan : glow_amber),
                   {24.0f, 3.0f, z}, {0.5f, 6.0f, 0.5f});
    }
    add_entity(cube_mesh, rough_material, {20.0f, 6.8f, -0.0f}, {9.0f, 0.3f, 9.0f});
    add_entity(cube_mesh, rough_material, {20.0f, 3.0f, -9.5f}, {9.0f, 6.0f, 0.3f});

    // 西侧物理区：底座 + 27 箱堆叠 + 两个 Hinge 摆锤 + 3 个动态球
    add_physics_box({-20.0f, 0.4f, 0.0f}, {4.0f, 0.4f, 4.0f}, rough_material, false, 0);
    for (int y = 0; y < 3; ++y) {
        for (int z = 0; z < 3; ++z) {
            for (int x = 0; x < 3; ++x) {
                const glm::vec3 position = {-20.0f + (static_cast<float>(x) - 1.0f) * 0.9f,
                                            1.3f + static_cast<float>(y) * 0.9f,
                                            0.0f + (static_cast<float>(z) - 1.0f) * 0.9f};
                const std::uint64_t sdf_id =
                    2000U + static_cast<std::uint64_t>((y * 9 + z * 3 + x) + 1);
                add_physics_box(position, {0.42f, 0.42f, 0.42f}, copper_material, true,
                                sdf_id);
            }
        }
    }
    for (int side = 0; side < 2; ++side) {
        const float z = side == 0 ? -4.5f : 4.5f;
        add_physics_box({-20.0f, 7.5f, z}, {0.1f, 0.1f, 0.1f}, teal_material, false, 0);
        const auto plank_handle = add_entity(cube_mesh, wood_material,
                                             {-19.5f, 6.5f, z}, {2.6f, 0.25f, 0.5f});
        scene.getEntity(plank_handle)->get<gfx::MeshComponent>()->sdf_instance_id_ =
            2100U + static_cast<std::uint64_t>(side);
        physics::BodyDesc plank_desc{};
        plank_desc.shape_.type_ = physics::ShapeType::Box;
        plank_desc.shape_.half_extent_ = {1.3f, 0.12f, 0.25f};
        plank_desc.position_ = {-19.5f, 6.5f, z};
        plank_desc.friction_ = 0.4f;
        plank_desc.restitution_ = 0.1f;
        const physics::BodyId plank_body =
            physics_world.createBody(plank_desc, 300U + static_cast<std::uint64_t>(side));
        physics_links.push_back({plank_handle, plank_body});

        // 静态锚点刚体（不挂网格）
        physics::BodyDesc anchor_desc{};
        anchor_desc.shape_.type_ = physics::ShapeType::Box;
        anchor_desc.shape_.half_extent_ = {0.1f, 0.1f, 0.1f};
        anchor_desc.position_ = {-20.0f, 7.5f, z};
        anchor_desc.dynamic_ = false;
        const physics::BodyId anchor_body = physics_world.createBody(anchor_desc);

        physics::JointDesc hinge{};
        hinge.type_ = physics::JointDesc::Type::Hinge;
        hinge.body_a_ = anchor_body;
        hinge.body_b_ = plank_body;
        hinge.anchor_a_ = {-20.0f, 6.5f, z};
        hinge.anchor_b_ = {-20.0f, 6.5f, z};
        hinge.axis_ = {0.0f, 0.0f, 1.0f};
        physics_world.createJoint(hinge);
    }
    for (int i = 0; i < 3; ++i) {
        const auto handle = add_entity(sphere_mesh, metal_material,
                                       {-23.0f + static_cast<float>(i) * 1.5f, 9.0f, 2.5f},
                                       {1.4f, 1.4f, 1.4f});
        scene.getEntity(handle)->get<gfx::MeshComponent>()->sdf_instance_id_ =
            2200U + static_cast<std::uint64_t>(i);
        physics::BodyDesc desc{};
        desc.shape_.type_ = physics::ShapeType::Sphere;
        desc.shape_.radius_ = 0.7f;
        desc.position_ = {-23.0f + static_cast<float>(i) * 1.5f, 9.0f, 2.5f};
        desc.restitution_ = 0.45f;
        const physics::BodyId body =
            physics_world.createBody(desc, 400U + static_cast<std::uint64_t>(i));
        physics_links.push_back({handle, body});
    }

    // 南侧材质球阵列
    const std::array<std::shared_ptr<gfx::Material>, 8> ball_materials = {
        metal_material, copper_material, rough_material, glass_material,
        glow_red,       glow_cyan,       glow_amber,     metal_material};
    for (int i = 0; i < 8; ++i) {
        const float x = -7.0f + static_cast<float>(i) * 2.0f;
        add_entity(cube_mesh, rough_material, {x, 0.6f, 18.0f}, {0.5f, 1.2f, 0.5f});
        add_entity(sphere_mesh, ball_materials[i], {x, 2.1f, 18.0f}, {1.6f, 1.6f, 1.6f});
    }

    // 外围远景柱（实例化普通路径，不进 cluster 槽位）
    for (int i = 0; i < 24; ++i) {
        const float angle = static_cast<float>(i) / 24.0f * 6.2831853f;
        add_entity(cube_mesh, i % 2 == 0 ? teal_material : copper_material,
                   {std::cos(angle) * 46.0f, 7.0f, std::sin(angle) * 46.0f},
                   {2.0f, 14.0f, 2.0f}, glm::degrees(angle));
    }

    // 第一人称角色：脚底位置 + 胶囊
    const glm::vec3 spawn_position{0.0f, 0.05f, 14.0f};
    physics::CharacterDesc character_desc{};
    character_desc.position_ = spawn_position;
    character_desc.radius_ = 0.35f;
    character_desc.height_ = 1.7f;
    auto character = physics_world.createCharacter(character_desc);
    if (character == nullptr) {
        OW_LOG_ERROR("角色控制器创建失败");
        return 1;
    }

    // SDF clipmap：32³ / 32m，跟随玩家；物理体作为动态实例
    TaskScheduler scheduler(3);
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
    std::vector<float> zero_emission(fallback_pixels.size(), 0.0f);
    rhi::TextureDesc emission_desc = sdf_desc;
    emission_desc.pixels_ = std::as_bytes(std::span(zero_emission));
    auto emission_texture =
        std::make_shared<gfx::Texture>(device->createTexture(emission_desc));
    glm::vec3 sdf_bounds_min = glm::vec3(-kSdfExtent * 0.5f);
    glm::vec3 sdf_bounds_size = glm::vec3(kSdfExtent);
    renderer.setSceneSdf(sdf_texture,
                         glm::min(sdf_bounds_min, sdf_bounds_min + sdf_bounds_size),
                         glm::max(sdf_bounds_min, sdf_bounds_min + sdf_bounds_size));

    // 动态 SDF 实例 ID：物理箱 / 摆锤 / 球
    std::vector<std::uint64_t> dynamic_ids;
    for (const PhysicsLink& link : physics_links) {
        const scene::Entity* entity = scene.getEntity(link.handle_);
        if (entity == nullptr) {
            continue;
        }
        const auto* component = entity->get<gfx::MeshComponent>();
        if (component != nullptr && component->sdf_instance_id_ != 0) {
            dynamic_ids.push_back(component->sdf_instance_id_);
        }
    }
    std::sort(dynamic_ids.begin(), dynamic_ids.end());

    const glm::vec3 initial_center = spawn_position + glm::vec3(0.0f, 1.6f, 0.0f);
    // 首次构建：update 只负责提交，完成结果由 wait 应用
    clipmap.update(initial_center, scene, dynamic_ids);
    clipmap.wait();
    if (clipmap.hasVolume()) {
        device->updateTexture(
            sdf_texture->rhiTexture(),
            std::as_bytes(std::span(clipmap.volume().pixels_)));
        device->updateTexture(
            emission_texture->rhiTexture(),
            std::as_bytes(std::span(clipmap.volume().emission_)));
        sdf_bounds_min = clipmap.volume().bounds_min_;
        sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
        renderer.setSceneSdf(sdf_texture, sdf_bounds_min,
                             sdf_bounds_min + sdf_bounds_size);
    }

    rhi::Extent2D extent = device->extent();
    auto color_target = device->createRenderTarget(
        {.size_ = extent, .format_ = device->swapchainFormat()});
    auto depth_target = device->createRenderTarget(
        {.size_ = extent, .format_ = rhi::RenderTargetFormat::Depth32Float});
    gfx::GiPass gi_pass(*device, OW_SHADER_DIR, extent);
    gi_pass.setIntensity(1.15f);
    gfx::PostProcess post_process(*device, OW_SHADER_DIR, extent);

    gfx::Camera camera;
    camera.setPerspective(70.0f, 0.1f, 250.0f);
    camera.setAspectRatio(static_cast<float>(extent.width_) /
                          static_cast<float>(extent.height_));

    std::unique_ptr<debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([]() {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            auto* draw = ImGui::GetBackgroundDrawList();
            draw->AddText({24.0f, display.y - 92.0f}, IM_COL32(255, 255, 255, 230),
                          "OW 技术漫游：虚拟几何 / GI / 物理 / 动态 SDF");
            draw->AddText({24.0f, display.y - 66.0f}, IM_COL32(190, 200, 215, 205),
                          "WASD 移动  Shift 冲刺  Space 跳跃  鼠标视角  F1 面板  ESC 退出");
            draw->AddText({24.0f, display.y - 40.0f}, IM_COL32(160, 175, 195, 185),
                          "1 GPU剔除  2 屏幕GI  3 世界GI  T 自动旋转");
        });
    } catch (const std::exception& error) {
        OW_LOG_WARN("覆盖层不可用：{}", error.what());
    }

    input::Input input;
    bool relative_mouse = false;
    if (options.frames_ == 0) {
        window.setRelativeMouseMode(true);
        relative_mouse = true;
    }
    // 运行时出生朝向材质球区（+Z）；自测朝塔（-Z）避免撞到展示物
    float yaw = options.frames_ > 0 ? 3.14159265f : 0.0f;
    float pitch = -0.08f;
    float current_fov = 70.0f;
    glm::vec3 previous_forward{0.0f, 0.0f, -1.0f};
    bool gpu_culling = true;
    bool gi_enabled = true;
    bool world_gi_enabled = true;
    bool auto_rotate = false;
    gfx::RendererStats last_stats{};
    float last_frame_ms = 0.0f;
    int frame = 0;
    int sdf_applies = clipmap.hasVolume() ? 1 : 0;
    int dynamic_sdf_updates = 0;
    std::uint32_t max_cluster_visible = 0;
    const auto start_time = std::chrono::steady_clock::now();
    auto last_frame_time = start_time;

    while (!window.closeRequested()) {
        input.beginFrame();
        gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
            if (event.type_ == gfx::WindowEvent::Type::MouseButtonDown &&
                event.button_ == 1 && !relative_mouse && overlay &&
                !overlay->visible()) {
                window.setRelativeMouseMode(true);
                relative_mouse = true;
            }
        }
        if (input.keyPressed(input::Key::Escape)) {
            if (overlay && overlay->visible()) {
                overlay->setVisible(false);
                window.setRelativeMouseMode(true);
                relative_mouse = true;
            } else {
                window.requestClose();
                break;
            }
        }
        if (input.keyPressed(input::Key::F1)) {
            if (overlay) {
                overlay->toggleVisible();
                if (overlay->visible()) {
                    window.setRelativeMouseMode(false);
                    relative_mouse = false;
                } else {
                    window.setRelativeMouseMode(true);
                    relative_mouse = true;
                }
            }
        }
        if (input.keyPressed(input::Key::Num1)) {
            gpu_culling = !gpu_culling;
            renderer.setGpuClusterCulling(gpu_culling);
        }
        if (input.keyPressed(input::Key::Num2)) {
            gi_enabled = !gi_enabled;
        }
        if (input.keyPressed(input::Key::Num3)) {
            world_gi_enabled = !world_gi_enabled;
        }
        if (relative_mouse) {
            // forward = (sin(yaw), 0, cos(yaw))：右移鼠标应减小 yaw，
            // 视线才向屏幕右方转
            yaw -= input.mouseDelta().x * 0.0032f;
            pitch -= input.mouseDelta().y * 0.0032f;
            pitch = std::clamp(pitch, -1.45f, 1.45f);
        }

        const auto now = std::chrono::steady_clock::now();
        // 自测用固定步长：隐藏窗口帧率极高，真实帧时会让物理/角色推进过慢
        const float delta_seconds =
            options.frames_ > 0
                ? (1.0f / 60.0f)
                : std::clamp(std::chrono::duration<float>(now - last_frame_time).count(),
                             0.001f, 0.05f);
        last_frame_time = now;

        glm::vec3 forward = {std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                             std::cos(yaw) * std::cos(pitch)};
        glm::vec3 forward_flat = {std::sin(yaw), 0.0f, std::cos(yaw)};
        if (glm::length(forward_flat) < 1e-5f) {
            forward_flat = {0.0f, 0.0f, -1.0f};
        }
        forward_flat = glm::normalize(forward_flat);
        // 屏幕右方向 = forward × up = (-cos(yaw), 0, sin(yaw))；
        // 之前写成 (z, 0, -x)，A/D 与鼠标水平方向一起反了
        const glm::vec3 right_flat =
            glm::normalize(glm::cross(forward_flat, glm::vec3(0.0f, 1.0f, 0.0f)));

        glm::vec3 move{0.0f};
        if (options.frames_ > 0) {
            move = forward_flat;  // 自测：一直向前走
        } else if (!relative_mouse) {
            // 面板打开时留出鼠标给 ImGui，不移动
        } else {
            if (input.keyDown(input::Key::W)) {
                move += forward_flat;
            }
            if (input.keyDown(input::Key::S)) {
                move -= forward_flat;
            }
            if (input.keyDown(input::Key::D)) {
                move += right_flat;
            }
            if (input.keyDown(input::Key::A)) {
                move -= right_flat;
            }
        }
        const bool sprint = input.keyDown(input::Key::LeftShift);
        const float speed = sprint ? 12.0f : 6.0f;
        if (glm::length(move) > 0.0f) {
            move = glm::normalize(move) * speed;
        }
        character->setVelocity(move);
        if (options.frames_ == 0 && relative_mouse &&
            input.keyPressed(input::Key::Space)) {
            character->requestJump(4.5f);
        }
        character->update(delta_seconds);

        if (options.frames_ > 0) {
            yaw += delta_seconds * 0.25f;
        }
        if (auto_rotate) {
            yaw += delta_seconds * 3.0f;
        }

        // 物理步进 + 同步动态实体
        physics_world.step(delta_seconds);
        for (const PhysicsLink& link : physics_links) {
            scene::Entity* entity = scene.getEntity(link.handle_);
            if (entity == nullptr) {
                continue;
            }
            entity->transform().position_ = physics_world.bodyPosition(link.body_);
            entity->transform().rotation_ = physics_world.bodyRotation(link.body_);
        }

        const glm::vec3 eye = character->position() + glm::vec3(0.0f, 1.55f, 0.0f);
        // 冲刺时轻微拉大 FOV，增强速度感
        const float target_fov = (sprint && glm::length(move) > 0.0f) ? 76.0f : 70.0f;
        current_fov += (target_fov - current_fov) * std::min(1.0f, delta_seconds * 8.0f);
        camera.setPerspective(current_fov, 0.1f, 250.0f);
        camera.setPosition(eye);
        camera.setTarget(eye + forward);
        {
            // GI 时间累积的自适应运动量：角速度 + 移动速度
            const float angle = glm::degrees(
                std::acos(std::clamp(glm::dot(forward, previous_forward), -1.0f, 1.0f)));
            const float speed_now = glm::length(character->velocity());
            gi_pass.setFrameMotion(
                std::clamp(angle * 0.12f + speed_now * 0.08f, 0.0f, 1.0f));
            previous_forward = forward;
        }

        // SDF 动态更新（物理体每帧移动）
        if (clipmap.update(eye, scene, dynamic_ids)) {
            if (clipmap.lastRebuildStats().dynamic_update_) {
                ++dynamic_sdf_updates;
            }
            device->updateTexture(
                sdf_texture->rhiTexture(),
                std::as_bytes(std::span(clipmap.volume().pixels_)));
            device->updateTexture(
                emission_texture->rhiTexture(),
                std::as_bytes(std::span(clipmap.volume().emission_)));
            sdf_bounds_min = clipmap.volume().bounds_min_;
            sdf_bounds_size = clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
            renderer.setSceneSdf(sdf_texture, sdf_bounds_min, sdf_bounds_min + sdf_bounds_size);
            ++sdf_applies;
        }

        if (!device->beginFrame()) {
            continue;
        }
        const rhi::Extent2D current_extent = device->extent();
        if (current_extent.width_ != extent.width_ ||
            current_extent.height_ != extent.height_) {
            device->waitIdle();
            extent = current_extent;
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
        scene_pass.clear_color_ = {.red_ = 0.03f, .green_ = 0.04f, .blue_ = 0.06f,
                                   .alpha_ = 1.0f};
        commands.beginPass(scene_pass);
        renderer.drawSky(commands);
        const gfx::RendererStats stats = renderer.render(commands, extent, scene, camera);
        last_stats = stats;
        commands.endPass();
        // 用上一帧深度生成 HZB，供下帧 cluster 遮挡剔除
        renderer.generateClusterHzb(commands, *depth_target, extent);

        gi_pass.render(commands, *depth_target, sdf_texture->rhiTexture(), sdf_bounds_min,
                       sdf_bounds_size, camera.projectionMatrix() * camera.viewMatrix(),
                       camera.position(), &emission_texture->rhiTexture());
        post_process.prepare(commands, *color_target);

        device->beginSwapchainPass();
        post_process.composite(commands, *color_target);
        if (overlay) {
            overlay->beginFrame();
            const float elapsed =
                std::chrono::duration<float>(now - start_time).count();
            overlay->setStats({.fps_ = last_frame_ms > 0.0f ? 1000.0f / last_frame_ms : 0.0f,
                               .frame_ms_ = last_frame_ms,
                               .draw_calls_ = last_stats.draw_calls_,
                               .entity_count_ =
                                   static_cast<std::uint32_t>(scene.entityCount())});
            overlay->setPanel([&]() {
                ImGui::Begin("OW 技术漫游");
                ImGui::Text("帧 %.2f ms  FPS %.0f", last_frame_ms,
                            last_frame_ms > 0.0f ? 1000.0f / last_frame_ms : 0.0f);
                ImGui::Text("实体 %zu  draw %u", scene.entityCount(),
                            last_stats.draw_calls_);
                ImGui::Text("cluster 可见 %u / %u", last_stats.cluster_visible_,
                            last_stats.cluster_total_);
                ImGui::Text("物理体 %zu  SDF 应用 %d  动态 %d", physics_world.bodyCount(),
                            sdf_applies, dynamic_sdf_updates);
                ImGui::Text("位置 (%.1f, %.1f, %.1f)", eye.x, eye.y, eye.z);
                ImGui::Separator();
                ImGui::Text("1 GPU剔除 [%s]  2 屏幕GI [%s]  3 世界GI [%s]",
                            gpu_culling ? "开" : "关", gi_enabled ? "开" : "关",
                            world_gi_enabled ? "开" : "关");
                ImGui::Text("RenderDoc 可用；F1 关闭面板");
                ImGui::End();
            });
            overlay->endFrame(commands);
        }
        device->endSwapchainPass();
        device->endFrame();

        max_cluster_visible = std::max(max_cluster_visible, last_stats.cluster_visible_);
        last_frame_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - last_frame_time)
                .count();
        last_frame_time = std::chrono::steady_clock::now();
        ++frame;
        if (options.frames_ > 0 && frame >= options.frames_) {
            break;
        }
    }

    if (options.frames_ > 0) {
        bool all_ok = true;
        auto check = [&](bool condition, const char* name) {
            if (condition) {
                std::printf("[OK] %s\n", name);
            } else {
                std::printf("[FAIL] %s\n", name);
                all_ok = false;
            }
        };
        const float walked = glm::length(character->position() - spawn_position);
        std::printf("[INFO] 自测前进距离 %.2f 米（120 帧 / 2 秒）\n", walked);
        check(walked > 4.0f, "第一人称角色前进超过 4 米");
        std::size_t grounded = 0;
        for (const PhysicsLink& link : physics_links) {
            const glm::vec3 position = physics_world.bodyPosition(link.body_);
            if (position.y < 3.0f) {
                ++grounded;
            }
        }
        check(grounded >= 20, "物理堆叠至少 20 个刚体落地");
        {
            const glm::mat4 vp = camera.projectionMatrix() * camera.viewMatrix();
            const gfx::Frustum frustum = gfx::Frustum::fromMatrix(vp);
            const scene::Entity* ground_entity = scene.getEntity(ground_handle);
            const auto* ground_component = ground_entity->get<gfx::MeshComponent>();
            const glm::mat4 ground_model = ground_entity->transform().matrix();
            std::uint32_t ground_cpu = 0;
            for (const gfx::MeshCluster& cluster : ground_component->clusters_) {
                const glm::vec3 center =
                    glm::vec3(ground_model * glm::vec4(cluster.bounds_center_, 1.0f));
                if (frustum.intersectsSphere(center, cluster.bounds_radius_)) {
                    ++ground_cpu;
                }
            }
            // GPU 命令异步执行，读回计数前等待完成
            device->waitIdle();
            const std::uint32_t ground_gpu =
                renderer.debugClusterVisibleCount(ground_handle);
            std::printf("[INFO] 地面簇 CPU=%u GPU=%u 总数=%zu\n", ground_cpu, ground_gpu,
                        ground_component->clusters_.size());
            check(ground_component->clusters_.size() > 64,
                  "地面网格簇数超过单工作组上限");
            check(ground_gpu == ground_cpu, "地面簇 GPU 剔除计数与 CPU 一致");
        }
        check(max_cluster_visible > 0, "GPU 逐簇剔除有可见 cluster");
        check(sdf_applies > 0, "SDF clipmap 应用到渲染器");
        check(dynamic_sdf_updates > 0, "动态 SDF 检测到物理体位置变化");
        check(gi_pass.frameIndex() > 0, "GI pass 已运行");
        check(gi_pass.worldGiTexture() != nullptr, "GPU 世界 GI 缓存纹理已创建");
        check(device->validationErrorCount() == 0, "验证层零错误");
        check(all_ok, "tech_tour 全部用例通过");
    }

    OW_LOG_INFO("技术漫游示例退出");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parseOptions(argc, argv);
        return run(options);
    } catch (const std::exception& error) {
        OW_LOG_ERROR("技术漫游异常：{}", error.what());
        return 1;
    }
}
