// 地形/植被示例：高度图分块地形（LOD + 裙边）+ 抖动网格植被 + 风摆。
// 运行：ow_terrain_demo [--frames N] [--no-validation]

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/terrain.hpp>
#include <ow/gfx/window.hpp>
#include <ow/log.hpp>
#include <ow/physics/terrain_collision.hpp>
#include <ow/physics/world.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow_engine.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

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
        } else {
            std::printf("用法：ow_terrain_demo [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

float terrainHeight(float x, float z) {
    // 大丘 + 两组起伏 + 细噪声：示例用确定性函数，对应真实项目里的高度图资产
    const float hill = 13.0f * std::exp(-((x + 32.0f) * (x + 32.0f) +
                                         (z - 18.0f) * (z - 18.0f)) /
                                        4200.0f);
    const float ridge = 3.2f * std::sin(x * 0.032f) * std::cos(z * 0.036f);
    const float detail = 0.7f * std::sin(x * 0.11f + 1.7f) * std::sin(z * 0.09f);
    return hill + ridge + detail - 2.0f;
}

void addTriangle(ow::gfx::MeshData& mesh, const glm::vec3& a, const glm::vec3& b,
                 const glm::vec3& c, const glm::vec3& color) {
    glm::vec3 normal = glm::cross(b - a, c - a);
    const float length = glm::length(normal);
    normal = length > 1e-8f ? normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
    const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices_.size());
    for (const glm::vec3& position : {a, b, c}) {
        ow::gfx::Vertex vertex;
        vertex.position_ = position;
        vertex.normal_ = normal;
        vertex.color_ = color;
        mesh.vertices_.push_back(vertex);
    }
    mesh.indices_.push_back(base);
    mesh.indices_.push_back(base + 1U);
    mesh.indices_.push_back(base + 2U);
}

ow::gfx::MeshData makeTreeMesh() {
    ow::gfx::MeshData mesh;
    constexpr int kSegments = 7;
    const glm::vec3 trunk_color{0.28f, 0.18f, 0.1f};
    const glm::vec3 leaf_color{0.16f, 0.33f, 0.13f};
    // 树干圆柱
    for (int i = 0; i < kSegments; ++i) {
        const float a0 = static_cast<float>(i) / kSegments * 6.2831853f;
        const float a1 = static_cast<float>(i + 1) / kSegments * 6.2831853f;
        const glm::vec3 b0(std::cos(a0) * 0.12f, 0.0f, std::sin(a0) * 0.12f);
        const glm::vec3 b1(std::cos(a1) * 0.12f, 0.0f, std::sin(a1) * 0.12f);
        const glm::vec3 t0(b0.x, 1.2f, b0.z);
        const glm::vec3 t1(b1.x, 1.2f, b1.z);
        addTriangle(mesh, b0, t0, b1, trunk_color);
        addTriangle(mesh, b1, t0, t1, trunk_color);
    }
    // 三层锥形树冠
    const struct Layer {
        float base_y;
        float radius;
        float height;
    } layers[] = {{0.85f, 0.95f, 1.05f}, {1.45f, 0.72f, 0.95f}, {1.95f, 0.48f, 0.8f}};
    for (const Layer& layer : layers) {
        const glm::vec3 apex(0.0f, layer.base_y + layer.height, 0.0f);
        for (int i = 0; i < kSegments; ++i) {
            const float a0 = static_cast<float>(i) / kSegments * 6.2831853f;
            const float a1 = static_cast<float>(i + 1) / kSegments * 6.2831853f;
            const glm::vec3 p0(std::cos(a0) * layer.radius, layer.base_y,
                               std::sin(a0) * layer.radius);
            const glm::vec3 p1(std::cos(a1) * layer.radius, layer.base_y,
                               std::sin(a1) * layer.radius);
            addTriangle(mesh, p0, apex, p1, leaf_color);
        }
    }
    return mesh;
}

ow::gfx::MeshData makeGrassMesh() {
    ow::gfx::MeshData mesh;
    const glm::vec3 color{0.2f, 0.42f, 0.16f};
    constexpr float kWidth = 0.32f;
    constexpr float kHeight = 0.55f;
    for (int i = 0; i < 3; ++i) {
        const float angle = static_cast<float>(i) * 1.04719755f;
        const glm::vec3 dir(std::cos(angle), 0.0f, std::sin(angle));
        const glm::vec3 side(-dir.z, 0.0f, dir.x);
        const glm::vec3 bottom0 = -side * kWidth;
        const glm::vec3 bottom1 = side * kWidth;
        const glm::vec3 top0 = bottom0 + glm::vec3(0.0f, kHeight, 0.0f);
        const glm::vec3 top1 = bottom1 + glm::vec3(0.0f, kHeight, 0.0f);
        addTriangle(mesh, bottom0, top0, bottom1, color);
        addTriangle(mesh, bottom1, top0, top1, color);
    }
    return mesh;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);
    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 地形/植被", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        OW_LOG_ERROR("Vulkan 设备创建失败");
        return 1;
    }

    // 高度图 257²，覆盖 256m
    constexpr std::uint32_t kResolution = 257;
    constexpr float kSize = 256.0f;
    std::vector<float> heights(static_cast<std::size_t>(kResolution) * kResolution);
    for (std::uint32_t z = 0; z < kResolution; ++z) {
        for (std::uint32_t x = 0; x < kResolution; ++x) {
            const float wx = static_cast<float>(x) / (kResolution - 1U) * kSize - kSize * 0.5f;
            const float wz = static_cast<float>(z) / (kResolution - 1U) * kSize - kSize * 0.5f;
            heights[static_cast<std::size_t>(z) * kResolution + x] = terrainHeight(wx, wz);
        }
    }
    ow::gfx::Terrain terrain(kResolution, kSize, std::move(heights));

    ow::scene::Scene scene;
    auto terrain_material = std::make_shared<ow::gfx::Material>();
    terrain_material->shading_ = ow::gfx::ShadingModel::Pbr;
    terrain_material->base_color_ = glm::vec3(1.0f);
    terrain_material->metallic_ = 0.0f;
    terrain_material->roughness_ = 0.92f;
    terrain_material->double_sided_ = true;  // 裙边背面也要封住 LOD 接缝

    const std::uint32_t lod_steps[] = {1, 2, 4};
    const auto chunks = terrain.buildChunks(4, 32, lod_steps, 2.0f);
    const float chunk_size = kSize / 4.0f;
    for (const auto& chunk : chunks) {
        const glm::vec3 chunk_center =
            chunk.origin_ + glm::vec3(chunk_size * 0.5f, 0.0f, chunk_size * 0.5f);
        std::vector<std::shared_ptr<ow::gfx::Mesh>> lod_meshes;
        for (const auto& lod : chunk.lods_) {
            ow::gfx::MeshData data = lod;
            for (auto& vertex : data.vertices_) {
                // 局部坐标以 chunk 中心为原点，实体位置用中心 → LOD 距离按中心计算
                vertex.position_ -= glm::vec3(chunk_size * 0.5f, 0.0f, chunk_size * 0.5f);
                const float t = std::clamp((vertex.position_.y + 3.0f) / 16.0f, 0.0f, 1.0f);
                vertex.color_ = glm::mix(glm::vec3(0.16f, 0.3f, 0.12f),
                                         glm::vec3(0.42f, 0.4f, 0.32f), t);
                if (vertex.position_.y < -1.2f) {
                    vertex.color_ = glm::mix(vertex.color_, glm::vec3(0.25f, 0.29f, 0.24f), 0.5f);
                }
            }
            lod_meshes.push_back(std::make_shared<ow::gfx::Mesh>(
                *device, data.vertices_, data.indices_));
        }
        const auto entity = scene.createEntity();
        auto* node = scene.getEntity(entity);
        node->transform().position_ = chunk_center;
        auto& component = node->add<ow::gfx::MeshComponent>(
            lod_meshes.front(), terrain_material, "terrain_chunk", "terrain");
        component.lod_meshes_ = lod_meshes;
        component.lod_max_distances_ = {chunk_size * 1.4f, chunk_size * 3.0f, 1.0e9f};
        node->setStatic(true);
    }

    // 植被
    const auto tree_mesh_data = makeTreeMesh();
    const auto grass_mesh_data = makeGrassMesh();
    const auto tree_mesh = std::make_shared<ow::gfx::Mesh>(
        *device, tree_mesh_data.vertices_, tree_mesh_data.indices_);
    const auto grass_mesh = std::make_shared<ow::gfx::Mesh>(
        *device, grass_mesh_data.vertices_, grass_mesh_data.indices_);
    auto tree_material = std::make_shared<ow::gfx::Material>();
    tree_material->shading_ = ow::gfx::ShadingModel::Pbr;
    tree_material->base_color_ = glm::vec3(1.0f);
    tree_material->roughness_ = 0.85f;
    tree_material->wind_strength_ = 0.28f;
    auto grass_material = std::make_shared<ow::gfx::Material>();
    grass_material->shading_ = ow::gfx::ShadingModel::Lambert;
    grass_material->base_color_ = glm::vec3(1.0f);
    grass_material->double_sided_ = true;
    grass_material->wind_strength_ = 0.55f;

    const auto add_vegetation = [&](const std::shared_ptr<ow::gfx::Mesh>& mesh,
                                    const std::shared_ptr<ow::gfx::Material>& material,
                                    const ow::gfx::VegetationScatterConfig& config,
                                    const char* name) {
        const auto placements = ow::gfx::scatterVegetation(terrain, config);
        for (const auto& placement : placements) {
            const auto entity = scene.createEntity();
            auto* node = scene.getEntity(entity);
            node->transform().position_ = placement.position_;
            node->transform().rotation_ =
                glm::angleAxis(placement.yaw_, glm::vec3(0.0f, 1.0f, 0.0f));
            node->transform().scale_ = glm::vec3(placement.scale_);
            node->add<ow::gfx::MeshComponent>(mesh, material, name, name);
            node->setStatic(true);
        }
        OW_LOG_INFO("{}：{} 实例", name, placements.size());
        return placements.size();
    };

    ow::gfx::VegetationScatterConfig tree_config;
    tree_config.count_ = 900;
    tree_config.min_normal_y_ = 0.72f;
    tree_config.min_scale_ = 0.8f;
    tree_config.max_scale_ = 1.3f;
    tree_config.seed_ = 0x51A7u;
    const std::size_t tree_count =
        add_vegetation(tree_mesh, tree_material, tree_config, "tree");

    ow::gfx::VegetationScatterConfig grass_config;
    grass_config.count_ = 2600;
    grass_config.min_normal_y_ = 0.82f;
    grass_config.min_scale_ = 0.65f;
    grass_config.max_scale_ = 1.1f;
    grass_config.seed_ = 0x9C31u;
    const std::size_t grass_count =
        add_vegetation(grass_mesh, grass_material, grass_config, "grass");

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 1.0f, 0.3f}));
    renderer.setSunColor({1.0f, 0.96f, 0.88f}, 1.25f);
    renderer.setAmbient({0.18f, 0.2f, 0.24f});
    renderer.setShadowDistance(160.0f);

    // 地形碰撞：HeightField 静态刚体 + 几个落地球演示
    ow::physics::WorldDesc physics_desc{};
    physics_desc.create_ground_plane_ = false;
    ow::physics::World physics_world(physics_desc);
    const ow::physics::BodyId terrain_body =
        ow::physics::createTerrainBody(physics_world, terrain);
    if (!terrain_body.valid()) {
        OW_LOG_WARN("地形 HeightField 创建失败，跳过物理演示");
    }
    struct FallingBall {
        ow::physics::BodyId body_;
        ow::life::Handle<ow::scene::Entity> entity_;
    };
    std::vector<FallingBall> balls;
    if (terrain_body.valid()) {
        const auto ball_mesh = ow::gfx::Mesh::createSphere(*device, 0.8f, 16, 12);
        auto ball_material = std::make_shared<ow::gfx::Material>();
        ball_material->shading_ = ow::gfx::ShadingModel::Pbr;
        ball_material->base_color_ = {0.55f, 0.65f, 0.85f};
        ball_material->metallic_ = 0.7f;
        ball_material->roughness_ = 0.2f;
        for (int i = 0; i < 4; ++i) {
            const float bx = -12.0f + static_cast<float>(i) * 8.0f;
            const float bz = 4.0f - static_cast<float>(i) * 3.0f;
            ow::physics::BodyDesc ball{};
            ball.shape_.type_ = ow::physics::ShapeType::Sphere;
            ball.shape_.radius_ = 0.8f;
            ball.position_ = {bx, terrain.heightAt(bx, bz) + 10.0f, bz};
            const auto body = physics_world.createBody(ball);
            if (!body.valid()) {
                continue;
            }
            const auto entity = scene.createEntity();
            auto* node = scene.getEntity(entity);
            node->transform().position_ = ball.position_;
            node->add<ow::gfx::MeshComponent>(ball_mesh, ball_material, "falling_ball",
                                              "ball");
            balls.push_back({body, entity});
        }
    }

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 700.0f);
    camera.setAspectRatio(1280.0f / 720.0f);

    const auto start_time = std::chrono::steady_clock::now();
    float last_seconds = 0.0f;
    int frame = 0;
    while (!window.closeRequested()) {
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
        }
        if (window.closeRequested()) {
            break;
        }
        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        const float seconds =
            std::chrono::duration<float>(std::chrono::steady_clock::now() - start_time).count();
        const float dt = std::clamp(seconds - last_seconds, 0.0f, 0.1f);
        last_seconds = seconds;
        physics_world.step(dt);
        for (const FallingBall& ball : balls) {
            if (auto* entity = scene.getEntity(ball.entity_)) {
                entity->transform().position_ = physics_world.bodyPosition(ball.body_);
            }
        }
        const float angle = seconds * 0.035f;
        camera.setPosition({std::cos(angle) * 100.0f, 34.0f, std::sin(angle) * 100.0f});
        camera.setTarget({0.0f, 4.0f, 0.0f});
        const auto extent = device->extent();
        if (extent.height_ > 0) {
            camera.setAspectRatio(static_cast<float>(extent.width_) /
                                  static_cast<float>(extent.height_));
        }

        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        renderer.renderShadow(device->commandList(), scene, camera);
        renderer.setTime(seconds);
        device->beginSwapchainPass();
        (void)renderer.render(device->commandList(), extent, scene, camera);
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧（地形分块 {}，植被 {}）", frame, chunks.size(),
                tree_count + grass_count);
    return 0;
}
