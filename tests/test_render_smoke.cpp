// 自动化渲染冒烟测试：离屏渲染 → 读回像素 → 断言画面内容。
// 覆盖：窗口/设备创建、离屏 pass、Renderer 绘制、深度附件、读回路径。
// 无显示环境（无 WAYLAND_DISPLAY/DISPLAY）时跳过并返回成功。
// 运行方式：ctest --test-dir build -R test_render_smoke --output-on-failure

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/image_decode.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/anim/animator.hpp>
#include <ow/asset/asset_manager.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过渲染冒烟测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW 渲染冒烟", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,  // 离屏目标为单采样，关闭 MSAA 才能用同一批管线
        });
        device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f});

        ow::gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        const auto cube = ow::gfx::Mesh::createCube(*device);
        const auto material = std::make_shared<ow::gfx::Material>();
        material->base_color_ = glm::vec3(0.8f, 0.05f, 0.05f);
        material->specular_ = 0.2f;
        material->shininess_ = 8.0f;

        ow::scene::Scene scene;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->add<ow::gfx::MeshComponent>(cube, material, "cube", "red");

        ow::gfx::Renderer renderer(*device, OW_SHADER_DIR,
                                   ow::rhi::RenderTargetFormat::Bgra8Srgb);
        renderer.setSunDirection(glm::vec3(0.0f, 0.0f, 1.0f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.6f);
        renderer.setAmbient({0.3f, 0.3f, 0.3f});

        ow::rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);

        ow::rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        device->beginFrame();
        ow::rhi::RenderTarget* color_targets[] = {color_target.get()};
        ow::rhi::RenderPassDesc pass{};
        pass.color_targets_ = color_targets;
        pass.depth_target_ = depth_target.get();
        pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->commandList().beginPass(pass);
        const ow::gfx::RendererStats stats =
            renderer.render(device->commandList(), {256, 256}, scene, camera);
        device->commandList().endPass();
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        check(pixels.size() == 256 * 256 * 4, "读回像素尺寸正确");

        const auto pixel = [&](int x, int y) {
            const std::size_t index =
                (static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(x)) * 4;
            return std::array<int, 4>{static_cast<int>(pixels[index]),
                                      static_cast<int>(pixels[index + 1]),
                                      static_cast<int>(pixels[index + 2]),
                                      static_cast<int>(pixels[index + 3])};
        };

        // 中心应为红色立方体（太阳光从相机方向照正面）
        const auto center = pixel(128, 128);
        check(center[0] > 150, "中心像素红色通道高");
        check(center[0] > center[1] + 60, "中心红色明显高于绿色");
        check(center[0] > center[2] + 60, "中心红色明显高于蓝色");

        // 角落应为背景清屏色（深蓝灰）
        const auto corner = pixel(4, 4);
        check(corner[0] < 120, "角落背景红色通道低");
        check(corner[2] >= corner[0], "角落背景偏蓝");

        // 中心与角落必须不同（证明物体确实被绘制）
        check(center != corner, "中心与背景像素不同");

        // 至少一次绘制调用
        check(stats.draw_calls_ >= 1, "渲染器产生绘制调用");

        std::printf("[OK] render_smoke：中心像素 R=%d G=%d B=%d，背景 R=%d G=%d B=%d，"
                    "draw calls=%u\n",
                    center[0], center[1], center[2], corner[0], corner[1], corner[2],
                    stats.draw_calls_);

        // 不透明实例化：同网格多实例 ON/OFF 应像素一致（不透明顺序无关），draw call 更少
        {
            ow::scene::Scene instanced_scene;
            for (int i = 0; i < 6; ++i) {
                const auto handle = instanced_scene.createEntity();
                ow::scene::Entity* entity = instanced_scene.getEntity(handle);
                entity->transform().position_ =
                    glm::vec3(static_cast<float>(i % 3) * 0.7f - 0.7f,
                              static_cast<float>(i / 3) * 0.7f - 0.35f, 0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, material, "cube", "red");
            }
            const auto render_instanced =
                [&](bool instancing) -> std::pair<std::vector<std::byte>, ow::gfx::RendererStats> {
                renderer.setInstancingEnabled(instancing);
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), instanced_scene, camera);
                device->commandList().beginPass(pass);
                const ow::gfx::RendererStats render_stats =
                    renderer.render(device->commandList(), {256, 256}, instanced_scene, camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> image;
                device->readTexture(*color_target, image);
                return {std::move(image), render_stats};
            };
            const auto [instanced_image, instanced_stats] = render_instanced(true);
            const auto [per_object_image, per_object_stats] = render_instanced(false);
            renderer.setInstancingEnabled(true);  // 恢复默认
            check(instanced_stats.draw_calls_ < per_object_stats.draw_calls_,
                  "不透明多实例走实例化（draw call 更少）");
            int max_diff = 0;
            for (std::size_t i = 0; i + 3 < instanced_image.size(); i += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    max_diff = std::max(max_diff,
                                        std::abs(static_cast<int>(instanced_image[i + channel]) -
                                                 static_cast<int>(per_object_image[i + channel])));
                }
            }
            check(max_diff == 0, "不透明实例化与逐物体路径像素完全一致");
            std::printf("[OK] render_smoke 不透明实例化：draw calls %u -> %u，最大像素差 %d\n",
                        per_object_stats.draw_calls_, instanced_stats.draw_calls_, max_diff);
        }

        // 大规模实例化压力：10000 个立方体应合并为极少 draw call，记录帧时间
        {
            ow::scene::Scene stress_scene;
            constexpr int kStressCount = 10000;
            for (int i = 0; i < kStressCount; ++i) {
                const auto handle = stress_scene.createEntity();
                ow::scene::Entity* entity = stress_scene.getEntity(handle);
                entity->transform().position_ =
                    glm::vec3(static_cast<float>(i % 64) * 0.25f - 8.0f,
                              static_cast<float>(i / 64) * 0.25f - 4.0f, 0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, material, "cube", "red");
            }
            ow::gfx::Camera stress_camera;
            stress_camera.setPerspective(50.0f, 0.1f, 100.0f);
            stress_camera.setAspectRatio(1.0f);
            stress_camera.setPosition({0.0f, 0.0f, 18.0f});
            stress_camera.setTarget({0.0f, 0.0f, 0.0f});

            double total_frame_ms = 0.0;
            ow::gfx::RendererStats stress_stats{};
            constexpr int kStressFrames = 3;
            for (int frame = 0; frame < kStressFrames; ++frame) {
                const auto frame_start = std::chrono::steady_clock::now();
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), stress_scene, stress_camera);
                device->commandList().beginPass(pass);
                stress_stats =
                    renderer.render(device->commandList(), {256, 256}, stress_scene,
                                    stress_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                total_frame_ms += std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - frame_start)
                                      .count();
            }
            device->readTexture(*color_target, pixels);
            int non_background = 0;
            for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
                if (static_cast<int>(pixels[i]) > 30 || static_cast<int>(pixels[i + 1]) > 30 ||
                    static_cast<int>(pixels[i + 2]) > 30) {
                    ++non_background;
                }
            }
            check(non_background > 1000, "2048 实例场景渲染有内容");
            check(stress_stats.draw_calls_ <= 2, "2048 个同网格实例合并为极少 draw call");
            std::printf("[OK] render_smoke 大规模实例化：%d 实例 draw calls=%u，"
                        "平均帧 %.1f ms\n",
                        kStressCount, stress_stats.draw_calls_, total_frame_ms / kStressFrames);
        }

        // 非均匀缩放实例：带旋转的非均匀缩放下，实例化路径法线必须用逆转置矩阵，
        // 与逐物体路径像素完全一致（mat3(model) 近似会因法线方向错误导致光照差异）
        {
            // 高光材质 + 斜射光：法线方向错误会明显移动镜面高光
            const auto nonuniform_material = std::make_shared<ow::gfx::Material>();
            nonuniform_material->base_color_ = glm::vec3(0.85f, 0.85f, 0.85f);
            nonuniform_material->specular_ = 0.9f;
            nonuniform_material->shininess_ = 64.0f;
            const glm::vec3 saved_sun_direction = renderer.sunDirection();
            renderer.setSunDirection(glm::normalize(glm::vec3(0.45f, 0.35f, 0.8f)));
            ow::scene::Scene nonuniform_scene;
            for (int i = 0; i < 4; ++i) {
                const auto handle = nonuniform_scene.createEntity();
                ow::scene::Entity* entity = nonuniform_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(
                    static_cast<float>(i % 2) * 1.4f - 0.7f,
                    static_cast<float>(i / 2) * 1.2f - 0.6f, 0.0f);
                entity->transform().rotation_ =
                    glm::angleAxis(0.35f + static_cast<float>(i) * 0.25f,
                                   glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f)));
                entity->transform().scale_ = glm::vec3(2.2f, 0.4f, 1.1f);
                entity->add<ow::gfx::MeshComponent>(cube, nonuniform_material, "cube", "red");
            }
            const auto render_nonuniform =
                [&](bool instancing) -> std::pair<std::vector<std::byte>, ow::gfx::RendererStats> {
                renderer.setInstancingEnabled(instancing);
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), nonuniform_scene, camera);
                device->commandList().beginPass(pass);
                const ow::gfx::RendererStats render_stats =
                    renderer.render(device->commandList(), {256, 256}, nonuniform_scene, camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> image;
                device->readTexture(*color_target, image);
                return {std::move(image), render_stats};
            };
            const auto [instanced_image, instanced_stats] = render_nonuniform(true);
            const auto [per_object_image, per_object_stats] = render_nonuniform(false);
            renderer.setInstancingEnabled(true);
            renderer.setSunDirection(saved_sun_direction);
            int max_diff = 0;
            for (std::size_t i = 0; i + 3 < instanced_image.size(); i += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    max_diff = std::max(max_diff,
                                        std::abs(static_cast<int>(instanced_image[i + channel]) -
                                                 static_cast<int>(per_object_image[i + channel])));
                }
            }
            check(instanced_stats.draw_calls_ < per_object_stats.draw_calls_,
                  "非均匀缩放场景实例化生效（draw call 更少）");
            check(max_diff == 0, "非均匀缩放实例与逐物体路径像素完全一致（法线逆转置）");
            std::printf("[OK] render_smoke 非均匀缩放实例：draw calls %u -> %u，最大像素差 %d\n",
                        per_object_stats.draw_calls_, instanced_stats.draw_calls_, max_diff);
        }

        // LOD dither 过渡：过渡带内近/远两级各画一次（draw calls 2），
        // 画面与纯近级不同（证明远级参与混合）；非过渡带只画一级（draw calls 1）
        {
            const auto lod_sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.6f, 16, 12);
            const auto build_lod_scene = [&](ow::scene::Scene& lod_scene, bool with_lod_chain) {
                const auto handle = lod_scene.createEntity();
                ow::scene::Entity* entity = lod_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                auto& mesh =
                    entity->add<ow::gfx::MeshComponent>(cube, material, "cube", "red");
                if (with_lod_chain) {
                    mesh.lod_meshes_ = {cube, lod_sphere_mesh};
                    mesh.lod_max_distances_ = {2.0f, 100.0f};
                }
            };
            ow::scene::Scene lod_scene;
            ow::scene::Scene plain_cube_scene;
            build_lod_scene(lod_scene, true);
            build_lod_scene(plain_cube_scene, false);

            const auto render_lod = [&](ow::scene::Scene& target_scene, float camera_z) {
                ow::gfx::Camera lod_camera;
                lod_camera.setPerspective(45.0f, 0.1f, 100.0f);
                lod_camera.setAspectRatio(1.0f);
                lod_camera.setPosition({0.0f, 0.0f, camera_z});
                lod_camera.setTarget({0.0f, 0.0f, 0.0f});
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), target_scene, lod_camera);
                device->commandList().beginPass(pass);
                const ow::gfx::RendererStats lod_stats =
                    renderer.render(device->commandList(), {256, 256}, target_scene, lod_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> image;
                device->readTexture(*color_target, image);
                return std::pair<std::vector<std::byte>, ow::gfx::RendererStats>{
                    std::move(image), lod_stats};
            };

            // 过渡带（距离 1.9，带 [1.7, 2.0]，fade≈0.67）：两级各一次
            const auto [transition_image, transition_stats] = render_lod(lod_scene, 1.9f);
            // 非过渡带（距离 0.5）：只有近级一次
            const auto [near_image, near_stats] = render_lod(lod_scene, 0.5f);
            // 纯近级对照（同距离 1.9，无 LOD 链）
            const auto [plain_image, plain_stats] = render_lod(plain_cube_scene, 1.9f);

            check(transition_stats.draw_calls_ == 2, "LOD 过渡带绘制近/远两级（2 draw calls）");
            check(near_stats.draw_calls_ == 1, "LOD 非过渡带只绘制一级（1 draw call）");
            check(plain_stats.draw_calls_ == 1, "无 LOD 链只绘制一次");
            int mixed_diff = 0;
            int non_background = 0;
            for (std::size_t i = 0; i + 3 < transition_image.size(); i += 4) {
                const int diff = std::abs(static_cast<int>(transition_image[i]) -
                                          static_cast<int>(plain_image[i]));
                mixed_diff = std::max(mixed_diff, diff);
                if (static_cast<int>(transition_image[i]) > 30) {
                    ++non_background;
                }
            }
            check(non_background > 500, "LOD 过渡带画面可见");
            check(mixed_diff > 10, "LOD 过渡带与纯近级画面不同（远级参与 dither 混合）");
            std::printf("[OK] render_smoke LOD 过渡：draw calls 过渡=%u 非过渡=%u，"
                        "与纯近级最大差 %d\n",
                        transition_stats.draw_calls_, near_stats.draw_calls_, mixed_diff);
        }

        // IBL 反射探针：红/蓝探针附近的 PBR 物体应反射对应环境色（最近探针选择）
        {
            const auto make_solid_equirect = [&](glm::u8vec4 color) {
                std::vector<std::byte> pixels(4 * 2 * 4);
                for (std::size_t i = 0; i < pixels.size(); i += 4) {
                    pixels[i + 0] = static_cast<std::byte>(color.r);
                    pixels[i + 1] = static_cast<std::byte>(color.g);
                    pixels[i + 2] = static_cast<std::byte>(color.b);
                    pixels[i + 3] = std::byte{255};
                }
                return ow::gfx::Texture::create(*device,
                                                std::span<const std::byte>(pixels.data(),
                                                                           pixels.size()),
                                                4, 2);
            };
            const auto red_environment = make_solid_equirect(glm::u8vec4(255, 20, 20, 255));
            const auto blue_environment = make_solid_equirect(glm::u8vec4(20, 20, 255, 255));

            const auto make_probe_material = [&]() {
                const auto probe_material = std::make_shared<ow::gfx::Material>();
                probe_material->shading_ = ow::gfx::ShadingModel::Pbr;
                probe_material->base_color_ = glm::vec3(0.5f);
                probe_material->metallic_ = 0.0f;
                probe_material->roughness_ = 0.1f;
                probe_material->reflectivity_ = 1.0f;
                return probe_material;
            };
            ow::scene::Scene probe_scene;
            {
                const auto handle = probe_scene.createEntity();
                ow::scene::Entity* entity = probe_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(-2.0f, 0.0f, 0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, make_probe_material(), "cube", "red");
            }
            {
                const auto handle = probe_scene.createEntity();
                ow::scene::Entity* entity = probe_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(2.0f, 0.0f, 0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, make_probe_material(), "cube", "red");
            }
            renderer.addEnvironmentProbe({.position_ = {-2.0f, 0.0f, 0.0f},
                                          .radius_ = 5.0f,
                                          .radiance_ = red_environment,
                                          .irradiance_ = red_environment});
            renderer.addEnvironmentProbe({.position_ = {2.0f, 0.0f, 0.0f},
                                          .radius_ = 5.0f,
                                          .radiance_ = blue_environment,
                                          .irradiance_ = blue_environment});
            ow::gfx::Camera probe_camera;
            probe_camera.setPerspective(45.0f, 0.1f, 100.0f);
            probe_camera.setAspectRatio(1.0f);
            probe_camera.setPosition({0.0f, 0.0f, 6.0f});
            probe_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), probe_scene, probe_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, probe_scene, probe_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);

            // 左右物体区域的颜色统计：物体 (±2,0,0) 投影到屏幕 x≈25/231
            long long left_red = 0;
            long long left_blue = 0;
            long long right_red = 0;
            long long right_blue = 0;
            for (int y = 90; y < 166; ++y) {
                for (int x = 8; x < 44; ++x) {
                    const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                    left_red += static_cast<int>(pixels[index]);
                    left_blue += static_cast<int>(pixels[index + 2]);
                }
                for (int x = 212; x < 248; ++x) {
                    const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                    right_red += static_cast<int>(pixels[index]);
                    right_blue += static_cast<int>(pixels[index + 2]);
                }
            }
            renderer.clearEnvironmentProbes();
            check(left_red > left_blue + 20000, "左物体反射红色探针环境");
            check(right_blue > right_red + 20000, "右物体反射蓝色探针环境");
            std::printf("[OK] render_smoke IBL 探针：左 R=%lld B=%lld，右 R=%lld B=%lld\n",
                        left_red, left_blue, right_red, right_blue);
        }

        // Toon 几何描边：inverted-hull 外壳在轮廓处比本体内部暗
        {
            const auto toon_material = std::make_shared<ow::gfx::Material>();
            toon_material->shading_ = ow::gfx::ShadingModel::Toon;
            toon_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);
            // 描边宽度是屏幕高度比例：256px 分辨率下 0.012 约 3px，保证可采样
            toon_material->outline_width_ = 0.012f;
            ow::scene::Scene toon_scene;
            {
                const auto handle = toon_scene.createEntity();
                ow::scene::Entity* entity = toon_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, toon_material, "cube", "red");
            }
            ow::gfx::Camera toon_camera;
            toon_camera.setPerspective(45.0f, 0.1f, 100.0f);
            toon_camera.setAspectRatio(1.0f);
            toon_camera.setPosition({0.0f, 0.0f, 4.0f});
            toon_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), toon_scene, toon_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, toon_scene, toon_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto toon_pixel = [&](int x, int y) {
                const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                return static_cast<int>(pixels[index]);
            };
            // 中心行从左扫描：第一个明显亮于背景的像素 = 本体左边界
            const int center_row = 128;
            int body_left = -1;
            for (int x = 0; x < 256; ++x) {
                if (toon_pixel(x, center_row) > 120) {
                    body_left = x;
                    break;
                }
            }
            check(body_left > 0, "Toon 物体可见");
            check(toon_pixel(128, center_row) > 150, "Toon 本体内部为亮色");
            // 本体左边界外侧应有描边（0.02 线性 ≈ sRGB 39，比背景 63 更暗）
            int dark_outline = 0;
            for (int x = std::max(0, body_left - 3); x < body_left; ++x) {
                if (toon_pixel(x, center_row) < 55) {
                    ++dark_outline;
                }
            }
            check(dark_outline > 0, "Toon 轮廓描边比本体内部暗");
            std::printf("[OK] render_smoke Toon 描边：本体左边界=%d，外侧暗像素=%d\n",
                        body_left, dark_outline);
        }

        // 多实例 Toon 描边：4 个同网格/材质的实例走实例化描边（1 draw），
        // 每个轮廓都有暗边
        {
            const auto instanced_toon_material = std::make_shared<ow::gfx::Material>();
            instanced_toon_material->shading_ = ow::gfx::ShadingModel::Toon;
            instanced_toon_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);
            // 描边宽度是屏幕高度比例：256px 分辨率下 0.012 约 3px，保证可采样
            instanced_toon_material->outline_width_ = 0.012f;
            ow::scene::Scene instanced_toon_scene;
            for (int i = 0; i < 4; ++i) {
                const auto handle = instanced_toon_scene.createEntity();
                ow::scene::Entity* entity = instanced_toon_scene.getEntity(handle);
                entity->transform().position_ =
                    glm::vec3((static_cast<float>(i) - 1.5f) * 1.6f, 0.0f, 0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, instanced_toon_material, "cube",
                                                    "red");
            }
            ow::gfx::Camera instanced_toon_camera;
            instanced_toon_camera.setPerspective(45.0f, 0.1f, 100.0f);
            instanced_toon_camera.setAspectRatio(1.0f);
            instanced_toon_camera.setPosition({0.0f, 0.0f, 8.0f});
            instanced_toon_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), instanced_toon_scene, instanced_toon_camera);
            device->commandList().beginPass(pass);
            const ow::gfx::RendererStats instanced_toon_stats = renderer.render(
                device->commandList(), {256, 256}, instanced_toon_scene, instanced_toon_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto outline_pixel = [&](int x, int y) {
                const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                return static_cast<int>(pixels[index]);
            };
            int body_starts[4] = {};
            int bodies = 0;
            bool in_body = false;
            for (int x = 0; x < 256 && bodies < 4; ++x) {
                const bool bright = outline_pixel(x, 128) > 120;
                if (bright && !in_body) {
                    body_starts[bodies++] = x;
                }
                in_body = bright;
            }

            check(bodies == 4, "4 个 Toon 实例可见");
            int outlined = 0;
            for (int i = 0; i < bodies; ++i) {
                for (int x = std::max(0, body_starts[i] - 4); x < body_starts[i]; ++x) {
                    if (outline_pixel(x, 128) < 55) {
                        ++outlined;
                        break;
                    }
                }
            }
            check(outlined == bodies, "每个实例化 Toon 轮廓都有描边");
            check(instanced_toon_stats.draw_calls_ == 2,
                  "实例化 Toon 描边+本体共 2 draw calls");
            std::printf("[OK] render_smoke 多实例 Toon 描边：%d 个轮廓，draw calls=%u\n",
                        outlined, instanced_toon_stats.draw_calls_);
        }

        // 蒙皮 Toon 描边：蒙皮顶点沿逆转置法线挤出，轮廓暗于内部
        {
            const auto outline_model = std::make_shared<ow::gfx::SkeletalModel>(
                ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx"));
            const auto outline_skinned_mesh =
                ow::gfx::SkinnedMesh::create(*device, outline_model->parts_.front());
            const auto outline_animator = std::make_shared<ow::anim::Animator>();
            outline_animator->setBoneCount(outline_model->skeleton_.boneCount());
            outline_animator->play(&outline_model->clips_.front(), 0.0f);
            outline_animator->update(0.4f);
            const auto skinned_toon_material = std::make_shared<ow::gfx::Material>();
            skinned_toon_material->shading_ = ow::gfx::ShadingModel::Toon;
            skinned_toon_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);
            ow::scene::Scene skinned_toon_scene;
            {
                const auto handle = skinned_toon_scene.createEntity();
                ow::scene::Entity* entity = skinned_toon_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = outline_skinned_mesh;
                component.model_ = outline_model;
                component.animator_ = outline_animator;
                component.material_ = skinned_toon_material;
            }
            ow::gfx::Camera skinned_toon_camera;
            skinned_toon_camera.setPerspective(45.0f, 0.1f, 100.0f);
            skinned_toon_camera.setAspectRatio(1.0f);
            skinned_toon_camera.setPosition({0.0f, 1.5f, 4.0f});
            skinned_toon_camera.setTarget({0.0f, 1.2f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), skinned_toon_scene, skinned_toon_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, skinned_toon_scene,
                                  skinned_toon_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto skinned_outline_pixel = [&](int x, int y) {
                const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                return static_cast<int>(pixels[index]);
            };
            int body_left = -1;
            for (int x = 0; x < 256; ++x) {
                if (skinned_outline_pixel(x, 128) > 120) {
                    body_left = x;
                    break;
                }
            }
            check(body_left > 4, "蒙皮 Toon 物体可见");
            check(skinned_outline_pixel(body_left + 3, 128) > 120, "蒙皮本体内部为亮色");
            int dark_outline = 0;
            for (int x = std::max(0, body_left - 3); x < body_left; ++x) {
                if (skinned_outline_pixel(x, 128) < 55) {
                    ++dark_outline;
                }
            }
            check(dark_outline > 0, "蒙皮 Toon 轮廓描边比内部暗");
            std::printf("[OK] render_smoke 蒙皮 Toon 描边：本体左边界=%d，外侧暗像素=%d\n",
                        body_left, dark_outline);
        }

        // 透明 Toon 描边：外壳先画（不透明黑），透明本体后混合，轮廓暗于内部
        {
            const auto transparent_toon_material = std::make_shared<ow::gfx::Material>();
            transparent_toon_material->shading_ = ow::gfx::ShadingModel::Toon;
            transparent_toon_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);
            transparent_toon_material->alpha_ = 0.5f;
            ow::scene::Scene transparent_toon_scene;
            {
                const auto handle = transparent_toon_scene.createEntity();
                ow::scene::Entity* entity = transparent_toon_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, transparent_toon_material, "cube",
                                                    "red");
            }
            ow::gfx::Camera transparent_toon_camera;
            transparent_toon_camera.setPerspective(45.0f, 0.1f, 100.0f);
            transparent_toon_camera.setAspectRatio(1.0f);
            transparent_toon_camera.setPosition({0.0f, 0.0f, 4.0f});
            transparent_toon_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), transparent_toon_scene, transparent_toon_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, transparent_toon_scene,
                                  transparent_toon_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto transparent_outline_pixel = [&](int x, int y) {
                const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                return static_cast<int>(pixels[index]);
            };
            int body_left = -1;
            for (int x = 0; x < 256; ++x) {
                if (transparent_outline_pixel(x, 128) > 120) {
                    body_left = x;
                    break;
                }
            }
            check(body_left > 4, "透明 Toon 物体可见");
            check(transparent_outline_pixel(body_left + 3, 128) > 120,
                  "透明 Toon 本体内部为亮色");
            int dark_outline = 0;
            for (int x = std::max(0, body_left - 3); x < body_left; ++x) {
                if (transparent_outline_pixel(x, 128) < 55) {
                    ++dark_outline;
                }
            }
            check(dark_outline > 0, "透明 Toon 轮廓描边比内部暗");
            std::printf("[OK] render_smoke 透明 Toon 描边：本体左边界=%d，外侧暗像素=%d\n",
                        body_left, dark_outline);
        }

        // 探针 cubemap 捕获：场景渲染到 6 面 → equirect → 最近探针反射采样
        {
            // 捕获场景：大红色立方体包住相机（双面材质看内壁），6 面全红
            ow::scene::Scene capture_scene;
            {
                const auto capture_material = std::make_shared<ow::gfx::Material>();
                capture_material->base_color_ = glm::vec3(0.9f, 0.05f, 0.05f);
                capture_material->double_sided_ = true;
                const auto handle = capture_scene.createEntity();
                ow::scene::Entity* entity = capture_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->transform().scale_ = glm::vec3(200.0f);
                entity->add<ow::gfx::MeshComponent>(cube, capture_material, "cube", "red");
            }
            // 专用捕获目标（128x128 单面）
            ow::rhi::RenderTargetDesc face_color_desc{};
            face_color_desc.size_ = {128, 128};
            face_color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
            const auto face_color = device->createRenderTarget(face_color_desc);
            ow::rhi::RenderTargetDesc face_depth_desc{};
            face_depth_desc.size_ = {128, 128};
            face_depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
            const auto face_depth = device->createRenderTarget(face_depth_desc);

            const auto probe_texture = renderer.captureEnvironmentProbe(
                capture_scene, glm::vec3(0.0f), *face_color, *face_depth, 128);
            check(probe_texture != nullptr, "探针捕捉生成 equirect 纹理");

            // 反射场景：PBR 物体使用捕获的探针环境
            const auto capture_probe_material = std::make_shared<ow::gfx::Material>();
            capture_probe_material->shading_ = ow::gfx::ShadingModel::Pbr;
            capture_probe_material->base_color_ = glm::vec3(0.5f);
            capture_probe_material->metallic_ = 0.0f;
            capture_probe_material->roughness_ = 0.1f;
            capture_probe_material->reflectivity_ = 1.0f;
            ow::scene::Scene capture_reflection_scene;
            {
                const auto handle = capture_reflection_scene.createEntity();
                ow::scene::Entity* entity = capture_reflection_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, capture_probe_material, "cube",
                                                    "red");
            }
            renderer.addEnvironmentProbe({.position_ = {0.0f, 0.0f, 0.0f},
                                          .radius_ = 5.0f,
                                          .radiance_ = probe_texture,
                                          .irradiance_ = probe_texture,
                                          .cube_ = true});
            ow::gfx::Camera capture_camera;
            capture_camera.setPerspective(45.0f, 0.1f, 100.0f);
            capture_camera.setAspectRatio(1.0f);
            capture_camera.setPosition({0.0f, 0.0f, 4.0f});
            capture_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), capture_reflection_scene, capture_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, capture_reflection_scene,
                                  capture_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            long long reflection_red = 0;
            long long reflection_blue = 0;
            for (int y = 100; y < 156; ++y) {
                for (int x = 100; x < 156; ++x) {
                    const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                    reflection_red += static_cast<int>(pixels[index]);
                    reflection_blue += static_cast<int>(pixels[index + 2]);
                }
            }
            renderer.clearEnvironmentProbes();
            check(reflection_red > reflection_blue + 20000,
                  "捕获的红色环境经最近探针反射采样");
            std::printf("[OK] render_smoke 探针捕获：反射 R=%lld B=%lld\n", reflection_red,
                        reflection_blue);
        }

        // 探针方向编码：6 面各放一个不同颜色的立方体，验证 cubemap→equirect 映射
        {
            ow::scene::Scene directional_scene;
            const auto add_directional_cube = [&](glm::vec3 position, glm::vec3 color) {
                const auto mat = std::make_shared<ow::gfx::Material>();
                mat->base_color_ = color;
                const auto handle = directional_scene.createEntity();
                ow::scene::Entity* entity = directional_scene.getEntity(handle);
                entity->transform().position_ = position;
                entity->transform().scale_ = glm::vec3(2.0f);
                entity->add<ow::gfx::MeshComponent>(cube, mat, "cube", "x");
            };
            add_directional_cube({5.0f, 0.0f, 0.0f}, {0.9f, 0.05f, 0.05f});   // +X 红
            add_directional_cube({-5.0f, 0.0f, 0.0f}, {0.05f, 0.9f, 0.05f});  // -X 绿
            add_directional_cube({0.0f, 5.0f, 0.0f}, {0.05f, 0.05f, 0.9f});   // +Y 蓝
            add_directional_cube({0.0f, -5.0f, 0.0f}, {0.9f, 0.9f, 0.05f});   // -Y 黄
            add_directional_cube({0.0f, 0.0f, 5.0f}, {0.05f, 0.9f, 0.9f});    // +Z 青
            add_directional_cube({0.0f, 0.0f, -5.0f}, {0.9f, 0.05f, 0.9f});   // -Z 品红

            ow::rhi::RenderTargetDesc dir_color_desc{};
            dir_color_desc.size_ = {128, 128};
            dir_color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
            const auto dir_color = device->createRenderTarget(dir_color_desc);
            ow::rhi::RenderTargetDesc dir_depth_desc{};
            dir_depth_desc.size_ = {128, 128};
            dir_depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
            const auto dir_depth = device->createRenderTarget(dir_depth_desc);
            const auto directional_probe = renderer.captureEnvironmentProbe(
                directional_scene, glm::vec3(0.0f), *dir_color, *dir_depth, 128);
            // GPU 6 面渲染：读回 cube 六层，层中心应对应各自方向的彩色立方体
            std::vector<std::byte> cube_pixels;
            device->readTexture(directional_probe->rhiTexture(), cube_pixels);
            constexpr std::uint32_t kFaceSize = 128;
            constexpr std::size_t kLayerBytes =
                static_cast<std::size_t>(kFaceSize) * kFaceSize * 4;
            const auto face_center = [&](std::uint32_t face) {
                const std::size_t offset = face * kLayerBytes +
                                           (static_cast<std::size_t>(kFaceSize / 2) *
                                                kFaceSize +
                                            kFaceSize / 2) *
                                               4;
                return std::array<int, 3>{static_cast<int>(cube_pixels[offset]),
                                          static_cast<int>(cube_pixels[offset + 1]),
                                          static_cast<int>(cube_pixels[offset + 2])};
            };
            // 层顺序：+X,-X,+Y,-Y,+Z,-Z；颜色：红/绿/蓝/黄/青/品红
            const auto f0 = face_center(0);
            const auto f1 = face_center(1);
            const auto f2 = face_center(2);
            const auto f3 = face_center(3);
            const auto f4 = face_center(4);
            const auto f5 = face_center(5);
            check(f0[0] > f0[1] + 30 && f0[0] > f0[2] + 30, "cube +X 面中心为红色");
            check(f1[1] > f1[0] + 30 && f1[1] > f1[2] + 30, "cube -X 面中心为绿色");
            check(f2[2] > f2[0] + 30 && f2[2] > f2[1] + 30, "cube +Y 面中心为蓝色");
            check(f3[0] > f3[2] + 30 && f3[1] > f3[2] + 30, "cube -Y 面中心为黄色");
            check(f4[1] > f4[0] + 30 && f4[2] > f4[0] + 30, "cube +Z 面中心为青色");
            check(f5[0] > f5[1] + 30 && f5[2] > f5[1] + 30, "cube -Z 面中心为品红");
            std::printf("[OK] render_smoke 探针方向编码（GPU cube）：+X(%d,%d,%d) "
                        "-X(%d,%d,%d) +Y(%d,%d,%d) -Y(%d,%d,%d) +Z(%d,%d,%d) -Z(%d,%d,%d)\n",
                        f0[0], f0[1], f0[2], f1[0], f1[1], f1[2], f2[0], f2[1], f2[2],
                        f3[0], f3[1], f3[2], f4[0], f4[1], f4[2], f5[0], f5[1], f5[2]);
            // 探针粗糙度预过滤：同一棋盘细节环境探针下，光滑球（roughness 0.05）
            // 反射清晰棋盘（像素方差大）、粗糙球（roughness 0.95）按高 mip 模糊（方差小）
            {
                // 棋盘细节纹理（8x8 黑白格）
                std::vector<std::byte> checker_texels(8 * 8 * 4);
                for (int y = 0; y < 8; ++y) {
                    for (int x = 0; x < 8; ++x) {
                        const std::size_t offset = (static_cast<std::size_t>(y) * 8 + x) * 4;
                        const std::uint8_t value = ((x + y) % 2 == 0) ? 255 : 0;
                        checker_texels[offset + 0] = static_cast<std::byte>(value);
                        checker_texels[offset + 1] = static_cast<std::byte>(value);
                        checker_texels[offset + 2] = static_cast<std::byte>(value);
                        checker_texels[offset + 3] = std::byte{255};
                    }
                }
                const auto checker_texture = ow::gfx::Texture::create(
                    *device,
                    std::span<const std::byte>(checker_texels.data(), checker_texels.size()), 8,
                    8);
                ow::scene::Scene detail_scene;
                const auto detail_material = std::make_shared<ow::gfx::Material>();
                detail_material->albedo_ = checker_texture;
                detail_material->base_color_ = glm::vec3(1.0f);
                detail_material->double_sided_ = true;
                {
                    const auto handle = detail_scene.createEntity();
                    ow::scene::Entity* entity = detail_scene.getEntity(handle);
                    entity->transform().scale_ = glm::vec3(200.0f);
                    entity->add<ow::gfx::MeshComponent>(cube, detail_material, "cube", "red");
                }
                ow::rhi::RenderTargetDesc detail_color_desc{};
                detail_color_desc.size_ = {128, 128};
                detail_color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
                const auto detail_color = device->createRenderTarget(detail_color_desc);
                ow::rhi::RenderTargetDesc detail_depth_desc{};
                detail_depth_desc.size_ = {128, 128};
                detail_depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
                const auto detail_depth = device->createRenderTarget(detail_depth_desc);
                const auto detail_probe = renderer.captureEnvironmentProbe(
                    detail_scene, glm::vec3(0.0f), *detail_color, *detail_depth, 128);

                // 用球体而不是立方体：球面法线连续，样本区域不会跨到不同立方体面，
                // 粗糙度 mip 差异只由预过滤质量决定，不受几何朝向影响。
                const auto portal_sphere = ow::gfx::Mesh::createSphere(*device, 0.8f, 32, 24);
                ow::scene::Scene portal_scene;
                const auto make_portal_sphere = [&](float x, float roughness) {
                    const auto mat = std::make_shared<ow::gfx::Material>();
                    mat->shading_ = ow::gfx::ShadingModel::Pbr;
                    mat->base_color_ = glm::vec3(0.5f);
                    // 全金属让 IBL 反射占主导，避免漫反射明暗梯度淹没 mip 差异
                    mat->metallic_ = 1.0f;
                    mat->roughness_ = roughness;
                    mat->reflectivity_ = 1.0f;
                    mat->wind_strength_ = 0.0f;
                    const auto handle = portal_scene.createEntity();
                    ow::scene::Entity* entity = portal_scene.getEntity(handle);
                    entity->transform().position_ = glm::vec3(x, 0.0f, 0.0f);
                    entity->add<ow::gfx::MeshComponent>(portal_sphere, mat, "sphere", "red");
                };
                make_portal_sphere(-1.5f, 0.05f);
                make_portal_sphere(1.5f, 0.95f);
                renderer.addEnvironmentProbe({.position_ = {0.0f, 0.0f, 0.0f},
                                              .radius_ = 10.0f,
                                              .radiance_ = detail_probe,
                                              .irradiance_ = detail_probe,
                                              .cube_ = true});
                ow::gfx::Camera portal_camera;
                portal_camera.setPerspective(45.0f, 0.1f, 100.0f);
                portal_camera.setAspectRatio(1.0f);
                portal_camera.setPosition({0.0f, 0.0f, 6.0f});
                portal_camera.setTarget({0.0f, 0.0f, 0.0f});
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), portal_scene, portal_camera);
                device->commandList().beginPass(pass);
                (void)renderer.render(device->commandList(), {256, 256}, portal_scene,
                                      portal_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                device->readTexture(*color_target, pixels);
                renderer.clearEnvironmentProbes();
                const auto region_stddev = [&](int x0, int x1) {
                    double sum = 0.0;
                    double sum_sq = 0.0;
                    int count = 0;
                    for (int y = 108; y < 148; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                            const double value = static_cast<double>(pixels[index]);
                            sum += value;
                            sum_sq += value * value;
                            ++count;
                        }
                    }
                    const double mean = sum / static_cast<double>(count);
                    return std::sqrt(sum_sq / static_cast<double>(count) - mean * mean);
                };
                const double smooth_stddev = region_stddev(30, 72);
                const double rough_stddev = region_stddev(184, 226);
                check(smooth_stddev > 5.0, "光滑球反射棋盘细节（方差明显）");
                check(smooth_stddev > rough_stddev * 1.3,
                      "粗糙球按高 mip 模糊（对比度低于光滑球）");
                std::printf("[OK] render_smoke 探针粗糙度预过滤：光滑stddev=%.2f "
                            "粗糙stddev=%.2f\n",
                            smooth_stddev, rough_stddev);
            }        }

        // 自发光：暗光照下 emissive 材质仍亮（纯红贴图），无 emissive 对照应暗
        {
            std::vector<std::byte> emissive_texels(4 * 4 * 4);
            for (std::size_t i = 0; i < emissive_texels.size(); i += 4) {
                emissive_texels[i + 0] = std::byte{255};
                emissive_texels[i + 1] = std::byte{0};
                emissive_texels[i + 2] = std::byte{0};
                emissive_texels[i + 3] = std::byte{255};
            }
            const auto emissive_texture = ow::gfx::Texture::create(
                *device,
                std::span<const std::byte>(emissive_texels.data(), emissive_texels.size()), 4,
                4);
            // 保存并压暗光照（自发光应在无光照时仍可见）
            const glm::vec3 saved_sun_color = renderer.sunColor();
            const float saved_sun_intensity = renderer.sunIntensity();
            const glm::vec3 saved_ambient = renderer.ambient();
            renderer.setSunColor(saved_sun_color, 0.0f);
            renderer.setAmbient(glm::vec3(0.0f));

            ow::scene::Scene emissive_scene;
            {
                const auto mat = std::make_shared<ow::gfx::Material>();
                mat->base_color_ = glm::vec3(0.05f);
                mat->emissive_ = emissive_texture;
                const auto handle = emissive_scene.createEntity();
                ow::scene::Entity* entity = emissive_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, mat, "cube", "red");
            }
            ow::scene::Scene dark_scene;
            {
                const auto mat = std::make_shared<ow::gfx::Material>();
                mat->base_color_ = glm::vec3(0.05f);
                const auto handle = dark_scene.createEntity();
                ow::scene::Entity* entity = dark_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, mat, "cube", "red");
            }
            ow::gfx::Camera emissive_camera;
            emissive_camera.setPerspective(45.0f, 0.1f, 100.0f);
            emissive_camera.setAspectRatio(1.0f);
            emissive_camera.setPosition({0.0f, 0.0f, 3.0f});
            emissive_camera.setTarget({0.0f, 0.0f, 0.0f});
            const auto render_emissive = [&](ow::scene::Scene& target) {
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_depth_ = true;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), target, emissive_camera);
                device->commandList().beginPass(pass);
                (void)renderer.render(device->commandList(), {256, 256}, target, emissive_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> image;
                device->readTexture(*color_target, image);
                const std::size_t index = (128 * 256 + 128) * 4;
                return static_cast<int>(image[index]);
            };
            const int emissive_red = render_emissive(emissive_scene);
            const int dark_red = render_emissive(dark_scene);
            renderer.setSunColor(saved_sun_color, saved_sun_intensity);
            renderer.setAmbient(saved_ambient);
            check(emissive_red > 100, "自发光材质在无光照时仍亮");
            check(emissive_red > dark_red + 50,
                  "自发光显著提升亮度（无 emissive 对照更暗）");
            std::printf("[OK] render_smoke 自发光：有 emissive R=%d，无 emissive R=%d\n",
                        emissive_red, dark_red);
        }

        // 点光：无太阳/环境时，点光源应照亮 PBR 物体
        {
            const glm::vec3 saved_sun_color = renderer.sunColor();
            const float saved_sun_intensity = renderer.sunIntensity();
            const glm::vec3 saved_ambient = renderer.ambient();
            renderer.setSunColor(saved_sun_color, 0.0f);
            renderer.setAmbient(glm::vec3(0.0f));
            renderer.clearPointLights();

            ow::scene::Scene light_scene;
            {
                const auto mat = std::make_shared<ow::gfx::Material>();
                mat->shading_ = ow::gfx::ShadingModel::Pbr;
                mat->base_color_ = glm::vec3(0.8f);
                mat->metallic_ = 0.0f;
                mat->roughness_ = 0.6f;
                const auto handle = light_scene.createEntity();
                ow::scene::Entity* entity = light_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(
                    ow::gfx::Mesh::createSphere(*device, 0.8f, 24, 16), mat, "sphere", "light");
            }
            ow::gfx::Camera light_camera;
            light_camera.setPerspective(45.0f, 0.1f, 100.0f);
            light_camera.setAspectRatio(1.0f);
            light_camera.setPosition({0.0f, 0.0f, 3.0f});
            light_camera.setTarget({0.0f, 0.0f, 0.0f});
            const auto render_light = [&]() {
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_depth_ = true;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), light_scene, light_camera);
                device->commandList().beginPass(pass);
                (void)renderer.render(device->commandList(), {256, 256}, light_scene,
                                      light_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> image;
                device->readTexture(*color_target, image);
                const std::size_t index = (128 * 256 + 128) * 4;
                return static_cast<int>(image[index]);
            };
            const int unlit = render_light();
            // 16 盏容量：只让最后一盏有效，验证第 9 盏以后不再被截断
            std::array<ow::gfx::Renderer::PointLight, 16> point_lights{};
            for (ow::gfx::Renderer::PointLight& light : point_lights) {
                light.position_ = {0.0f, 0.0f, -100.0f};
                light.radius_ = 0.1f;
                light.intensity_ = 0.0f;
            }
            point_lights.back() = ow::gfx::Renderer::PointLight{
                .position_ = {0.0f, 0.0f, 2.0f},
                .radius_ = 6.0f,
                .color_ = {1.0f, 0.95f, 0.9f},
                .intensity_ = 4.0f,
            };
            renderer.setPointLights(point_lights);
            const int lit = render_light();
            renderer.clearPointLights();
            renderer.setSunColor(saved_sun_color, saved_sun_intensity);
            renderer.setAmbient(saved_ambient);
            // 默认环境 IBL 仍在，因此无直接光不是纯黑；点光必须显著提高亮度
            check(unlit < 160, "无直接光时 PBR 物体不应过亮");
            check(lit > unlit + 40, "第 16 盏点光应显著照亮 PBR 物体");
            std::printf("[OK] render_smoke 点光：无光=%d 第16盏=%d\n", unlit, lit);
        }

        // 环境光遮蔽：occlusion 贴图上半 1、下半 0.2，PBR 物体下半应更暗
        {
            std::vector<std::byte> occlusion_texels(8 * 8 * 4);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const std::size_t offset = (static_cast<std::size_t>(y) * 8 + x) * 4;
                    const std::uint8_t value = y < 4 ? 255 : 51;  // 下半 AO=0.2
                    occlusion_texels[offset + 0] = static_cast<std::byte>(value);
                    occlusion_texels[offset + 1] = static_cast<std::byte>(value);
                    occlusion_texels[offset + 2] = static_cast<std::byte>(value);
                    occlusion_texels[offset + 3] = std::byte{255};
                }
            }
            const auto occlusion_texture = ow::gfx::Texture::create(
                *device,
                std::span<const std::byte>(occlusion_texels.data(), occlusion_texels.size()), 8,
                8, /*srgb=*/false);
            const glm::vec3 saved_sun_color2 = renderer.sunColor();
            const float saved_sun_intensity2 = renderer.sunIntensity();
            const glm::vec3 saved_ambient2 = renderer.ambient();
            renderer.setSunColor(saved_sun_color2, 0.0f);
            renderer.setAmbient(glm::vec3(0.6f));  // AO 只影响 ambient，需要环境光

            ow::scene::Scene occlusion_scene;
            {
                const auto mat = std::make_shared<ow::gfx::Material>();
                mat->shading_ = ow::gfx::ShadingModel::Pbr;
                mat->base_color_ = glm::vec3(0.8f);
                mat->metallic_ = 0.0f;
                mat->roughness_ = 1.0f;
                mat->occlusion_ = occlusion_texture;
                const auto handle = occlusion_scene.createEntity();
                ow::scene::Entity* entity = occlusion_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, mat, "cube", "red");
            }
            ow::gfx::Camera occlusion_camera;
            occlusion_camera.setPerspective(45.0f, 0.1f, 100.0f);
            occlusion_camera.setAspectRatio(1.0f);
            occlusion_camera.setPosition({0.0f, 0.0f, 4.0f});
            occlusion_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), occlusion_scene, occlusion_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, occlusion_scene,
                                  occlusion_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            renderer.setSunColor(saved_sun_color2, saved_sun_intensity2);
            renderer.setAmbient(saved_ambient2);
            const int upper_red = static_cast<int>(pixels[(90 * 256 + 128) * 4]);
            const int lower_red = static_cast<int>(pixels[(166 * 256 + 128) * 4]);
            check(upper_red > 60, "AO 上半（无遮蔽）可见");
            check(upper_red > lower_red + 30, "AO 下半被遮蔽后明显更暗");
            std::printf("[OK] render_smoke 环境光遮蔽：上半 R=%d，下半 R=%d\n", upper_red,
                        lower_red);
        }

        // 地形 splat：splat 图左列权重 0（底层绿）、右列权重 1（层1红）
        {
            const auto make_solid_texture = [&](glm::u8vec4 color) {
                std::vector<std::byte> texels(4 * 4 * 4);
                for (std::size_t i = 0; i < texels.size(); i += 4) {
                    texels[i + 0] = static_cast<std::byte>(color.r);
                    texels[i + 1] = static_cast<std::byte>(color.g);
                    texels[i + 2] = static_cast<std::byte>(color.b);
                    texels[i + 3] = std::byte{255};
                }
                return ow::gfx::Texture::create(
                    *device, std::span<const std::byte>(texels.data(), texels.size()), 4, 4);
            };
            const auto layer1_texture = make_solid_texture(glm::u8vec4(255, 0, 0, 255));
            const auto layer2_texture = make_solid_texture(glm::u8vec4(0, 0, 255, 255));
            // 8x8 权重图：左 4 列为 0、右 4 列为 255（减少线性过滤的边界插值）
            std::vector<std::byte> splat_texels(8 * 8 * 4);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const std::size_t offset = (static_cast<std::size_t>(y) * 8 + x) * 4;
                    const std::uint8_t weight = x < 4 ? 0 : 255;
                    splat_texels[offset + 0] = static_cast<std::byte>(weight);
                    splat_texels[offset + 1] = std::byte{0};
                    splat_texels[offset + 2] = std::byte{0};
                    splat_texels[offset + 3] = std::byte{255};
                }
            }
            const auto splat_texture = ow::gfx::Texture::create(
                *device, std::span<const std::byte>(splat_texels.data(), splat_texels.size()),
                8, 8);

            const auto terrain_mesh = ow::gfx::Mesh::createPlane(*device, 20.0f);
            const auto terrain_material = std::make_shared<ow::gfx::Material>();
            terrain_material->base_color_ = glm::vec3(0.1f, 0.8f, 0.1f);
            terrain_material->terrain_splat_ = true;
            terrain_material->layer1_ = layer1_texture;
            terrain_material->layer2_ = layer2_texture;
            terrain_material->splat_map_ = splat_texture;
            ow::scene::Scene terrain_scene;
            {
                const auto handle = terrain_scene.createEntity();
                ow::scene::Entity* entity = terrain_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f);
                entity->transform().scale_ = glm::vec3(1.0f);
                entity->add<ow::gfx::MeshComponent>(terrain_mesh, terrain_material, "ground",
                                                    "ground");
            }
            ow::gfx::Camera terrain_camera;
            terrain_camera.setPerspective(45.0f, 0.1f, 100.0f);
            terrain_camera.setAspectRatio(1.0f);
            terrain_camera.setPosition({0.0f, 6.0f, 8.0f});
            terrain_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), terrain_scene, terrain_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, terrain_scene,
                                  terrain_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto terrain_pixel = [&](int x, int y) {
                const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                return std::array<int, 3>{static_cast<int>(pixels[index]),
                                          static_cast<int>(pixels[index + 1]),
                                          static_cast<int>(pixels[index + 2])};
            };
            const auto left = terrain_pixel(40, 150);
            const auto right = terrain_pixel(216, 150);
            check(left[1] > left[0] + 40 && left[1] > left[2] + 40,
                  "地形 splat 左半显示底层绿色");
            check(right[0] > right[1] + 40 && right[0] > right[2] + 40,
                  "地形 splat 右半显示层1红色");
            std::printf("[OK] render_smoke 地形 splat：左(%d,%d,%d) 右(%d,%d,%d)\n", left[0],
                        left[1], left[2], right[0], right[1], right[2]);
        }

        // PBR reflectivity 防回归：同一探针环境下 reflectivity 0/1 的镜面反射应不同
        // （params2.y 曾被 LOD fade 覆盖为 -1，镜面项变负；漫反射会掩盖该问题）
        {
            std::vector<std::byte> reflect_checker(8 * 8 * 4);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const std::size_t offset = (static_cast<std::size_t>(y) * 8 + x) * 4;
                    const std::uint8_t value = ((x + y) % 2 == 0) ? 255 : 0;
                    reflect_checker[offset + 0] = static_cast<std::byte>(value);
                    reflect_checker[offset + 1] = static_cast<std::byte>(value);
                    reflect_checker[offset + 2] = static_cast<std::byte>(value);
                    reflect_checker[offset + 3] = std::byte{255};
                }
            }
            const auto reflect_texture = ow::gfx::Texture::create(
                *device,
                std::span<const std::byte>(reflect_checker.data(), reflect_checker.size()), 8,
                8);
            ow::scene::Scene reflect_scene;
            const auto reflect_material = std::make_shared<ow::gfx::Material>();
            reflect_material->albedo_ = reflect_texture;
            reflect_material->base_color_ = glm::vec3(1.0f);
            reflect_material->double_sided_ = true;
            {
                const auto handle = reflect_scene.createEntity();
                ow::scene::Entity* entity = reflect_scene.getEntity(handle);
                entity->transform().scale_ = glm::vec3(200.0f);
                entity->add<ow::gfx::MeshComponent>(cube, reflect_material, "cube", "red");
            }
            ow::rhi::RenderTargetDesc reflect_color_desc{};
            reflect_color_desc.size_ = {128, 128};
            reflect_color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
            const auto reflect_color = device->createRenderTarget(reflect_color_desc);
            ow::rhi::RenderTargetDesc reflect_depth_desc{};
            reflect_depth_desc.size_ = {128, 128};
            reflect_depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
            const auto reflect_depth = device->createRenderTarget(reflect_depth_desc);
            const auto reflect_probe = renderer.captureEnvironmentProbe(
                reflect_scene, glm::vec3(0.0f), *reflect_color, *reflect_depth, 128);

            const auto make_reflect_sphere = [&](float x, float reflectivity) {
                const auto mat = std::make_shared<ow::gfx::Material>();
                mat->shading_ = ow::gfx::ShadingModel::Pbr;
                mat->base_color_ = glm::vec3(0.05f);
                mat->metallic_ = 1.0f;
                mat->roughness_ = 0.1f;
                mat->reflectivity_ = reflectivity;
                const auto handle = reflect_scene.createEntity();
                ow::scene::Entity* entity = reflect_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(x, 0.0f, 0.0f);
                entity->add<ow::gfx::MeshComponent>(cube, mat, "cube", "red");
            };
            make_reflect_sphere(-1.5f, 0.0f);
            make_reflect_sphere(1.5f, 1.0f);
            renderer.addEnvironmentProbe({.position_ = {0.0f, 0.0f, 0.0f},
                                          .radius_ = 10.0f,
                                          .radiance_ = reflect_probe,
                                          .irradiance_ = reflect_probe,
                                          .cube_ = true});
            ow::gfx::Camera reflect_camera;
            reflect_camera.setPerspective(45.0f, 0.1f, 100.0f);
            reflect_camera.setAspectRatio(1.0f);
            reflect_camera.setPosition({0.0f, 0.0f, 6.0f});
            reflect_camera.setTarget({0.0f, 0.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), reflect_scene, reflect_camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, reflect_scene,
                                  reflect_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            renderer.clearEnvironmentProbes();
            const auto reflect_region_avg = [&](int x0, int x1) {
                long long sum = 0;
                int count = 0;
                for (int y = 110; y < 146; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const std::size_t index = (static_cast<std::size_t>(y) * 256 + x) * 4;
                        sum += static_cast<int>(pixels[index]) +
                               static_cast<int>(pixels[index + 1]) +
                               static_cast<int>(pixels[index + 2]);
                        ++count;
                    }
                }
                return count > 0 ? sum / count : 0;
            };
            const long long no_reflect = reflect_region_avg(70, 106);
            const long long full_reflect = reflect_region_avg(150, 186);
            check(full_reflect > no_reflect + 30,
                  "reflectivity 1 的镜面反射明显强于 reflectivity 0（params2.y 未被覆盖）");
            std::printf("[OK] render_smoke reflectivity 防回归：无反射=%lld 全反射=%lld\n",
                        no_reflect, full_reflect);
        }

        // PBR 风摆防回归：params2.w 曾被探针标志覆盖为 1，PBR 材质的 wind_strength 被吞掉。
        // 同一场景在 t=0 与 t=2 渲染，有风摆时画面应变化；把强度清零后两帧必须一致。
        {
            ow::scene::Scene wind_scene;
            const auto wind_material = std::make_shared<ow::gfx::Material>();
            wind_material->shading_ = ow::gfx::ShadingModel::Pbr;
            wind_material->base_color_ = glm::vec3(0.9f, 0.6f, 0.2f);
            wind_material->metallic_ = 0.0f;
            wind_material->roughness_ = 0.7f;
            wind_material->wind_strength_ = 1.0f;
            {
                const auto handle = wind_scene.createEntity();
                ow::scene::Entity* entity = wind_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(0.0f, 1.0f, 0.0f);
                entity->transform().scale_ = glm::vec3(0.6f, 2.0f, 0.6f);
                entity->add<ow::gfx::MeshComponent>(cube, wind_material, "cube", "wind");
            }
            ow::gfx::Camera wind_camera;
            wind_camera.setPerspective(45.0f, 0.1f, 100.0f);
            wind_camera.setAspectRatio(1.0f);
            wind_camera.setPosition({0.0f, 1.6f, 5.0f});
            wind_camera.setTarget({0.0f, 1.0f, 0.0f});
            const auto render_wind_frame = [&](float time, std::vector<std::byte>& output) {
                renderer.setTime(time);
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), wind_scene, wind_camera);
                device->commandList().beginPass(pass);
                (void)renderer.render(device->commandList(), {256, 256}, wind_scene, wind_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                output.resize(256 * 256 * 4);
                device->readTexture(*color_target, output);
            };
            const auto frame_difference = [](const std::vector<std::byte>& a,
                                              const std::vector<std::byte>& b) {
                std::size_t differences = 0;
                const std::size_t count = std::min(a.size(), b.size());
                for (std::size_t i = 0; i < count; ++i) {
                    if (a[i] != b[i]) {
                        ++differences;
                    }
                }
                return differences;
            };
            std::vector<std::byte> wind_a;
            std::vector<std::byte> wind_b;
            render_wind_frame(0.0f, wind_a);
            render_wind_frame(2.0f, wind_b);
            const std::size_t moved = frame_difference(wind_a, wind_b);
            check(moved > 50, "PBR 材质在 t=0/t=2 之间应产生风摆位移");
            wind_material->wind_strength_ = 0.0f;
            render_wind_frame(0.0f, wind_a);
            render_wind_frame(2.0f, wind_b);
            const std::size_t still = frame_difference(wind_a, wind_b);
            check(still == 0, "风摆强度为 0 时不同时间帧应完全一致");
            renderer.setTime(0.0f);
            std::printf("[OK] render_smoke PBR 风摆：位移像素=%zu 静止差异=%zu\n", moved,
                        still);
        }

        // 透明实例：2 个重叠的半透明红色立方体，像素应为背景与物体色的混合
        {
            ow::scene::Scene transparent_scene;
            const auto transparent_material = std::make_shared<ow::gfx::Material>();
            transparent_material->base_color_ = glm::vec3(0.8f, 0.05f, 0.05f);
            transparent_material->alpha_ = 0.5f;
            for (int i = 0; i < 2; ++i) {
                const auto handle = transparent_scene.createEntity();
                transparent_scene.getEntity(handle)->transform().position_ =
                    glm::vec3(static_cast<float>(i) * 0.3f, 0.0f, static_cast<float>(i) * 0.3f);
                transparent_scene.getEntity(handle)->add<ow::gfx::MeshComponent>(
                    cube, transparent_material, "cube", "red");
            }
            device->beginFrame();
            ow::rhi::RenderTarget* transparent_targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc transparent_pass{};
            transparent_pass.color_targets_ = transparent_targets;
            transparent_pass.depth_target_ = depth_target.get();
            transparent_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                             .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), transparent_scene, camera);
            device->commandList().beginPass(transparent_pass);
            const ow::gfx::RendererStats transparent_stats = renderer.render(
                device->commandList(), {256, 256}, transparent_scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto blended = pixel(128, 128);
            check(blended[0] > 100, "透明物体红色通道可见");
            check(blended[0] > corner[0] + 40, "透明像素比背景红");
            check(blended[0] > blended[2] + 30, "透明混合后偏红");
            check(transparent_stats.transparent_ >= 2, "透明实例绘制计数");
            std::printf("[OK] render_smoke 透明：中心 R=%d G=%d B=%d，draw calls=%u\n",
                        blended[0], blended[1], blended[2], transparent_stats.draw_calls_);
        }

        // 蒙皮实例：加载 FBX 骨骼模型，两个共享动画的实例，像素应非背景
        {
            const auto skeletal_model = std::make_shared<ow::gfx::SkeletalModel>(
                ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx"));
            const auto skinned_mesh =
                ow::gfx::SkinnedMesh::create(*device, skeletal_model->parts_.front());
            const auto animator = std::make_shared<ow::anim::Animator>();
            animator->setBoneCount(skeletal_model->skeleton_.boneCount());
            animator->play(&skeletal_model->clips_.front(), 0.0f);
            animator->update(0.4f);
            const auto skin_material = std::make_shared<ow::gfx::Material>();
            skin_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);

            ow::scene::Scene skinned_scene;
            for (int i = 0; i < 2; ++i) {
                const auto handle = skinned_scene.createEntity();
                ow::scene::Entity* entity = skinned_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(static_cast<float>(i) * 0.7f, 0.0f, 0.0f);
                auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = skinned_mesh;
                component.model_ = skeletal_model;
                component.animator_ = animator;
                component.material_ = skin_material;
            }
            ow::gfx::Camera skin_camera;
            skin_camera.setPerspective(45.0f, 0.1f, 100.0f);
            skin_camera.setAspectRatio(1.0f);
            skin_camera.setPosition({0.0f, 1.5f, 4.0f});
            skin_camera.setTarget({0.0f, 1.2f, 0.0f});

            device->beginFrame();
            ow::rhi::RenderTarget* skin_targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc skin_pass{};
            skin_pass.color_targets_ = skin_targets;
            skin_pass.depth_target_ = depth_target.get();
            skin_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                      .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), skinned_scene, skin_camera);
            device->commandList().beginPass(skin_pass);
            const ow::gfx::RendererStats skin_stats =
                renderer.render(device->commandList(), {256, 256}, skinned_scene, skin_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            const auto skin_center = pixel(128, 128);
            check(skin_center[0] > 120 && skin_center[1] > 120 && skin_center[2] > 120,
                  "蒙皮实例中心像素为亮色（模型可见）");
            check(skin_stats.draw_calls_ >= 1, "蒙皮实例产生绘制调用");
            std::printf("[OK] render_smoke 蒙皮：中心 R=%d G=%d B=%d，draw calls=%u\n",
                        skin_center[0], skin_center[1], skin_center[2],
                        skin_stats.draw_calls_);
        }

        // 蒙皮槽位共享：不同 Animator 对象播放同一 clip 的同一时刻应共享关节槽位
        // （实例化 1 draw）；时间不同则各自槽位（2 draw）
        {
            const auto shared_model = std::make_shared<ow::gfx::SkeletalModel>(
                ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx"));
            const auto shared_skinned_mesh =
                ow::gfx::SkinnedMesh::create(*device, shared_model->parts_.front());
            const auto shared_material = std::make_shared<ow::gfx::Material>();
            shared_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);

            const auto build_animator = [&](float time_seconds) {
                const auto animator = std::make_shared<ow::anim::Animator>();
                animator->setBoneCount(shared_model->skeleton_.boneCount());
                animator->play(&shared_model->clips_.front(), 0.0f);
                animator->update(time_seconds);
                return animator;
            };
            ow::scene::Scene shared_scene;
            for (int i = 0; i < 2; ++i) {
                const auto handle = shared_scene.createEntity();
                ow::scene::Entity* entity = shared_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(static_cast<float>(i) * 0.7f, 0.0f, 0.0f);
                auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = shared_skinned_mesh;
                component.model_ = shared_model;
                component.animator_ = build_animator(0.4f);
                component.material_ = shared_material;
            }
            ow::scene::Scene staggered_scene;
            for (int i = 0; i < 2; ++i) {
                const auto handle = staggered_scene.createEntity();
                ow::scene::Entity* entity = staggered_scene.getEntity(handle);
                entity->transform().position_ = glm::vec3(static_cast<float>(i) * 0.7f, 0.0f, 0.0f);
                auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = shared_skinned_mesh;
                component.model_ = shared_model;
                component.animator_ = build_animator(i == 0 ? 0.4f : 0.7f);
                component.material_ = shared_material;
            }
            ow::gfx::Camera slot_camera;
            slot_camera.setPerspective(45.0f, 0.1f, 100.0f);
            slot_camera.setAspectRatio(1.0f);
            slot_camera.setPosition({0.0f, 1.5f, 4.0f});
            slot_camera.setTarget({0.0f, 1.2f, 0.0f});
            const auto render_slot_scene = [&](ow::scene::Scene& target) {
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), target, slot_camera);
                device->commandList().beginPass(pass);
                const ow::gfx::RendererStats slot_stats =
                    renderer.render(device->commandList(), {256, 256}, target, slot_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                return slot_stats;
            };
            const ow::gfx::RendererStats shared_stats = render_slot_scene(shared_scene);
            const ow::gfx::RendererStats staggered_stats = render_slot_scene(staggered_scene);
            check(shared_stats.draw_calls_ == 1,
                  "不同 Animator 同时刻共享关节槽位（合批 1 draw）");
            check(staggered_stats.draw_calls_ == 2,
                  "不同 Animator 不同时刻各自槽位（2 draw）");
            std::printf("[OK] render_smoke 蒙皮槽位共享：同时刻 draw=%u，不同时刻 draw=%u\n",
                        shared_stats.draw_calls_, staggered_stats.draw_calls_);
        }

        // 透明蒙皮实例化：多实例走实例化，且像素与逐物体路径一致
        {
            const auto skeletal_model = std::make_shared<ow::gfx::SkeletalModel>(
                ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx"));
            const auto skinned_mesh =
                ow::gfx::SkinnedMesh::create(*device, skeletal_model->parts_.front());
            const auto animator = std::make_shared<ow::anim::Animator>();
            animator->setBoneCount(skeletal_model->skeleton_.boneCount());
            animator->play(&skeletal_model->clips_.front(), 0.0f);
            animator->update(0.4f);
            const auto transparent_skin_material = std::make_shared<ow::gfx::Material>();
            transparent_skin_material->base_color_ = glm::vec3(0.9f, 0.9f, 0.9f);
            transparent_skin_material->alpha_ = 0.5f;  // 透明：混合且不写深度

            ow::scene::Scene transparent_skinned_scene;
            for (int i = 0; i < 3; ++i) {
                const auto handle = transparent_skinned_scene.createEntity();
                ow::scene::Entity* entity = transparent_skinned_scene.getEntity(handle);
                // 轻微错开且互相重叠，覆盖排序路径
                entity->transform().position_ =
                    glm::vec3(static_cast<float>(i) * 0.35f - 0.35f, 0.0f, 0.0f);
                auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = skinned_mesh;
                component.model_ = skeletal_model;
                component.animator_ = animator;
                component.material_ = transparent_skin_material;
            }
            ow::gfx::Camera transparent_camera;
            transparent_camera.setPerspective(45.0f, 0.1f, 100.0f);
            transparent_camera.setAspectRatio(1.0f);
            transparent_camera.setPosition({0.0f, 1.5f, 4.0f});
            transparent_camera.setTarget({0.0f, 1.2f, 0.0f});

            const auto render_transparent_skinned =
                [&](bool instancing) -> std::pair<std::vector<std::byte>, ow::gfx::RendererStats> {
                renderer.setInstancingEnabled(instancing);
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), transparent_skinned_scene, transparent_camera);
                device->commandList().beginPass(pass);
                const ow::gfx::RendererStats render_stats = renderer.render(
                    device->commandList(), {256, 256}, transparent_skinned_scene,
                    transparent_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> image;
                device->readTexture(*color_target, image);
                return {std::move(image), render_stats};
            };

            const auto [instanced_pixels, instanced_stats] = render_transparent_skinned(true);
            const auto [per_object_pixels, per_object_stats] =
                render_transparent_skinned(false);
            renderer.setInstancingEnabled(true);  // 恢复默认，避免影响后续测试段

            int non_background = 0;
            for (std::size_t i = 0; i + 3 < instanced_pixels.size(); i += 4) {
                const int red = static_cast<int>(instanced_pixels[i]);
                const int green = static_cast<int>(instanced_pixels[i + 1]);
                const int blue = static_cast<int>(instanced_pixels[i + 2]);
                if (red > 20 || green > 20 || blue > 20) {
                    ++non_background;
                }
            }
            check(non_background > 1000, "透明蒙皮实例可见");
            // 透明蒙皮逐项绘制（与普通透明统一排序），不再合批；实例化开关只影响不透明蒙皮
            check(instanced_stats.draw_calls_ == per_object_stats.draw_calls_ &&
                      instanced_stats.draw_calls_ == 3,
                  "透明蒙皮逐项绘制（每实例一次 draw，统一排序）");
            check(instanced_stats.transparent_ == 3, "三个透明蒙皮实例都被统计");
            // 两条路径都是逐项绘制，像素应完全一致（保留少量容差以防驱动差异）
            long long total_diff = 0;
            int max_diff = 0;
            int diff_pixels = 0;
            for (std::size_t i = 0; i + 3 < instanced_pixels.size(); i += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    const int diff = static_cast<int>(instanced_pixels[i + channel]) -
                                     static_cast<int>(per_object_pixels[i + channel]);
                    total_diff += std::abs(diff);
                    max_diff = std::max(max_diff, std::abs(diff));
                    if (std::abs(diff) > 8) {
                        ++diff_pixels;
                    }
                }
            }
            const double average_diff =
                static_cast<double>(total_diff) /
                static_cast<double>(instanced_pixels.size() / 4 * 3);
            check(average_diff < 3.0, "透明蒙皮实例化与逐物体路径平均像素差 < 3");
            check(max_diff < 128, "透明蒙皮实例化与逐物体路径单像素差在容差内");
            std::printf("[OK] render_smoke 透明蒙皮实例化：draw calls %u -> %u，"
                        "平均差 %.2f，最大差 %d，超差像素 %d\n",
                        per_object_stats.draw_calls_, instanced_stats.draw_calls_, average_diff,
                        max_diff, diff_pixels);
        }

        // 带贴图蒙皮：FBX 基础色贴图（红白格子）应出现在渲染结果中
        {
            const auto textured_model = std::make_shared<ow::gfx::SkeletalModel>(
                ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) +
                                           "/models/FbxArmTextured.fbx"));
            check(textured_model->parts_.front().material_.albedo_image_ != nullptr,
                  "带贴图 FBX 的贴图已提取");
            if (textured_model->parts_.front().material_.albedo_image_ != nullptr) {
                const auto& image = *textured_model->parts_.front().material_.albedo_image_;
                const auto albedo_texture = ow::gfx::Texture::create(
                    *device, image.pixels_, image.width_, image.height_, true);
                const auto textured_mesh = ow::gfx::SkinnedMesh::create(
                    *device, textured_model->parts_.front());
                const auto textured_animator = std::make_shared<ow::anim::Animator>();
                textured_animator->setBoneCount(textured_model->skeleton_.boneCount());
                textured_animator->play(&textured_model->clips_.front(), 0.0f);
                textured_animator->update(0.3f);
                const auto textured_material = std::make_shared<ow::gfx::Material>();
                textured_material->base_color_ = glm::vec3(1.0f);
                textured_material->albedo_ = albedo_texture;

                ow::scene::Scene textured_scene;
                const auto handle = textured_scene.createEntity();
                auto& component = textured_scene.getEntity(handle)
                                      ->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = textured_mesh;
                component.model_ = textured_model;
                component.animator_ = textured_animator;
                component.material_ = textured_material;
                ow::gfx::Camera textured_camera;
                textured_camera.setPerspective(45.0f, 0.1f, 100.0f);
                textured_camera.setAspectRatio(1.0f);
                textured_camera.setPosition({0.0f, 1.5f, 4.0f});
                textured_camera.setTarget({0.0f, 1.2f, 0.0f});

                device->beginFrame();
                ow::rhi::RenderTarget* textured_targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc textured_pass{};
                textured_pass.color_targets_ = textured_targets;
                textured_pass.depth_target_ = depth_target.get();
                textured_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f,
                                              .blue_ = 0.08f, .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), textured_scene, textured_camera);
                device->commandList().beginPass(textured_pass);
                (void)renderer.render(device->commandList(), {256, 256}, textured_scene,
                                      textured_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                device->readTexture(*color_target, pixels);
                const auto textured_center = pixel(128, 128);
                check(textured_center[0] > 150, "贴图蒙皮中心像素红色通道高");
                check(textured_center[0] > corner[0] + 60, "贴图蒙皮中心非背景色");
                // 整图必须存在红色格子像素：证明基础色贴图确实被采样（默认白色材质无法产生红色）
                bool has_red_pixels = false;
                for (int y = 0; y < 256; y += 4) {
                    for (int x = 0; x < 256; x += 4) {
                        const auto sample = pixel(x, y);
                        if (sample[0] > 140 && sample[0] > sample[1] + 50 &&
                            sample[0] > sample[2] + 50) {
                            has_red_pixels = true;
                        }
                    }
                }
                check(has_red_pixels, "贴图蒙皮渲染包含红色格子像素");
                std::printf("[OK] render_smoke 贴图蒙皮：中心 R=%d G=%d B=%d，红色格子=%d\n",
                            textured_center[0], textured_center[1], textured_center[2],
                            has_red_pixels ? 1 : 0);
            }
        }

        // 法线/ORM 贴图：同一 PBR 蒙皮模型渲染两次（无法线 vs 有法线），统计像素差异
        {
            const auto pbr_model = std::make_shared<ow::gfx::SkeletalModel>(
                ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) +
                                           "/models/FbxArmPbr.fbx"));
            check(!pbr_model->parts_.empty(), "PBR FBX 网格块存在");
            if (!pbr_model->parts_.empty()) {
                const ow::gfx::SkinnedPart& part = pbr_model->parts_.front();
                check(part.material_.normal_image_ != nullptr, "PBR FBX 法线贴图存在");
                check(part.material_.metallic_roughness_image_ != nullptr, "PBR FBX ORM 贴图存在");
                if (part.material_.normal_image_ != nullptr) {
                    const auto& normal_image = *part.material_.normal_image_;
                    const auto normal_texture = ow::gfx::Texture::create(
                        *device, normal_image.pixels_, normal_image.width_,
                        normal_image.height_, false);
                    const auto pbr_mesh = ow::gfx::SkinnedMesh::create(*device, part);
                    const auto pbr_animator = std::make_shared<ow::anim::Animator>();
                    pbr_animator->setBoneCount(pbr_model->skeleton_.boneCount());
                    pbr_animator->play(&pbr_model->clips_.front(), 0.0f);
                    pbr_animator->update(0.3f);

                    const auto pbr_material = std::make_shared<ow::gfx::Material>();
                    pbr_material->shading_ = ow::gfx::ShadingModel::Pbr;
                    pbr_material->base_color_ = glm::vec3(0.9f);
                    pbr_material->metallic_ = 0.1f;
                    pbr_material->roughness_ = 0.6f;

                    ow::gfx::Camera pbr_camera;
                    pbr_camera.setPerspective(45.0f, 0.1f, 100.0f);
                    pbr_camera.setAspectRatio(1.0f);
                    pbr_camera.setPosition({0.0f, 1.5f, 4.0f});
                    pbr_camera.setTarget({0.0f, 1.2f, 0.0f});

                    const auto render_pbr = [&](bool with_normal) {
                        pbr_material->normal_ = with_normal ? normal_texture : nullptr;
                        ow::scene::Scene pbr_scene;
                        const auto pbr_handle = pbr_scene.createEntity();
                        auto& pbr_component = pbr_scene.getEntity(pbr_handle)
                                                  ->add<ow::gfx::SkinnedMeshComponent>();
                        pbr_component.mesh_ = pbr_mesh;
                        pbr_component.model_ = pbr_model;
                        pbr_component.animator_ = pbr_animator;
                        pbr_component.material_ = pbr_material;
                        device->beginFrame();
                        ow::rhi::RenderTarget* pbr_targets[] = {color_target.get()};
                        ow::rhi::RenderPassDesc pbr_pass{};
                        pbr_pass.color_targets_ = pbr_targets;
                        pbr_pass.depth_target_ = depth_target.get();
                        pbr_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f,
                                                 .blue_ = 0.08f, .alpha_ = 1.0f};
                        renderer.prepareClusterCulling(device->commandList(), pbr_scene, pbr_camera);
                        device->commandList().beginPass(pbr_pass);
                        (void)renderer.render(device->commandList(), {256, 256}, pbr_scene,
                                              pbr_camera);
                        device->commandList().endPass();
                        device->endFrame();
                        device->waitIdle();
                        device->readTexture(*color_target, pixels);
                    };

                    const std::size_t validation_before = device->validationErrorCount();
                    render_pbr(false);
                    std::vector<std::byte> without_normal = pixels;
                    render_pbr(true);
                    check(device->validationErrorCount() == validation_before,
                          "PBR 蒙皮 set7 绑定无新增验证错误");
                    int different = 0;
                    int sampled = 0;
                    for (int y = 0; y < 256; y += 4) {
                        for (int x = 0; x < 256; x += 4) {
                            const std::size_t index =
                                (static_cast<std::size_t>(y) * 256 + x) * 4;
                            const int dr = std::abs(static_cast<int>(pixels[index]) -
                                                    static_cast<int>(without_normal[index]));
                            const int dg = std::abs(static_cast<int>(pixels[index + 1]) -
                                                    static_cast<int>(without_normal[index + 1]));
                            const int db = std::abs(static_cast<int>(pixels[index + 2]) -
                                                    static_cast<int>(without_normal[index + 2]));
                            const int delta = std::max({dr, dg, db});
                            if (delta > 10) {
                                ++different;
                            }
                            ++sampled;
                        }
                    }
                    check(sampled > 0, "法线对比采样数量");
                    check(different > sampled * 2 / 100, "法线贴图改变光照（像素差异 >2%）");
                    std::printf("[OK] render_smoke 法线贴图：差异像素 %d/%d\n", different,
                                sampled);
                }
            }
        }

        // 阴影路径：同一场景渲染两次（无/有 CSM 阴影），阴影应使像素变暗
        {
            ow::scene::Scene shadow_scene;
            const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 20.0f, 20);
            const auto ground_material = std::make_shared<ow::gfx::Material>();
            ground_material->base_color_ = glm::vec3(0.7f);
            const auto ground_entity = shadow_scene.createEntity();
            shadow_scene.getEntity(ground_entity)->add<ow::gfx::MeshComponent>(
                ground_mesh, ground_material, "ground", "ground_mat");
            const auto shadow_material = std::make_shared<ow::gfx::Material>();
            shadow_material->base_color_ = glm::vec3(0.9f);
            for (int cube_index = 0; cube_index < 2; ++cube_index) {
                const auto shadow_cube = shadow_scene.createEntity();
                ow::scene::Entity* cube_entity = shadow_scene.getEntity(shadow_cube);
                cube_entity->transform().position_ =
                    glm::vec3(static_cast<float>(cube_index) * 2.0f - 1.0f, 1.0f, 0.0f);
                cube_entity->transform().scale_ = glm::vec3(1.0f);
                cube_entity->add<ow::gfx::MeshComponent>(cube, shadow_material, "cube",
                                                         "cube_mat");
            }

            // 显式设置太阳方向（Renderer 默认即 -0.35,0.85,0.4；基础测试段会改成 0,0,1，
            // 这里必须覆盖回来，否则水平光下地面光栅化退化、场景无可见阴影）
            renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.85f, 0.4f}));
            renderer.setSunColor({1.0f, 0.95f, 0.86f}, 2.2f);
            renderer.setAmbient({0.1f, 0.11f, 0.14f});
            ow::gfx::Camera shadow_camera;
            shadow_camera.setPerspective(45.0f, 0.1f, 100.0f);
            shadow_camera.setAspectRatio(1.0f);
            shadow_camera.setPosition({4.0f, 5.0f, 6.0f});
            shadow_camera.setTarget({0.0f, 0.5f, 0.0f});

            const auto render_shadow_scene = [&](bool with_shadow) {
                device->beginFrame();
                if (with_shadow) {
                    renderer.renderShadow(device->commandList(), shadow_scene, shadow_camera);
                }
                ow::rhi::RenderTarget* shadow_targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc shadow_pass{};
                shadow_pass.color_targets_ = shadow_targets;
                shadow_pass.depth_target_ = depth_target.get();
                shadow_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                            .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), shadow_scene, shadow_camera);
                device->commandList().beginPass(shadow_pass);
                (void)renderer.render(device->commandList(), {256, 256}, shadow_scene,
                                      shadow_camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                device->readTexture(*color_target, pixels);
                return pixels;
            };

            const std::vector<std::byte> without_shadow = render_shadow_scene(false);
            const std::vector<std::byte> with_shadow = render_shadow_scene(true);
            int darker = 0;
            int sampled_pixels = 0;
            for (std::size_t i = 0; i + 3 < without_shadow.size(); i += 4 * 4) {
                const int before = std::to_integer<int>(without_shadow[i]) +
                                   std::to_integer<int>(without_shadow[i + 1]) +
                                   std::to_integer<int>(without_shadow[i + 2]);
                const int after = std::to_integer<int>(with_shadow[i]) +
                                  std::to_integer<int>(with_shadow[i + 1]) +
                                  std::to_integer<int>(with_shadow[i + 2]);
                if (after < before - 20) {
                    ++darker;
                }
                ++sampled_pixels;
            }
            check(darker > 0, "阴影使部分物体变暗");
            std::printf("[OK] render_smoke 阴影：变暗像素 %d/%d\n", darker, sampled_pixels);
            // CSM 收敛回归：splits 与相机 far 解耦、末级 <= shadowDistance、边界整米量化
            check(std::abs(renderer.shadowDistance() - 80.0f) < 1e-3f, "默认阴影距离 80");
            const glm::vec4 split_values = renderer.cascadeSplits();
            check(split_values.w <= renderer.shadowDistance() + 1e-3f,
                  "末级级联不超过阴影距离（与相机 far 解耦）");
            check(split_values.x > 0.0f && split_values.x < split_values.y &&
                      split_values.y < split_values.z && split_values.z <= split_values.w,
                  "级联末端距离单调递增");
            check(std::abs(split_values.x - std::round(split_values.x)) < 1e-3f,
                  "级联边界按整米量化");
            std::printf("[OK] render_smoke CSM 收敛：splits=(%.0f,%.0f,%.0f,%.0f)，"
                        "shadowDistance=%.0f\n",
                        split_values.x, split_values.y, split_values.z, split_values.w,
                        renderer.shadowDistance());
        }

        // 流送路径：加载分块后实体可见，卸载后回到背景
        {
            const std::string cell_dir = "/tmp/opencode/render_smoke_cells";
            std::error_code directory_error;
            std::filesystem::create_directories(cell_dir, directory_error);
            const std::string cell_path = cell_dir + "/cell.json";
            {
                ow::scene::Scene cell_scene;
                const auto cell_entity = cell_scene.createEntity();
                ow::scene::Entity* entity = cell_scene.getEntity(cell_entity);
                entity->transform().position_ = glm::vec3(0.0f, 0.0f, 0.0f);
                entity->transform().scale_ = glm::vec3(2.0f);
                auto& stream_mesh =
                    entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "cube_mat");
                // LOD 链：cube（近）→ sphere（远），流送加载后应按资产名解析
                stream_mesh.lod_asset_names_ = {"cube", "sphere"};
                stream_mesh.lod_max_distances_ = {3.0f, 100.0f};
                ow::scene::saveSceneFile(cell_scene, cell_path);
            }

            ow::asset::AssetManager stream_assets;
            const auto lod_sphere = ow::gfx::Mesh::createSphere(*device, 0.6f, 16, 8);
            stream_assets.add("cube", cube);
            stream_assets.add("sphere", lod_sphere);
            stream_assets.add("cube_mat", material);
            ow::TaskScheduler stream_tasks(2);
            ow::scene::Scene stream_scene;
            // 强制链接 mesh_component.cpp（静态库丢弃未引用 TU 的静态初始化）
            ow::gfx::resolveSceneAssets(stream_scene, stream_assets);
            ow::gfx::SceneStreamer streamer(stream_tasks, stream_scene, stream_assets);
            streamer.addCell({0.0f, 0.0f, 0.0f}, 0.0f, cell_path);
            streamer.update({0.0f, 0.0f, 0.0f}, 10.0f, 20.0f);
            streamer.waitAll();
            check(streamer.stats().entities_ == 1, "流送分块实体加载");
            {
                bool lod_resolved = false;
                stream_scene.forEachEntity(
                    [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                        const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                        if (mesh != nullptr && mesh->lod_meshes_.size() == 2 &&
                            mesh->lod_meshes_[0] != nullptr && mesh->lod_meshes_[1] != nullptr &&
                            mesh->lod_max_distances_.size() == 2) {
                            lod_resolved = true;
                        }
                    });
                check(lod_resolved, "流送加载后 LOD 链按资产名解析");
            }

            const auto render_stream_scene = [&]() {
                device->beginFrame();
                ow::rhi::RenderTarget* stream_targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc stream_pass{};
                stream_pass.color_targets_ = stream_targets;
                stream_pass.depth_target_ = depth_target.get();
                stream_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                            .alpha_ = 1.0f};
                renderer.prepareClusterCulling(device->commandList(), stream_scene, camera);
                device->commandList().beginPass(stream_pass);
                (void)renderer.render(device->commandList(), {256, 256}, stream_scene, camera);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                device->readTexture(*color_target, pixels);
                return pixels;
            };
            const std::vector<std::byte> loaded_pixels = render_stream_scene();
            const auto loaded_center = pixel(128, 128);
            check(loaded_center[0] + loaded_center[1] + loaded_center[2] >
                      corner[0] + corner[1] + corner[2] + 60,
                  "流送实体可见（中心明显亮于背景）");

            streamer.update({1000.0f, 0.0f, 0.0f}, 10.0f, 20.0f);
            streamer.waitAll();
            check(streamer.stats().entities_ == 0, "流送分块卸载");
            (void)render_stream_scene();
            const auto unloaded_center = pixel(128, 128);
            check(std::abs(unloaded_center[0] - corner[0]) < 30 &&
                      std::abs(unloaded_center[2] - corner[2]) < 30,
                  "卸载后中心回到背景色");
            std::printf("[OK] render_smoke 流送：加载中心 R=%d，卸载中心 R=%d\n",
                        loaded_center[0], unloaded_center[0]);
            // Material::emission_ 直接光照：无贴图、无环境光时仍输出自发光颜色
            {
                ow::scene::Scene emissive_scene;
                const auto emissive_mesh = ow::gfx::Mesh::createCube(*device);
                auto emissive_material = std::make_shared<ow::gfx::Material>();
                emissive_material->base_color_ = glm::vec3(0.0f);
                emissive_material->specular_ = 0.0f;
                emissive_material->emission_ = glm::vec3(0.8f, 0.0f, 0.0f);
                const auto emissive_entity = emissive_scene.createEntity();
                emissive_scene.getEntity(emissive_entity)->transform().position_ = {0.0f, 1.0f, 0.0f};
                emissive_scene.getEntity(emissive_entity)
                    ->add<ow::gfx::MeshComponent>(emissive_mesh, emissive_material, "cube",
                                                  "emissive");
                ow::gfx::Camera emissive_camera;
                emissive_camera.setPerspective(45.0f, 0.1f, 100.0f);
                emissive_camera.setAspectRatio(1.0f);
                emissive_camera.setPosition({0.0f, 1.0f, 4.0f});
                emissive_camera.setTarget({0.0f, 1.0f, 0.0f});
                renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
                renderer.setAmbient({0.0f, 0.0f, 0.0f});
                const auto render_emissive = [&]() {
                    device->beginFrame();
                    ow::rhi::RenderTarget* targets[] = {color_target.get()};
                    ow::rhi::RenderPassDesc pass{};
                    pass.color_targets_ = targets;
                    pass.depth_target_ = depth_target.get();
                    pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                         .alpha_ = 1.0f};
                    device->commandList().beginPass(pass);
                    (void)renderer.render(device->commandList(), {256, 256}, emissive_scene,
                                          emissive_camera);
                    device->commandList().endPass();
                    device->endFrame();
                    device->waitIdle();
                    device->readTexture(*color_target, pixels);
                    return pixel(128, 128);
                };
                const auto lit = render_emissive();
                emissive_material->emission_ = glm::vec3(0.0f);
                const auto unlit = render_emissive();
                std::printf("[OK] 材质自发光直接光照：R=%d 关闭后 R=%d\n", lit[0], unlit[0]);
                check(lit[0] > 80 && lit[1] < 30 && lit[2] < 30,
                      "Material::emission_ 进入直接光照");
                check(unlit[0] < 30, "关闭 emission_ 后直接光照归零");
            }
            std::filesystem::remove_all(cell_dir, directory_error);
        }

        // 天空按视线方向采样 equirect：上红下蓝的 1x2 环境，抬头应为红、低头应为蓝
        {
            const float environment_pixels[8] = {1.0f, 0.0f, 0.0f, 1.0f,
                                                 0.0f, 0.0f, 1.0f, 1.0f};
            ow::rhi::TextureDesc environment_desc{};
            environment_desc.size_ = {1, 2};
            environment_desc.format_ = ow::rhi::TextureFormat::Rgba32Float;
            environment_desc.pixels_ =
                std::as_bytes(std::span(environment_pixels, 8));
            environment_desc.generateMipmaps_ = false;
            environment_desc.address_v_ = ow::rhi::SamplerAddressMode::ClampToEdge;
            auto environment =
                std::make_shared<ow::gfx::Texture>(device->createTexture(environment_desc));
            renderer.setEnvironment(environment, environment, nullptr);

            ow::scene::Scene empty_scene;
            const auto sky_color = [&](bool up) {
                ow::gfx::Camera sky_camera;
                sky_camera.setPerspective(90.0f, 0.1f, 100.0f);
                sky_camera.setAspectRatio(1.0f);
                sky_camera.setPosition({0.0f, 0.0f, 0.0f});
                sky_camera.setUp({0.0f, 0.0f, 1.0f});
                sky_camera.setTarget(up ? glm::vec3(0.0f, 1.0f, 0.0f)
                                        : glm::vec3(0.0f, -1.0f, 0.0f));
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                     .alpha_ = 1.0f};
                device->commandList().beginPass(pass);
                (void)renderer.render(device->commandList(), {256, 256}, empty_scene,
                                      sky_camera);
                renderer.drawSky(device->commandList());
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                device->readTexture(*color_target, pixels);
                return pixel(128, 128);
            };
            const auto up = sky_color(true);
            const auto down = sky_color(false);
            check(up[0] > 180 && up[2] < 60, "天空抬头应采样到环境顶部红色");
            check(down[2] > 180 && down[0] < 60, "天空低头应采样到环境底部蓝色");
            std::printf("[OK] render_smoke 天空 HDRI：抬头 R=%d B=%d，低头 R=%d B=%d\n",
                        up[0], up[2], down[0], down[2]);
        }

        // 纹理尺寸上限：默认 2048，128x128 在 64 上限下应降采样到 64x64
        {
            const std::uint32_t saved_limit = ow::gfx::Texture::maxDimension();
            ow::gfx::Texture::setMaxDimension(64);
            std::vector<std::byte> pixels_rgba(128 * 128 * 4, std::byte{255});
            const auto limited = ow::gfx::Texture::create(*device, pixels_rgba, 128, 128, false);
            check(limited->size().width_ == 64 && limited->size().height_ == 64,
                  "纹理尺寸上限未生效");
            ow::gfx::Texture::setMaxDimension(saved_limit);
            std::printf("[OK] render_smoke 纹理上限：128x128 → %ux%u\n",
                        limited->size().width_, limited->size().height_);
        }

        // EXR/半浮点纹理：Rgba16Float 上传 + mip 生成 + 读回
        {
            std::vector<std::byte> half_pixels(8U * 8U * 8U);
            const float source[4] = {0.5f, 0.25f, 1.0f, 1.0f};
            for (std::size_t i = 0; i < 8U * 8U; ++i) {
                for (std::size_t channel = 0; channel < 4U; ++channel) {
                    const std::uint16_t half = ow::gfx::floatToHalf(source[channel]);
                    const std::size_t offset = (i * 4U + channel) * 2U;
                    half_pixels[offset] = static_cast<std::byte>(half & 0xFFU);
                    half_pixels[offset + 1U] = static_cast<std::byte>((half >> 8U) & 0xFFU);
                }
            }
            const auto hdr_texture = ow::gfx::Texture::create(
                *device, half_pixels, 8, 8, false, 8.0f,
                ow::rhi::TextureFormat::Rgba16Float);
            check(hdr_texture->size().width_ == 8 && hdr_texture->size().height_ == 8,
                  "Rgba16Float 纹理尺寸");
            std::vector<std::byte> hdr_readback;
            device->readTexture(hdr_texture->rhiTexture(), hdr_readback);
            check(hdr_readback.size() == 8U * 8U * 8U, "Rgba16Float 读回字节数");
            if (hdr_readback.size() >= 2U) {
                const std::uint16_t half = static_cast<std::uint16_t>(
                    std::to_integer<std::uint16_t>(hdr_readback[0]) |
                    (std::to_integer<std::uint16_t>(hdr_readback[1]) << 8U));
                check(std::abs(ow::gfx::halfToFloat(half) - 0.5f) < 0.01f,
                      "Rgba16Float 读回值正确");
            }
            std::printf("[OK] render_smoke Rgba16Float：8x8 上传/读回\n");
        }

        // 阴影分辨率切换：重建 2x2 图集，再恢复默认
        {
            renderer.setShadowResolution(1024);
            check(renderer.shadowResolution() == 1024, "阴影分辨率未切换");
            renderer.setShadowResolution(2048);
            check(renderer.shadowResolution() == 2048, "阴影分辨率未恢复");
            std::printf("[OK] render_smoke 阴影分辨率：1024 ↔ 2048\n");
        }

        // BC7：CPU 压缩 + 多 mip 上传 + GPU 采样回读
        {
            const auto read_shader = [](const char* file) {
                std::ifstream input(std::format("{}/{}", OW_SHADER_DIR, file),
                                    std::ios::binary | std::ios::ate);
                if (!input) {
                    throw std::runtime_error(std::format("无法读取 {}", file));
                }
                const std::streamsize size = input.tellg();
                input.seekg(0, std::ios::beg);
                std::vector<std::byte> bytes(static_cast<std::size_t>(size));
                input.read(reinterpret_cast<char*>(bytes.data()), size);
                return bytes;
            };
            const std::vector<std::byte> fullscreen_vertex =
                read_shader("fullscreen.vert.spv");
            const std::vector<std::byte> preview_fragment =
                read_shader("bc7_preview.frag.spv");
            ow::rhi::PipelineDesc preview_desc{};
            preview_desc.vertexShader_ = fullscreen_vertex;
            preview_desc.fragmentShader_ = preview_fragment;
            preview_desc.vertexLayout_ = {};
            preview_desc.depthTest_ = false;
            preview_desc.depthWrite_ = false;
            preview_desc.cullBack_ = false;
            preview_desc.texture_ = true;
            preview_desc.pushConstantSize_ = 4;
            preview_desc.pushConstantsToFragment_ = true;
            preview_desc.color_format_ = ow::rhi::RenderTargetFormat::Rgba8Unorm;
            const auto preview_pipeline = device->createPipeline(preview_desc);
            const auto preview_target = device->createRenderTarget(
                {.size_ = {64, 64}, .format_ = ow::rhi::RenderTargetFormat::Rgba8Unorm});

            std::vector<std::byte> source(64U * 64U * 4U);
            const auto set_pixel = [&](std::uint32_t x, std::uint32_t y, std::uint8_t r,
                                       std::uint8_t g, std::uint8_t b) {
                const std::size_t index =
                    (static_cast<std::size_t>(y) * 64U + x) * 4U;
                source[index] = static_cast<std::byte>(r);
                source[index + 1] = static_cast<std::byte>(g);
                source[index + 2] = static_cast<std::byte>(b);
                source[index + 3] = std::byte{255};
            };
            for (std::uint32_t y = 0; y < 64; ++y) {
                for (std::uint32_t x = 0; x < 64; ++x) {
                    if (y < 32) {
                        set_pixel(x, y, 255, 0, 0);  // 上左默认红
                        if (x >= 32) {
                            set_pixel(x, y, 0, 255, 0);  // 上右绿
                        }
                    } else {
                        set_pixel(x, y, 0, 0, 255);  // 下左蓝
                        if (x >= 32) {
                            set_pixel(x, y, 255, 255, 255);  // 下右白
                        }
                    }
                }
            }
            const auto bc7 = ow::gfx::Texture::createCompressed(
                *device, source, 64, 64, false, false);
            const auto render_lod = [&](float lod) {
                device->beginFrame();
                ow::rhi::RenderTarget* targets[] = {preview_target.get()};
                ow::rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                     .alpha_ = 1.0f};
                device->commandList().beginPass(pass);
                device->commandList().bindPipeline(*preview_pipeline);
                device->commandList().bindTexture(bc7->rhiTexture(),
                                                  ow::rhi::TextureSlot::Albedo);
                device->commandList().pushConstants(&lod, sizeof(lod));
                device->commandList().draw(3);
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> output;
                device->readTexture(*preview_target, output);
                return output;
            };
            const auto read_pixel = [](const std::vector<std::byte>& image, std::uint32_t x,
                                       std::uint32_t y) {
                const std::size_t index =
                    (static_cast<std::size_t>(y) * 64U + x) * 4U;
                return std::array<int, 3>{
                    std::to_integer<int>(image[index]),
                    std::to_integer<int>(image[index + 1]),
                    std::to_integer<int>(image[index + 2])};
            };
            const auto base = render_lod(0.0f);
            const auto red = read_pixel(base, 16, 16);
            const auto green = read_pixel(base, 48, 16);
            const auto blue = read_pixel(base, 16, 48);
            const auto white = read_pixel(base, 48, 48);
            check(std::abs(red[0] - 255) < 20 && red[1] < 20 && red[2] < 20,
                  "BC7 左上象限应为红");
            check(green[0] < 20 && std::abs(green[1] - 255) < 20 && green[2] < 20,
                  "BC7 右上象限应为绿");
            check(blue[0] < 20 && blue[1] < 20 && std::abs(blue[2] - 255) < 20,
                  "BC7 左下象限应为蓝");
            check(std::abs(white[0] - 255) < 20 && std::abs(white[1] - 255) < 20 &&
                      std::abs(white[2] - 255) < 20,
                  "BC7 右下象限应为白");
            const auto mip = read_pixel(render_lod(6.0f), 32, 32);
            check(mip[0] > 90 && mip[0] < 165 && mip[1] > 90 && mip[1] < 165 &&
                      mip[2] > 90 && mip[2] < 165,
                  "BC7 最高 mip 应接近灰");
            std::printf("[OK] render_smoke BC7：四象限 %d/%d/%d/%d，最高 mip 灰=%d\n",
                        red[0], green[1], blue[2], white[0], mip[0]);
        }

        // 远景 impostor：距离超过阈值后改画相机朝向 billboard
        {
            const auto saved_sun = renderer.sunColor();
            const float saved_sun_intensity = renderer.sunIntensity();
            const auto saved_ambient = renderer.ambient();
            renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.0f);
            renderer.setAmbient({0.5f, 0.5f, 0.5f});
            ow::scene::Scene impostor_scene;
            const auto impostor_texture =
                ow::gfx::Texture::createSolid(*device, {0.0f, 1.0f, 0.0f, 1.0f}, false);
            auto impostor_material = std::make_shared<ow::gfx::Material>();
            impostor_material->base_color_ = glm::vec3(1.0f);
            impostor_material->alpha_cutoff_ = 0.5f;
            const auto handle = impostor_scene.createEntity();
            auto* entity = impostor_scene.getEntity(handle);
            entity->transform().position_ = {0.0f, 0.0f, 0.0f};
            auto component = ow::gfx::MeshComponent(
                ow::gfx::Mesh::createCube(*device), impostor_material, "cube", "mat");
            component.impostor_texture_ = impostor_texture;
            component.impostor_size_ = {2.0f, 2.0f};
            component.impostor_distance_ = 0.0f;
            entity->add<ow::gfx::MeshComponent>(std::move(component));
            ow::gfx::Camera impostor_camera;
            impostor_camera.setPerspective(45.0f, 0.1f, 100.0f);
            impostor_camera.setAspectRatio(1.0f);
            impostor_camera.setPosition({0.0f, 1.0f, 4.0f});
            impostor_camera.setTarget({0.0f, 1.0f, 0.0f});
            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {256, 256}, impostor_scene,
                                  impostor_camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> image;
            device->readTexture(*color_target, image);
            const std::size_t index = (128 * 256 + 128) * 4;
            const int r = std::to_integer<int>(image[index]);
            const int g = std::to_integer<int>(image[index + 1]);
            const int b = std::to_integer<int>(image[index + 2]);
            check(g > 40 && g > r + 15 && g > b + 15, "远景 impostor 应显示绿色 billboard");
            std::printf("[OK] render_smoke 远景 impostor：中心 RGB=%d/%d/%d\n", r, g, b);
            renderer.setSunColor(saved_sun, saved_sun_intensity);
            renderer.setAmbient(saved_ambient);
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 渲染冒烟异常：%s\n", error.what());
        return 1;
    }

    if (g_failures == 0) {
        std::printf("[OK] render_smoke 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
