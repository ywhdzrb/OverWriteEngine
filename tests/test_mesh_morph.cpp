// 形态键测试：glTF morph target 导入 + Mesh::setMorphWeights 的 CPU/GPU 更新。

#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_loader.hpp>
#include <ow/gfx/morph_animation.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif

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
    using namespace ow;

    // 纯 CPU：glTF morph target 解析
    try {
        const std::vector<gfx::SubMeshData> parts =
            gfx::loadModelParts(std::string(OW_ASSET_DIR) + "/morph_plane.gltf");
        check(parts.size() == 1, "glTF 平面加载");
        if (!parts.empty()) {
            const auto& morphs = parts.front().geometry_.morphs_;
            check(morphs.size() == 1, "解析 1 个形态键");
            if (!morphs.empty()) {
                check(morphs[0].position_deltas_.size() == 3, "形态键顶点数一致");
                check(std::abs(morphs[0].position_deltas_[0].y - 1.0f) < 1e-5f,
                      "形态键顶点 0 的 Y 增量");
                check(std::abs(morphs[0].position_deltas_[1].y) < 1e-5f,
                      "形态键顶点 1 无增量");
            }
        }
        const auto morph_clips =
            gfx::loadGltfMorphClips(std::string(OW_ASSET_DIR) + "/morph_plane.gltf");
        check(morph_clips.size() == 1, "解析 1 条 weights 动画");
        if (!morph_clips.empty()) {
            check(morph_clips[0].name_ == "Grow", "动画名称");
            check(morph_clips[0].node_name_ == "Plane", "动画目标节点");
            check(morph_clips[0].target_count_ == 1, "动画目标数量");
            float weight = -1.0f;
            morph_clips[0].clip_.sample(0.0f, std::span<float>(&weight, 1));
            check(std::abs(weight - 0.0f) < 1e-5f, "weights 动画 t=0");
            morph_clips[0].clip_.sample(0.5f, std::span<float>(&weight, 1));
            check(std::abs(weight - 0.5f) < 1e-5f, "weights 动画 t=0.5 线性插值");
            morph_clips[0].clip_.sample(1.5f, std::span<float>(&weight, 1));
            check(std::abs(weight - 0.5f) < 1e-5f, "weights 动画循环回绕");
        }
    } catch (const std::exception& error) {
        std::printf("[FAIL] glTF 形态键解析异常：%s\n", error.what());
        ++g_failures;
    }

    // 纯 CPU：FBX blend shapes（Blender shape key 导出）
    try {
        const gfx::MeshData fbx = gfx::loadMeshData(std::string(OW_ASSET_DIR) +
                                                    "/morph_shape_keys.fbx");
        check(fbx.morphs_.size() == 2, "FBX 解析 2 个形态键");
        if (fbx.morphs_.size() == 2) {
            check(fbx.morphs_[0].name_ == "Raise", "FBX 形态键 0 名称");
            check(fbx.morphs_[1].name_ == "Pinch", "FBX 形态键 1 名称");
            check(fbx.morphs_[0].channel_ >= 0 && fbx.morphs_[1].channel_ >= 0,
                  "FBX 形态键带通道标记");
            check(std::abs(fbx.morphs_[0].target_weight_ - 1.0f) < 1e-5f &&
                      std::abs(fbx.morphs_[1].target_weight_ - 1.0f) < 1e-5f,
                  "FBX 单 keyframe 通道目标权重为 1");
            check(fbx.morphs_[0].position_deltas_.size() == fbx.vertices_.size(),
                  "FBX 形态键顶点数一致");
            float raise_y = 0.0f;
            for (const glm::vec3& delta : fbx.morphs_[0].position_deltas_) {
                raise_y = std::max(raise_y, std::abs(delta.y));
            }
            check(std::abs(raise_y - 1.0f) < 1e-4f, "FBX Raise 顶点 Y 增量 1");
            float pinch_x = 0.0f;
            for (const glm::vec3& delta : fbx.morphs_[1].position_deltas_) {
                pinch_x = std::max(pinch_x, std::abs(delta.x));
            }
            check(std::abs(pinch_x - 0.5f) < 1e-4f, "FBX Pinch 顶点 X 增量 0.5");
        }
    } catch (const std::exception& error) {
        std::printf("[FAIL] FBX 形态键解析异常：%s\n", error.what());
        ++g_failures;
    }

    // 纯 CPU：骨骼 FBX 的 blend shapes 进入 SkinnedPart
    gfx::SkeletalModel skinned_fbx;
    try {
        skinned_fbx = gfx::loadFbxSkeletalModel(std::string(OW_ASSET_DIR) +
                                                "/morph_skinned.fbx");
        check(!skinned_fbx.parts_.empty(), "骨骼 FBX 加载网格");
        if (!skinned_fbx.parts_.empty()) {
            const gfx::SkinnedPart& part = skinned_fbx.parts_.front();
            check(part.morphs_.size() == 2, "骨骼 FBX 解析 2 个形态键");
            if (part.morphs_.size() == 2) {
                check(part.morphs_[0].name_ == "Raise", "骨骼 FBX 形态键名称");
                // 骨骼网格顶点是绑定空间（不乘节点世界矩阵），增量方向随几何
                // 局部轴；这里平面法线是局部 Z，抬起 1 单位
                float raise_z = 0.0f;
                for (const glm::vec3& delta : part.morphs_[0].position_deltas_) {
                    raise_z = std::max(raise_z, std::abs(delta.z));
                }
                check(std::abs(raise_z - 1.0f) < 1e-4f, "骨骼 FBX Raise Z 增量");
            }
        }
    } catch (const std::exception& error) {
        std::printf("[FAIL] 骨骼 FBX 形态键解析异常：%s\n", error.what());
        ++g_failures;
    }

    // GPU：权重变化后顶点缓冲内容更新
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过形态键 GPU 测试\n");
        return g_failures == 0 ? 0 : 1;
    }
    try {
        gfx::Platform platform;
        gfx::Window window("OW 形态键测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        std::vector<gfx::Vertex> vertices(3);
        vertices[0].position_ = {-1.0f, 0.0f, 0.0f};
        vertices[1].position_ = {1.0f, 0.0f, 0.0f};
        vertices[2].position_ = {0.0f, 1.0f, 0.0f};
        for (gfx::Vertex& vertex : vertices) {
            vertex.normal_ = {0.0f, 0.0f, 1.0f};
        }
        const std::vector<std::uint32_t> indices = {0, 1, 2};
        gfx::MorphTarget target;
        target.name_ = "raise";
        target.position_deltas_ = {glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f),
                                   glm::vec3(0.0f)};
        target.normal_deltas_ = {glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(0.0f)};
        auto mesh = std::make_shared<gfx::Mesh>(
            *device, vertices, indices, std::span<const gfx::MorphTarget>(&target, 1));
        check(mesh->morphTargetCount() == 1, "Mesh 形态键数量");

        mesh->setMorphWeights(std::span<const float>{});
        std::vector<gfx::Vertex> readback(3);
        mesh->vertexBuffer().readRange(std::as_writable_bytes(std::span(readback)), 0);
        check(std::abs(readback[0].position_.y) < 1e-5f, "权重 0 保持基准顶点");

        const float weight = 1.0f;
        mesh->setMorphWeights(std::span<const float>(&weight, 1));
        mesh->vertexBuffer().readRange(std::as_writable_bytes(std::span(readback)), 0);
        check(std::abs(readback[0].position_.y - 1.0f) < 1e-5f,
              "权重 1 后 GPU 顶点 Y +1");
        check(std::abs(readback[1].position_.y) < 1e-5f, "未受影响的顶点保持");
        check(std::abs(mesh->boundsCenter().y - 0.5f) < 1e-5f, "包围盒随形态键更新");

        // 用 glTF 动画采样值驱动权重
        float sampled = 0.0f;
        gfx::loadGltfMorphClips(std::string(OW_ASSET_DIR) + "/morph_plane.gltf")[0]
            .clip_.sample(0.5f, std::span<float>(&sampled, 1));
        mesh->setMorphWeights(std::span<const float>(&sampled, 1));
        mesh->vertexBuffer().readRange(std::as_writable_bytes(std::span(readback)), 0);
        check(std::abs(readback[0].position_.y - 0.5f) < 1e-5f,
              "weights 动画采样驱动 GPU 顶点");

        // 蒙皮网格形态键：顶点布局不同，但同样 CPU 重算 + GPU 更新
        std::vector<gfx::SkinnedVertex> skinned(3);
        for (std::size_t i = 0; i < skinned.size(); ++i) {
            skinned[i].position_ = vertices[i].position_;
            skinned[i].normal_ = vertices[i].normal_;
            skinned[i].uv_ = vertices[i].uv_;
            skinned[i].color_ = vertices[i].color_;
            skinned[i].joints_ = glm::uvec4(0);
            skinned[i].weights_ = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        }
        auto skinned_mesh = std::make_shared<gfx::SkinnedMesh>(
            *device, skinned, indices,
            std::span<const gfx::MorphTarget>(&target, 1));
        check(skinned_mesh->morphTargetCount() == 1, "SkinnedMesh 形态键数量");
        const float skinned_weight = 0.5f;
        skinned_mesh->setMorphWeights(std::span<const float>(&skinned_weight, 1));
        std::vector<gfx::SkinnedVertex> skinned_readback(3);
        skinned_mesh->vertexBuffer().readRange(
            std::as_writable_bytes(std::span(skinned_readback)), 0);
        check(std::abs(skinned_readback[0].position_.y - 0.5f) < 1e-5f,
              "蒙皮网格权重 0.5 后 GPU 顶点 Y +0.5");

        // FBX morpher 多 keyframe 通道：按 target_weight 分段插值
        {
            gfx::MorphTarget half;
            half.name_ = "half";
            half.channel_ = 0;
            half.target_weight_ = 0.5f;
            half.position_deltas_ = {glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f),
                                     glm::vec3(0.0f)};
            gfx::MorphTarget full;
            full.name_ = "full";
            full.channel_ = 0;
            full.target_weight_ = 1.0f;
            full.position_deltas_ = {glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f),
                                     glm::vec3(0.0f)};
            const std::array<gfx::MorphTarget, 2> channel_targets = {half, full};
            auto channel_mesh = std::make_shared<gfx::Mesh>(
                *device, vertices, indices,
                std::span<const gfx::MorphTarget>(channel_targets));
            check(channel_mesh->morphTargetCount() == 2 &&
                      channel_mesh->morphChannelCount() == 1,
                  "通道归一化：两个 keyframe 合并为一个通道");
            std::vector<gfx::Vertex> channel_readback(3);
            const auto read_channel_y = [&] {
                channel_mesh->vertexBuffer().readRange(
                    std::as_writable_bytes(std::span(channel_readback)), 0);
                return channel_readback[0].position_.y;
            };
            float channel_weight = 0.25f;
            channel_mesh->setMorphChannelWeights(
                std::span<const float>(&channel_weight, 1));
            check(std::abs(read_channel_y() - 0.5f) < 1e-5f,
                  "通道权重 0.25：首个形状按 0.5 淡入");
            channel_weight = 0.75f;
            channel_mesh->setMorphChannelWeights(
                std::span<const float>(&channel_weight, 1));
            check(std::abs(read_channel_y() - 1.5f) < 1e-5f,
                  "通道权重 0.75：两个形状各半");
            channel_weight = 1.0f;
            channel_mesh->setMorphChannelWeights(
                std::span<const float>(&channel_weight, 1));
            check(std::abs(read_channel_y() - 2.0f) < 1e-5f,
                  "通道权重 1.0：末端形状");
            channel_weight = 1.5f;
            channel_mesh->setMorphChannelWeights(
                std::span<const float>(&channel_weight, 1));
            check(std::abs(read_channel_y() - 2.0f) < 1e-5f,
                  "通道权重超出轴：夹到末端形状");

            // 独立目标与多 keyframe 通道混合
            gfx::MorphTarget independent;
            independent.name_ = "independent";
            independent.channel_ = -1;
            independent.position_deltas_ = {glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f),
                                           glm::vec3(0.0f)};
            const std::array<gfx::MorphTarget, 3> mixed_targets = {independent, half,
                                                                   full};
            auto mixed_mesh = std::make_shared<gfx::Mesh>(
                *device, vertices, indices,
                std::span<const gfx::MorphTarget>(mixed_targets));
            check(mixed_mesh->morphChannelCount() == 2,
                  "独立目标与通道各占一个通道");
            const float mixed_weights[2] = {0.5f, 0.75f};
            mixed_mesh->setMorphChannelWeights(
                std::span<const float>(mixed_weights, 2));
            std::vector<gfx::Vertex> mixed_readback(3);
            mixed_mesh->vertexBuffer().readRange(
                std::as_writable_bytes(std::span(mixed_readback)), 0);
            check(std::abs(mixed_readback[0].position_.y - 2.0f) < 1e-5f,
                  "独立权重 0.5 + 通道 0.75 混合");

            // 非法输入
            try {
                const float too_many[3] = {0.0f, 0.0f, 0.0f};
                mixed_mesh->setMorphChannelWeights(
                    std::span<const float>(too_many, 3));
                check(false, "通道权重数量超限应抛异常");
            } catch (const std::runtime_error&) {
                check(true, "通道权重数量超限应抛异常");
            }
            try {
                const float nan_weight = std::numeric_limits<float>::quiet_NaN();
                mixed_mesh->setMorphChannelWeights(
                    std::span<const float>(&nan_weight, 1));
                check(false, "非有限通道权重应抛异常");
            } catch (const std::runtime_error&) {
                check(true, "非有限通道权重应抛异常");
            }
        }

        // 骨骼 FBX 的形态键走 SkinnedPart → SkinnedMesh 全链路
        if (!skinned_fbx.parts_.empty() &&
            skinned_fbx.parts_.front().morphs_.size() == 2) {
            auto fbx_mesh = gfx::SkinnedMesh::create(*device, skinned_fbx.parts_.front());
            check(fbx_mesh->morphTargetCount() == 2, "骨骼 FBX SkinnedMesh 形态键数");
            const float fbx_weights[2] = {1.0f, 0.0f};
            fbx_mesh->setMorphWeights(std::span<const float>(fbx_weights, 2));
            std::vector<gfx::SkinnedVertex> fbx_readback(
                skinned_fbx.parts_.front().vertices_.size());
            fbx_mesh->vertexBuffer().readRange(
                std::as_writable_bytes(std::span(fbx_readback)), 0);
            float fbx_raise_z = 0.0f;
            const auto& base_vertices = skinned_fbx.parts_.front().vertices_;
            for (std::size_t i = 0; i < fbx_readback.size(); ++i) {
                fbx_raise_z = std::max(
                    fbx_raise_z,
                    std::abs(fbx_readback[i].position_.z - base_vertices[i].position_.z));
            }
            check(std::abs(fbx_raise_z - 1.0f) < 1e-4f, "骨骼 FBX 形态键 GPU 顶点 Z +1");

            // 单 keyframe 通道：通道权重 0.5 等价目标权重 0.5
            const float fbx_channel[2] = {0.5f, 0.0f};
            fbx_mesh->setMorphChannelWeights(std::span<const float>(fbx_channel, 2));
            fbx_mesh->vertexBuffer().readRange(
                std::as_writable_bytes(std::span(fbx_readback)), 0);
            float channel_raise_z = 0.0f;
            for (std::size_t i = 0; i < fbx_readback.size(); ++i) {
                channel_raise_z = std::max(
                    channel_raise_z,
                    std::abs(fbx_readback[i].position_.z - base_vertices[i].position_.z));
            }
            check(std::abs(channel_raise_z - 0.5f) < 1e-4f,
                  "骨骼 FBX 通道权重 0.5 顶点 Z +0.5");
        }
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
    } catch (const std::exception& error) {
        std::printf("[FAIL] 形态键 GPU 测试异常：%s\n", error.what());
        ++g_failures;
    }

    if (g_failures == 0) {
        std::printf("[OK] 形态键全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
