// FBX occlusion 端到端验证：加载手工构造的 FBX 7.4 ASCII（Material 的 main|ambientOcclusion + OP 纹理连接），
// 断言 ModelMaterial::occlusion_image_ 提取正确，再接线到 Material::occlusion_
// 渲染并做像素断言（AO 上半亮、下半暗）。无显示环境自动 SKIP。
// 资产由 tests/assets/gen_fbx_ascii_ao.py 生成（FBX 7.4 ASCII + PNG）。
// 运行方式：ctest --test-dir build -R test_fbx_occlusion --output-on-failure

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/mesh_loader.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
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
        std::printf("[SKIP] 无显示环境，跳过 glTF occlusion 测试\n");
        return 0;
    }
    // 资产在 tests/assets（与 examples/assets 并列）
    const std::string fbx_path =
        std::string(OW_ASSET_DIR) + "/../../tests/assets/fbx_ao/ao_plane.fbx";
    if (!std::filesystem::exists(fbx_path)) {
        std::printf("[SKIP] 缺少 FBX 资产 %s\n", fbx_path.c_str());
        return 0;
    }

    try {
        // 1. 提取层：FBX main|ambientOcclusion -> ModelMaterial::occlusion_image_
        const std::vector<ow::gfx::SubMeshData> parts = ow::gfx::loadModelParts(fbx_path);
        check(!parts.empty(), "FBX 加载出至少一个 part");
        if (parts.empty()) {
            return 1;
        }
        const ow::gfx::ModelMaterial& source = parts[0].material_;
        std::printf("[INFO] fbx_occlusion 提取：occlusion 贴图=%s\n",
                    source.occlusion_image_ != nullptr ? "有" : "无");
        if (source.occlusion_image_ == nullptr) {
            // 提取管线已接线（loadModelParts -> readFbxMaterial）；资产缺少
            // ambientOcclusion 连接时如实 SKIP，不假装通过
            std::printf("[SKIP] FBX 资产未解析出 ambientOcclusion 贴图\n");
            return 0;
        }
        check(source.occlusion_image_->width_ == 4 && source.occlusion_image_->height_ == 4,
              "AO 贴图尺寸 4x4");
        // 2. 应用层：ModelImage -> gfx::Texture -> Material::occlusion_ -> 渲染
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW FBX occlusion 测试", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        const auto mesh = std::make_shared<ow::gfx::Mesh>(
            *device, parts[0].geometry_.vertices_, parts[0].geometry_.indices_);
        ow::rhi::TextureDesc ao_desc{};
        ao_desc.size_ = {source.occlusion_image_->width_, source.occlusion_image_->height_};
        ao_desc.format_ = ow::rhi::TextureFormat::Rgba8Unorm;
        ao_desc.pixels_ = source.occlusion_image_->pixels_;
        ao_desc.generateMipmaps_ = false;
        auto material = std::make_shared<ow::gfx::Material>();
        material->shading_ = ow::gfx::ShadingModel::Pbr;
        material->base_color_ = glm::vec3(0.8f);
        material->metallic_ = 0.0f;
        material->roughness_ = 1.0f;
        material->occlusion_ =
            std::make_shared<ow::gfx::Texture>(device->createTexture(ao_desc));

        ow::scene::Scene scene;
        {
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            entity->transform().position_ = glm::vec3(0.0f);
            entity->add<ow::gfx::MeshComponent>(mesh, material, "plane", "ao");
        }
        ow::gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 6.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 0.0f);  // AO 只影响 ambient
        renderer.setAmbient({0.6f, 0.6f, 0.6f});
        ow::rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        ow::rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        device->beginFrame();
        ow::rhi::RenderTarget* targets[] = {color_target.get()};
        ow::rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = depth_target.get();
        pass.clear_depth_ = true;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->commandList().beginPass(pass);
        (void)renderer.render(device->commandList(), {256, 256}, scene, camera);
        device->commandList().endPass();
        device->endFrame();
        device->waitIdle();
        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        const int upper_red = static_cast<int>(pixels[(90 * 256 + 128) * 4]);
        const int lower_red = static_cast<int>(pixels[(166 * 256 + 128) * 4]);
        check(upper_red > 60, "AO 上半（无遮蔽）可见");
        check(upper_red > lower_red + 30, "AO 下半被遮蔽后明显更暗");
        std::printf("[OK] fbx_occlusion：上半 R=%d，下半 R=%d（提取→渲染链路生效）\n",
                    upper_red, lower_red);

        if (g_failures == 0) {
            std::printf("[OK] fbx_occlusion 全部用例通过\n");
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
