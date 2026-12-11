// 形态键测试：glTF morph target 导入 + Mesh::setMorphWeights 的 CPU/GPU 更新。

#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_loader.hpp>
#include <ow/gfx/morph_animation.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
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
