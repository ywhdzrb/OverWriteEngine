// glTF 材质贴图提取测试：baseColor / normal / metallicRoughness / occlusion /
// emissive 五张贴图都必须被 read_material 读入，emissiveStrength 折叠进颜色因子。
// 纯 CPU 测试，不创建窗口。

#include <ow/gfx/mesh_loader.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <vector>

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

int pixel(const ow::gfx::ModelImage& image, int channel) {
    return std::to_integer<int>(image.pixels_[static_cast<std::size_t>(channel)]);
}

} // namespace

int main() {
    const std::filesystem::path path =
        std::filesystem::path(OW_ASSET_DIR) / "material_maps_plane.gltf";
    try {
        const std::vector<ow::gfx::SubMeshData> parts = ow::gfx::loadModelParts(path.string());
        check(parts.size() == 1, "应加载 1 个子网格");
        if (parts.size() != 1) {
            return 1;
        }
        const ow::gfx::SubMeshData& part = parts.front();
        const ow::gfx::ModelMaterial& material = part.material_;
        check(part.geometry_.vertices_.size() == 4 && part.geometry_.indices_.size() == 6,
              "平面几何数量错误");
        check(material.name_ == "MaterialMaps", "材质名错误");
        check(material.base_color_ == glm::vec4(0.8f, 0.7f, 0.6f, 0.5f), "baseColorFactor 错误");
        check(material.metallic_ == 0.6f && material.roughness_ == 0.4f,
              "metallic/roughness 因子错误");
        check(material.emissive_color_ == glm::vec3(1.0f, 0.5f, 1.5f),
              "emissiveFactor × emissiveStrength 错误");

        check(material.albedo_image_ != nullptr, "baseColor 贴图缺失");
        check(material.normal_image_ != nullptr, "normal 贴图缺失");
        check(material.metallic_roughness_image_ != nullptr, "metallicRoughness 贴图缺失");
        check(material.occlusion_image_ != nullptr, "occlusion 贴图缺失");
        check(material.emissive_image_ != nullptr, "emissive 贴图缺失");

        if (material.albedo_image_ != nullptr) {
            check(material.albedo_image_->width_ == 4 && material.albedo_image_->height_ == 4,
                  "baseColor 尺寸错误");
            check(pixel(*material.albedo_image_, 0) == 200 &&
                      pixel(*material.albedo_image_, 1) == 100 &&
                      pixel(*material.albedo_image_, 2) == 50 &&
                      pixel(*material.albedo_image_, 3) == 128,
                  "baseColor 像素错误");
        }
        if (material.normal_image_ != nullptr) {
            check(pixel(*material.normal_image_, 0) == 128 &&
                      pixel(*material.normal_image_, 1) == 128 &&
                      pixel(*material.normal_image_, 2) == 255,
                  "normal 像素错误");
        }
        if (material.metallic_roughness_image_ != nullptr) {
            check(pixel(*material.metallic_roughness_image_, 0) == 51 &&
                      pixel(*material.metallic_roughness_image_, 1) == 102 &&
                      pixel(*material.metallic_roughness_image_, 2) == 204,
                  "ORM 通道顺序错误（R=AO G=roughness B=metallic）");
        }
        if (material.occlusion_image_ != nullptr) {
            check(pixel(*material.occlusion_image_, 0) == 64, "occlusion 像素错误");
        }
        if (material.emissive_image_ != nullptr) {
            check(pixel(*material.emissive_image_, 0) == 10 &&
                      pixel(*material.emissive_image_, 1) == 20 &&
                      pixel(*material.emissive_image_, 2) == 30,
                  "emissive 像素错误");
        }

        if (g_failures == 0) {
            std::printf("[OK] glTF 材质贴图：baseColor/normal/ORM/AO/emissive 全部读入\n");
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 加载 glTF 失败：%s\n", error.what());
        return 1;
    }
    return g_failures == 0 ? 0 : 1;
}
