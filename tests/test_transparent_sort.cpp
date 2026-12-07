// 透明排序测试：两个透明 quad，几何中心与模型原点距离顺序相反。
// 正确实现按包围盒中心从远到近绘制，近处红色应压在远处蓝色之上。
// 运行方式：ctest --test-dir build -R test_transparent_sort --output-on-failure

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/mesh_loader.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/skinned_mesh.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

ow::gfx::MeshData makeQuad(float z_offset, float half_size) {
    ow::gfx::MeshData mesh;
    const glm::vec3 normal(0.0f, 0.0f, 1.0f);
    const glm::vec2 uvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    const glm::vec3 positions[4] = {{-half_size, -half_size, z_offset},
                                    {half_size, -half_size, z_offset},
                                    {half_size, half_size, z_offset},
                                    {-half_size, half_size, z_offset}};
    for (int i = 0; i < 4; ++i) {
        ow::gfx::Vertex vertex;
        vertex.position_ = positions[i];
        vertex.normal_ = normal;
        vertex.uv_ = uvs[i];
        mesh.vertices_.push_back(vertex);
    }
    mesh.indices_ = {0, 1, 2, 0, 2, 3};
    return mesh;
}

} // namespace

int main() {
    using namespace ow;
    bool ready = false;
    try {
        gfx::Platform platform;
        gfx::Window window("OW 透明排序测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }
        ready = true;

        // A：模型原点 z=-5（远），几何局部 z=+3 → 世界 z=-2（近）
        // B：模型原点 z=-4（近），几何 z=0     → 世界 z=-4（远）
        // 按原点排序会先画 A 再画 B（错误），按包围盒中心应 B 先 A 后。
        // 再加一个共享 mesh/material 的近处 A2，让 A/A2 形成实例化批次；
        // 旧实现先画完批次再画单物体蓝，会蓝盖红。
        const auto quad_near = std::make_shared<gfx::Mesh>(
            *device, makeQuad(3.0f, 4.0f).vertices_, makeQuad(3.0f, 4.0f).indices_);
        const auto quad_far = std::make_shared<gfx::Mesh>(
            *device, makeQuad(0.0f, 4.0f).vertices_, makeQuad(0.0f, 4.0f).indices_);

        auto red = std::make_shared<gfx::Material>();
        red->shading_ = gfx::ShadingModel::Lambert;
        red->base_color_ = glm::vec3(1.0f, 0.0f, 0.0f);
        red->alpha_ = 0.5f;
        red->double_sided_ = true;

        auto blue = std::make_shared<gfx::Material>();
        blue->shading_ = gfx::ShadingModel::Lambert;
        blue->base_color_ = glm::vec3(0.0f, 0.0f, 1.0f);
        blue->alpha_ = 0.5f;
        blue->double_sided_ = true;

        scene::Scene scene;
        const auto near_entity = scene.createEntity();
        scene.getEntity(near_entity)->transform().position_ = {0.0f, 0.0f, -5.0f};
        scene.getEntity(near_entity)->add<gfx::MeshComponent>(quad_near, red, "near", "red");
        // 第二个近处红 quad 与第一个共享 mesh/material，形成透明实例化批次；
        // 远处蓝是单物体。旧实现先画完所有批次再画单物体 → 蓝会盖红。
        const auto near_entity2 = scene.createEntity();
        scene.getEntity(near_entity2)->transform().position_ = {0.3f, 0.0f, -5.0f};
        scene.getEntity(near_entity2)->add<gfx::MeshComponent>(quad_near, red, "near2", "red");
        const auto far_entity = scene.createEntity();
        scene.getEntity(far_entity)->transform().position_ = {0.0f, 0.0f, -4.0f};
        scene.getEntity(far_entity)->add<gfx::MeshComponent>(quad_far, blue, "far", "blue");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 0.0f});
        camera.setTarget({0.0f, 0.0f, -1.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setAmbient({1.0f, 1.0f, 1.0f});
        renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
        renderer.setSunDirection({0.0f, -1.0f, 0.0f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {64, 64};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {64, 64};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        device->beginFrame();
        {
            rhi::CommandList& commands = device->commandList();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_enabled_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(commands, scene, camera);
            commands.beginPass(pass);
            (void)renderer.render(commands, {64, 64}, scene, camera);
            commands.endPass();
        }
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        const std::size_t center = (32U * 64U + 32U) * 4U;
        const int red_channel = static_cast<int>(pixels[center]);
        const int blue_channel = static_cast<int>(pixels[center + 2U]);
        check(red_channel > blue_channel + 10,
              "透明按包围盒中心从远到近（近红压远蓝）");
        const gfx::RendererStats stats = renderer.lastStats();
        check(stats.draw_calls_ == 2 && stats.transparent_ == 3,
              "透明批次与单物体 draw 数（1 组 + 1 单）");
        check(device->validationErrorCount() == 0, "透明排序无 Vulkan 验证错误");
        std::printf("[INFO] 中心 R=%d B=%d\n", red_channel, blue_channel);

        // 跨类别：透明蒙皮与普通透明统一按距离排序。
        // 单骨骼 rest 姿态的蒙皮 quad，几何可控；材质/位置与普通 quad 交错。
        const auto makeSkinnedQuad = [](float z_offset, float half_size) {
            gfx::SkinnedPart part;
            const glm::vec3 normal(0.0f, 0.0f, 1.0f);
            const glm::vec2 uvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
            const glm::vec3 positions[4] = {{-half_size, -half_size, z_offset},
                                            {half_size, -half_size, z_offset},
                                            {half_size, half_size, z_offset},
                                            {-half_size, half_size, z_offset}};
            for (int index = 0; index < 4; ++index) {
                gfx::SkinnedVertex vertex;
                vertex.position_ = positions[index];
                vertex.normal_ = normal;
                vertex.uv_ = uvs[index];
                vertex.joints_ = {0, 0, 0, 0};
                vertex.weights_ = {1.0f, 0.0f, 0.0f, 0.0f};
                part.vertices_.push_back(vertex);
            }
            part.indices_ = {0, 1, 2, 0, 2, 3};
            return part;
        };
        auto skin_model = std::make_shared<gfx::SkeletalModel>();
        skin_model->skeleton_ = anim::Skeleton({anim::Bone{.name_ = "root"}});
        const auto skinned_quad = gfx::SkinnedMesh::create(*device, makeSkinnedQuad(0.0f, 4.0f));

        const auto renderCrossScene = [&](scene::Scene& scene, const gfx::Camera& camera,
                                          gfx::RendererStats* out_stats) {
            gfx::Renderer renderer(*device, OW_SHADER_DIR);
            renderer.setAmbient({1.0f, 1.0f, 1.0f});
            renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
            renderer.setSunDirection({0.0f, -1.0f, 0.0f});
            device->beginFrame();
            {
                rhi::CommandList& commands = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_depth_ = true;
                pass.clear_color_enabled_ = true;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                renderer.prepareClusterCulling(commands, scene, camera);
                commands.beginPass(pass);
                (void)renderer.render(commands, {64, 64}, scene, camera);
                commands.endPass();
            }
            device->endFrame();
            device->waitIdle();
            if (out_stats != nullptr) {
                *out_stats = renderer.lastStats();
            }
            std::vector<std::byte> cross_pixels;
            device->readTexture(*color_target, cross_pixels);
            const std::size_t center = (32U * 64U + 32U) * 4U;
            return std::to_integer<int>(cross_pixels[center]) |
                   (std::to_integer<int>(cross_pixels[center + 2U]) << 8);
        };

        // 场景 A：普通红近（世界 z=-2），蒙皮蓝远（世界 z=-4）→ 近处红压蓝
        {
            scene::Scene cross_scene;
            const auto near_entity = cross_scene.createEntity();
            cross_scene.getEntity(near_entity)->transform().position_ = {0.0f, 0.0f, -5.0f};
            cross_scene.getEntity(near_entity)
                ->add<gfx::MeshComponent>(quad_near, red, "near", "red");
            const auto skin_entity = cross_scene.createEntity();
            cross_scene.getEntity(skin_entity)->transform().position_ = {0.0f, 0.0f, -4.0f};
            gfx::SkinnedMeshComponent skin_component;
            skin_component.mesh_ = skinned_quad;
            skin_component.model_ = skin_model;
            skin_component.material_ = blue;
            cross_scene.getEntity(skin_entity)
                ->add<gfx::SkinnedMeshComponent>(std::move(skin_component));
            gfx::RendererStats cross_stats{};
            const int packed = renderCrossScene(cross_scene, camera, &cross_stats);
            const int cross_red = packed & 0xFF;
            const int cross_blue = packed >> 8;
            std::printf("[INFO] 跨类别 A: R=%d B=%d\n", cross_red, cross_blue);
            check(cross_red > cross_blue + 10,
                  "蒙皮远/普通近：普通透明压在蒙皮之上");
            check(cross_stats.draw_calls_ == 2 && cross_stats.transparent_ == 2,
                  "跨类别 A draw 数（普通 1 + 蒙皮 1）");
        }

        // 场景 B：蒙皮红近（世界 z=-2），普通蓝远（世界 z=-4）→ 近处红压蓝
        {
            scene::Scene cross_scene;
            const auto skin_entity = cross_scene.createEntity();
            cross_scene.getEntity(skin_entity)->transform().position_ = {0.0f, 0.0f, -2.0f};
            gfx::SkinnedMeshComponent skin_component;
            skin_component.mesh_ = skinned_quad;
            skin_component.model_ = skin_model;
            skin_component.material_ = red;
            cross_scene.getEntity(skin_entity)
                ->add<gfx::SkinnedMeshComponent>(std::move(skin_component));
            const auto far_entity = cross_scene.createEntity();
            cross_scene.getEntity(far_entity)->transform().position_ = {0.0f, 0.0f, -4.0f};
            cross_scene.getEntity(far_entity)
                ->add<gfx::MeshComponent>(quad_far, blue, "far", "blue");
            gfx::RendererStats cross_stats{};
            const int packed = renderCrossScene(cross_scene, camera, &cross_stats);
            const int cross_red = packed & 0xFF;
            const int cross_blue = packed >> 8;
            std::printf("[INFO] 跨类别 B: R=%d B=%d\n", cross_red, cross_blue);
            check(cross_red > cross_blue + 10,
                  "普通远/蒙皮近：蒙皮压在普通透明之上");
            check(cross_stats.draw_calls_ == 2 && cross_stats.transparent_ == 2,
                  "跨类别 B draw 数（蒙皮 1 + 普通 1）");
        }

        if (g_failures == 0) {
            std::printf("[OK] 透明排序测试通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        if (!ready) {
            std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
            return 0;
        }
        std::printf("[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
