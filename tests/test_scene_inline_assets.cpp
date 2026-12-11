// 匿名网格/材质序列化测试：无资产名的 MeshComponent 存为内嵌几何+材质参数，
// 加载后用带 Device 的 resolveSceneAssets 重建，并可再次保存。

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/ktx2.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

#include "bc7enc.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过匿名资产序列化测试\n");
        return 0;
    }

    using namespace ow;
    try {
        gfx::Platform platform;
        gfx::Window window("OW 匿名资产测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        std::vector<gfx::Vertex> vertices(3);
        vertices[0].position_ = {-0.5f, 0.0f, 0.0f};
        vertices[1].position_ = {0.5f, 0.0f, 0.0f};
        vertices[2].position_ = {0.0f, 1.0f, 0.0f};
        vertices[0].normal_ = {0.0f, 0.0f, 1.0f};
        vertices[1].normal_ = {0.0f, 0.0f, 1.0f};
        vertices[2].normal_ = {0.0f, 0.0f, 1.0f};
        const std::vector<std::uint32_t> indices = {0, 1, 2};
        auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);

        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = {0.2f, 0.4f, 0.6f};
        material->metallic_ = 0.7f;
        material->roughness_ = 0.25f;
        material->alpha_ = 0.8f;
        material->double_sided_ = true;
        material->emission_ = {1.0f, 2.0f, 3.0f};
        material->shading_ = gfx::ShadingModel::Pbr;
        material->albedo_ =
            gfx::Texture::createSolid(*device, {0.25f, 0.5f, 0.75f, 1.0f}, false);

        scene::Scene scene;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->add<gfx::MeshComponent>(mesh, material);

        const std::string json = scene::saveScene(scene);
        check(json.find("inline_mesh") != std::string::npos, "保存内嵌网格");
        check(json.find("inline_material") != std::string::npos, "保存内嵌材质");
        check(json.find("\"textures\"") != std::string::npos &&
                  json.find("\"pixels\"") != std::string::npos,
              "保存内嵌纹理像素");

        scene::Scene loaded;
        scene::loadScene(loaded, json);
        bool embedded_found = false;
        loaded.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& node) {
            const auto* component = node.get<gfx::MeshComponent>();
            if (component != nullptr && component->embedded_.has_value()) {
                embedded_found = component->mesh_ == nullptr &&
                                 component->embedded_->base_.vertices_.size() == 3 &&
                                 component->embedded_->base_.indices_.size() == 3 &&
                                 component->embedded_->has_material_;
            }
        });
        check(embedded_found, "加载后保留内嵌数据");

        asset::AssetManager assets;
        gfx::resolveSceneAssets(loaded, assets, *device);
        bool rebuilt = false;
        loaded.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& node) {
            const auto* component = node.get<gfx::MeshComponent>();
            if (component == nullptr || component->mesh_ == nullptr ||
                component->material_ == nullptr) {
                return;
            }
            rebuilt = component->mesh_->cpuVertices().size() == 3 &&
                      component->mesh_->cpuIndices().size() == 3 &&
                      std::abs(component->material_->base_color_.x - 0.2f) < 1e-5f &&
                      std::abs(component->material_->metallic_ - 0.7f) < 1e-5f &&
                      std::abs(component->material_->roughness_ - 0.25f) < 1e-5f &&
                      std::abs(component->material_->alpha_ - 0.8f) < 1e-5f &&
                      component->material_->double_sided_ &&
                      std::abs(component->material_->emission_.y - 2.0f) < 1e-5f &&
                      component->material_->shading_ == gfx::ShadingModel::Pbr &&
                      component->material_->albedo_ != nullptr &&
                      component->material_->albedo_->cpuImage() != nullptr &&
                      component->material_->albedo_->cpuImage()->width_ == 1 &&
                      std::to_integer<int>(
                          component->material_->albedo_->cpuImage()->pixels_[0]) == 64 &&
                      std::to_integer<int>(
                          component->material_->albedo_->cpuImage()->pixels_[1]) == 128;
        });
        check(rebuilt, "带 Device 的 resolve 重建匿名网格/材质");

        const std::string json2 = scene::saveScene(loaded);
        check(json2.find("inline_mesh") != std::string::npos,
              "重建后再次保存仍内嵌");

        // 匿名子网格 + 顶层/子网格 LOD 链
        std::vector<gfx::Vertex> quad(4);
        quad[0].position_ = {-1.0f, 0.0f, -1.0f};
        quad[1].position_ = {1.0f, 0.0f, -1.0f};
        quad[2].position_ = {1.0f, 0.0f, 1.0f};
        quad[3].position_ = {-1.0f, 0.0f, 1.0f};
        const std::vector<std::uint32_t> quad_indices = {0, 1, 2, 0, 2, 3};
        auto sub_mesh = std::make_shared<gfx::Mesh>(*device, quad, quad_indices);
        auto lod_mesh0 = std::make_shared<gfx::Mesh>(*device, quad, quad_indices);
        auto lod_mesh1 = std::make_shared<gfx::Mesh>(*device, quad, quad_indices);
        auto sub_material = std::make_shared<gfx::Material>();
        sub_material->base_color_ = {0.9f, 0.1f, 0.1f};
        sub_material->roughness_ = 0.5f;
        sub_material->albedo_ =
            gfx::Texture::createSolid(*device, {0.1f, 0.8f, 0.2f, 1.0f}, false);

        scene::Scene sub_scene;
        const auto sub_entity = sub_scene.createEntity();
        gfx::MeshComponent& sub_component =
            sub_scene.getEntity(sub_entity)->add<gfx::MeshComponent>();
        sub_component.mesh_ = sub_mesh;
        sub_component.material_ = sub_material;
        gfx::MeshComponent::SubMesh submesh;
        submesh.mesh_ = sub_mesh;
        submesh.material_ = sub_material;
        submesh.lod_meshes_ = {lod_mesh0, lod_mesh1};
        submesh.lod_max_distances_ = {10.0f, 20.0f};
        sub_component.submeshes_.push_back(submesh);
        sub_component.lod_meshes_ = {lod_mesh0, lod_mesh1};
        sub_component.lod_max_distances_ = {15.0f, 30.0f};

        const std::string sub_json = scene::saveScene(sub_scene);
        check(sub_json.find("inline_submeshes") != std::string::npos ||
                  sub_json.find("\"submeshes\"") != std::string::npos,
              "匿名子网格写入子网格列表");
        check(sub_json.find("inline_lods") != std::string::npos,
              "匿名 LOD 链写入 inline_lods");

        scene::Scene sub_loaded;
        scene::loadScene(sub_loaded, sub_json);
        asset::AssetManager sub_assets;
        gfx::resolveSceneAssets(sub_loaded, sub_assets, *device);
        bool sub_rebuilt = false;
        sub_loaded.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& node) {
            const auto* component = node.get<gfx::MeshComponent>();
            if (component == nullptr) {
                return;
            }
            if (component->submeshes_.size() != 1 || component->lod_meshes_.size() != 2 ||
                component->submeshes_.front().mesh_ == nullptr ||
                component->submeshes_.front().material_ == nullptr ||
                component->submeshes_.front().lod_meshes_.size() != 2) {
                return;
            }
            sub_rebuilt =
                component->submeshes_.front().mesh_->cpuVertices().size() == 4 &&
                component->submeshes_.front().lod_meshes_[0] != nullptr &&
                component->submeshes_.front().lod_max_distances_.size() == 2 &&
                component->lod_meshes_[1] != nullptr &&
                component->lod_max_distances_.size() == 2 &&
                component->submeshes_.front().material_->albedo_ != nullptr &&
                component->submeshes_.front().material_->albedo_->cpuImage() != nullptr &&
                std::to_integer<int>(component->submeshes_.front()
                                         .material_->albedo_->cpuImage()
                                         ->pixels_[0]) == 26;
        });
        check(sub_rebuilt, "匿名子网格与 LOD 链重建");

        // 文件加载的 PNG 纹理（Texture::load -> create）也保留 CPU 像素
        auto loaded_material = std::make_shared<gfx::Material>();
        loaded_material->albedo_ =
            gfx::Texture::load(*device, std::string(OW_ASSET_DIR) + "/brick.png");
        scene::Scene texture_scene;
        const auto texture_entity = texture_scene.createEntity();
        texture_scene.getEntity(texture_entity)
            ->add<gfx::MeshComponent>(sub_mesh, loaded_material);
        const std::string texture_json = scene::saveScene(texture_scene);
        check(texture_json.find("pixels") != std::string::npos,
              "加载纹理写入内嵌像素");
        scene::Scene texture_loaded;
        scene::loadScene(texture_loaded, texture_json);
        asset::AssetManager texture_assets;
        gfx::resolveSceneAssets(texture_loaded, texture_assets, *device);
        bool texture_rebuilt = false;
        texture_loaded.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& node) {
            const auto* component = node.get<gfx::MeshComponent>();
            if (component != nullptr && component->material_ != nullptr &&
                component->material_->albedo_ != nullptr &&
                component->material_->albedo_->cpuImage() != nullptr &&
                component->material_->albedo_->cpuImage()->width_ > 0) {
                texture_rebuilt = true;
            }
        });
        check(texture_rebuilt, "加载纹理重建并保留 CPU 像素");

        // KTX2 BC7 匿名纹理：保存原始层级，resolve 用原格式重建
        bc7enc_compress_block_init();
        std::array<unsigned char, 64> rgba{};
        for (std::size_t i = 0; i < 16; ++i) {
            rgba[i * 4 + 0] = 255;
            rgba[i * 4 + 3] = 255;
        }
        bc7enc_compress_block_params params{};
        bc7enc_compress_block_params_init(&params);
        std::array<std::byte, 16> block{};
        (void)bc7enc_compress_block(block.data(), rgba.data(), &params);
        gfx::Ktx2Image ktx2;
        ktx2.format_ = rhi::TextureFormat::Bc7Unorm;
        ktx2.width_ = 4;
        ktx2.height_ = 4;
        gfx::Ktx2Level ktx2_level;
        ktx2_level.width_ = 4;
        ktx2_level.height_ = 4;
        ktx2_level.data_.assign(block.begin(), block.end());
        ktx2.levels_.push_back(std::move(ktx2_level));
        const std::filesystem::path ktx2_path =
            std::filesystem::temp_directory_path() /
            ("ow_inline_" + std::to_string(::getpid()) + ".ktx2");
        {
            const std::vector<std::byte> bytes = gfx::encodeKtx2(ktx2);
            std::ofstream stream(ktx2_path, std::ios::binary | std::ios::trunc);
            stream.write(reinterpret_cast<const char*>(bytes.data()),
                         static_cast<std::streamsize>(bytes.size()));
        }
        auto ktx2_material = std::make_shared<gfx::Material>();
        ktx2_material->albedo_ = gfx::Texture::load(*device, ktx2_path.string());
        scene::Scene ktx2_scene;
        const auto ktx2_entity = ktx2_scene.createEntity();
        ktx2_scene.getEntity(ktx2_entity)
            ->add<gfx::MeshComponent>(sub_mesh, ktx2_material);
        const std::string ktx2_json = scene::saveScene(ktx2_scene);
        check(ktx2_json.find("\"ktx2\"") != std::string::npos,
              "KTX2 纹理写入原始层级");
        scene::Scene ktx2_loaded;
        scene::loadScene(ktx2_loaded, ktx2_json);
        asset::AssetManager ktx2_assets;
        gfx::resolveSceneAssets(ktx2_loaded, ktx2_assets, *device);
        bool ktx2_rebuilt = false;
        ktx2_loaded.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& node) {
            const auto* component = node.get<gfx::MeshComponent>();
            if (component != nullptr && component->material_ != nullptr &&
                component->material_->albedo_ != nullptr &&
                component->material_->albedo_->encodedKtx2() != nullptr &&
                component->material_->albedo_->encodedKtx2()->format_ ==
                    rhi::TextureFormat::Bc7Unorm &&
                component->material_->albedo_->encodedKtx2()->levels_.size() == 1 &&
                component->material_->albedo_->size().width_ == 4) {
                ktx2_rebuilt = true;
            }
        });
        check(ktx2_rebuilt, "KTX2 BC7 纹理重建并保留原始格式");
        std::filesystem::remove(ktx2_path);
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] 匿名资产序列化全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[FAIL] 匿名资产序列化异常：%s\n", error.what());
        return 1;
    }
}
