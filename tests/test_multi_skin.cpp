// 多 skin 骨骼模型测试：两个 skin 的骨架/网格分组、part.skin_index_、
// 单 skin 兼容字段与 FBX 单 skin 兜底。纯 CPU。

#include <ow/gfx/skinned_model.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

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
    using ow::gfx::SkeletalModel;

    try {
        // 1. 多 skin glTF：两个独立骨架、两块网格
        const SkeletalModel model = ow::gfx::loadSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/multi_skin_quads.gltf");
        check(model.skins_.size() == 2, "两个 skin");
        check(model.skins_[0].skeleton_.boneCount() == 1, "skin0 单关节");
        check(model.skins_[1].skeleton_.boneCount() == 2, "skin1 双关节");
        check(model.skins_[1].skeleton_.bone(0).name_ == "jointB0" &&
                  model.skins_[1].skeleton_.bone(1).name_ == "jointB1",
              "skin1 骨骼名字与拓扑");
        check(model.skins_[1].skeleton_.bone(1).rest_translation_.y == 2.0f,
              "skin1 子关节 rest 平移");
        check(model.skeleton_.boneCount() == model.skins_[0].skeleton_.boneCount(),
              "主骨架兼容字段指向 skin0");
        check(model.parts_.size() == 2, "两个网格块");

        bool has_skin0 = false;
        bool has_skin1 = false;
        bool joints_in_range = true;
        for (const auto& part : model.parts_) {
            if (part.skin_index_ == 0) {
                has_skin0 = true;
                for (const auto& vertex : part.vertices_) {
                    joints_in_range = joints_in_range && vertex.joints_.x < 1U;
                }
            } else if (part.skin_index_ == 1) {
                has_skin1 = true;
                for (const auto& vertex : part.vertices_) {
                    joints_in_range = joints_in_range && vertex.joints_.x < 2U &&
                                      vertex.joints_.y < 2U;
                }
            }
        }
        check(has_skin0 && has_skin1, "网格块覆盖两个 skin");
        check(joints_in_range, "顶点关节索引落在所属 skin 范围内");
        check(model.clips_.empty(), "多 skin 资产无动画");

        // 2. 单 skin glTF：skins_ 只有一项，兼容字段一致
        const SkeletalModel single = ow::gfx::loadSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/AnimatedQuad.gltf");
        check(single.skins_.size() == 1, "单 skin 模型一项 skins_");
        check(single.skins_[0].skeleton_.boneCount() == single.skeleton_.boneCount(),
              "单 skin 骨架一致");
        check(single.skins_[0].clips_.size() == single.clips_.size() &&
                  !single.clips_.empty(),
              "单 skin 动画一致");
        bool parts_skin0 = true;
        for (const auto& part : single.parts_) {
            parts_skin0 = parts_skin0 && part.skin_index_ == 0;
        }
        check(parts_skin0, "单 skin 网格块 skin_index 为 0");

        // 3. 骨骼 glTF 材质贴图（base color）
        const SkeletalModel textured = ow::gfx::loadSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/skinned_texture_quad.gltf");
        check(textured.parts_.size() == 1, "贴图骨骼模型网格块");
        if (textured.parts_.size() == 1) {
            const auto& material = textured.parts_[0].material_;
            check(material.albedo_image_ != nullptr, "base color 贴图已加载");
            if (material.albedo_image_ != nullptr) {
                check(material.albedo_image_->width_ == 4 &&
                          material.albedo_image_->height_ == 4,
                      "贴图尺寸 4x4");
                const auto& pixels = material.albedo_image_->pixels_;
                check(pixels.size() >= 4 &&
                          std::to_integer<int>(pixels[0]) == 200 &&
                          std::to_integer<int>(pixels[1]) == 100 &&
                          std::to_integer<int>(pixels[2]) == 50 &&
                          std::to_integer<int>(pixels[3]) == 255,
                      "贴图像素颜色");
            }
        }
        bool no_texture = model.parts_.size() == 2;
        for (const auto& part : model.parts_) {
            no_texture = no_texture && part.material_.albedo_image_ == nullptr;
        }
        check(no_texture, "无贴图资产 material 贴图为空");

        // 4. 缺失贴图：不阻断模型加载，对应贴图为空
        const SkeletalModel missing = ow::gfx::loadSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/skinned_texture_missing.gltf");
        check(missing.parts_.size() == 1 &&
                  missing.parts_[0].material_.albedo_image_ == nullptr,
              "缺失贴图不阻断模型加载");

        // 5. FBX：单 skin 兜底
        const SkeletalModel fbx = ow::gfx::loadSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx");
        check(fbx.skins_.size() == 1, "FBX 单 skin");
        check(fbx.skins_[0].skeleton_.boneCount() == fbx.skeleton_.boneCount(),
              "FBX 兼容骨架一致");

        // 6. 缺失文件抛异常
        bool threw = false;
        try {
            (void)ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) +
                                            "/models/does_not_exist.gltf");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "缺失模型抛异常");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 加载异常：%s\n", error.what());
        return 1;
    }

    if (g_failures == 0) {
        std::printf("[OK] 多 skin：分组/关节范围/单 skin 兼容/FBX 兜底\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
