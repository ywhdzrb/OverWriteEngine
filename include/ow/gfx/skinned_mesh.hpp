// 蒙皮网格 GPU 资源与场景组件。
// 职责：SkinnedMesh 上传带骨骼权重的顶点/索引；SkinnedMeshComponent 把网格、骨架、
//       动画状态与材质绑到一个实体上，供 Renderer 做 GPU 蒙皮绘制。
// 依赖：SkinnedVertex（skinned_model.hpp）、anim 核心、RHI。
// 线程安全：资源创建限主线程；组件数据由逻辑层单线程更新，Renderer 只读。
// 用法：
//   auto model = loadSkeletalModel("Fox.glb");
//   auto mesh = SkinnedMesh::create(device, model.parts_[0]);
//   auto animator = std::make_shared<anim::Animator>();
//   animator->play(&model.clips_[0], 0.0f);
//   entity.add<SkinnedMeshComponent>(SkinnedMeshComponent{mesh, 共享 model, animator, 材质});

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "ow/anim/animator.hpp"
#include "ow/anim/skeleton.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/skinned_model.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/scene/scene.hpp"

namespace ow::gfx {

class SkinnedMesh {
public:
    SkinnedMesh(rhi::Device& device, std::span<const SkinnedVertex> vertices,
                std::span<const std::uint32_t> indices);
    SkinnedMesh(rhi::Device& device, std::span<const SkinnedVertex> vertices,
                std::span<const std::uint32_t> indices,
                std::span<const MorphTarget> morphs);
    ~SkinnedMesh();
    SkinnedMesh(const SkinnedMesh&) = delete;
    SkinnedMesh& operator=(const SkinnedMesh&) = delete;
    SkinnedMesh(SkinnedMesh&&) = delete;
    SkinnedMesh& operator=(SkinnedMesh&&) = delete;

    [[nodiscard]] static std::shared_ptr<SkinnedMesh> create(rhi::Device& device,
                                                             const SkinnedPart& part);

    [[nodiscard]] rhi::Buffer& vertexBuffer() noexcept;
    [[nodiscard]] rhi::Buffer& indexBuffer() noexcept;
    [[nodiscard]] std::uint32_t indexCount() const noexcept;
    [[nodiscard]] const glm::vec3& boundsCenter() const noexcept;
    [[nodiscard]] float boundsRadius() const noexcept;
    // 形态键：权重变化后 CPU 重算位置/法线并更新动态顶点缓冲
    void setMorphWeights(std::span<const float> weights);
    // 通道权重：多 keyframe 通道按 target_weight 插值（见 Mesh::setMorphChannelWeights）
    void setMorphChannelWeights(std::span<const float> weights);
    [[nodiscard]] std::size_t morphTargetCount() const noexcept {
        return morph_targets_.size();
    }
    [[nodiscard]] std::size_t morphChannelCount() const noexcept {
        return morph_channels_.size();
    }
    [[nodiscard]] std::span<const float> morphWeights() const noexcept {
        return morph_weights_;
    }

private:
    std::unique_ptr<rhi::Buffer> vertex_buffer_;
    std::unique_ptr<rhi::Buffer> index_buffer_;
    std::uint32_t index_count_ = 0;
    glm::vec3 bounds_center_{0.0f};
    float bounds_radius_ = 0.0f;
    std::vector<SkinnedVertex> base_vertices_;
    std::vector<MorphTarget> morph_targets_;
    std::vector<std::vector<std::uint32_t>> morph_channels_;
    std::vector<float> morph_weights_;

    void applyMorphWeights();
};

// 场景组件：蒙皮实例。animator 为空时渲染骨骼 rest 姿态。
// model_ 必须比 mesh/animator 活得久（共享指针保证）。
struct SkinnedMeshComponent final : scene::Component {
    std::shared_ptr<SkinnedMesh> mesh_;
    std::shared_ptr<const SkeletalModel> model_;
    std::shared_ptr<anim::Animator> animator_;
    std::shared_ptr<Material> material_;
    // 该组件使用 SkeletalModel::skins_ 中的哪个 skin（多 skin 资产）
    std::uint32_t skin_index_ = 0;
    // 外部合成姿态（状态机/遮罩叠加等），优先级高于 animator_；生命周期由调用方保证
    const anim::Pose* pose_override_ = nullptr;
    // 渲染缓存：无动画时的静止姿态（Renderer 首次绘制时按骨骼 rest TRS 填充）；
    // rest_pose_skin_ 记录缓存对应的 skin，运行期切换 skin_index_ 时重算
    mutable anim::Pose rest_pose_;
    mutable std::uint32_t rest_pose_skin_ = 0xFFFFFFFFU;
};

} // namespace ow::gfx
