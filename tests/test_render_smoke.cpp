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
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/anim/animator.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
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
                        device->commandList().beginPass(pbr_pass);
                        (void)renderer.render(device->commandList(), {256, 256}, pbr_scene,
                                              pbr_camera);
                        device->commandList().endPass();
                        device->endFrame();
                        device->waitIdle();
                        device->readTexture(*color_target, pixels);
                    };

                    render_pbr(false);
                    std::vector<std::byte> without_normal = pixels;
                    render_pbr(true);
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
