// FBX emissive 提取与应用层验证：加载 Blender 生成的带 emission 材质的 FBX，
// 断言 ModelMaterial::emissive_color_ 提取正确，再按应用层方式（ModelImage/颜色
// -> gfx::Material::emissive_）渲染并做像素断言。无显示环境自动 SKIP。
// 资产由 tests/assets/gen_emissive.py 生成（见文件头注释），或运行时缺失则 SKIP。
// 运行方式：ctest --test-dir build -R test_fbx_emissive --output-on-failure

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/skinned_model.hpp>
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

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

const std::string kAssetPath = std::string(OW_ASSET_DIR) + "/models/emissive_skinned.fbx";

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 FBX emissive 测试\n");
        return 0;
    }
    if (!std::filesystem::exists(kAssetPath)) {
        std::printf("[SKIP] 缺少测试资产 %s（用 Blender 脚本生成）\n", kAssetPath.c_str());
        return 0;
    }

    try {
        // 1. 提取层：加载骨骼模型（FBX 静态网格也可作为单 part 模型）
        const auto model = std::make_shared<ow::gfx::SkeletalModel>(
            ow::gfx::loadSkeletalModel(kAssetPath));
        check(!model->parts_.empty(), "FBX 加载出至少一个 part");
        if (model->parts_.empty()) {
            std::fprintf(stderr, "[FAIL] 无 part，无法继续\n");
            return 1;
        }
        const ow::gfx::ModelMaterial& source_material = model->parts_[0].material_;
        std::printf("[INFO] fbx_emissive 提取：emissive=(%.2f,%.2f,%.2f) 贴图=%s\n",
                    source_material.emissive_color_.r, source_material.emissive_color_.g,
                    source_material.emissive_color_.b,
                    source_material.emissive_image_ != nullptr ? "有" : "无");
        check(source_material.emissive_color_.r > 0.2f, "FBX emission 颜色提取（红色通道）");
        check(source_material.emissive_color_.g < 0.3f, "FBX emission 颜色提取（绿色克制）");

        // 2. 应用层：把 emissive 颜色/贴图接到 gfx::Material（model_viewer 同款流程）
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW FBX emissive 测试", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        const auto skinned_mesh =
            ow::gfx::SkinnedMesh::create(*device, model->parts_[0]);
        auto material = std::make_shared<ow::gfx::Material>();
        material->shading_ = ow::gfx::ShadingModel::Pbr;
        material->base_color_ = glm::vec3(source_material.base_color_);
        // emissive：有贴图用贴图，否则用提取的颜色（应用层接线路径）
        if (source_material.emissive_image_ != nullptr) {
            ow::rhi::TextureDesc desc{};
            desc.size_ = {source_material.emissive_image_->width_,
                          source_material.emissive_image_->height_};
            desc.format_ = ow::rhi::TextureFormat::Rgba8Srgb;
            desc.pixels_ = source_material.emissive_image_->pixels_;
            desc.generateMipmaps_ = true;
            material->emissive_ = std::make_shared<ow::gfx::Texture>(
                device->createTexture(desc));
        } else {
            material->emissive_ = ow::gfx::Texture::createSolid(
                *device,
                glm::vec4(source_material.emissive_color_, 1.0f));
        }

        ow::scene::Scene scene;
        {
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            entity->transform().position_ = glm::vec3(0.0f);
            auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
            component.mesh_ = skinned_mesh;
            component.model_ = model;
            component.material_ = material;
        }
        ow::gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 4.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 0.0f);  // 关太阳
        renderer.setAmbient({0.0f, 0.0f, 0.0f});          // 关环境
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
        const std::size_t center = (128 * 256 + 128) * 4;
        const int center_red = static_cast<int>(pixels[center]);
        check(center_red > 100, "emissive 材质在无光照下仍亮（FBX 提取颜色经应用层生效）");
        std::printf("[OK] fbx_emissive：无光照中心 R=%d（emissive 生效）\n", center_red);

        if (g_failures == 0) {
            std::printf("[OK] fbx_emissive 全部用例通过\n");
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
