// MMD 资产导入：PMX 模型与 VMD 动作解析，转换为引擎骨骼/形态键数据。
// 职责：
//   - parsePmx/parseVmd 解析二进制格式（纯 CPU，不依赖 GPU）
//   - buildSkeletalModel 把 PMX 顶点/材质/骨骼/顶点形态键翻译成
//     gfx::SkeletalModel（按材质拆 part、骨架拓扑排序、坐标镜像）
//   - buildAnimationClip/buildMorphClip 把 VMD 骨骼/形态键轨道翻译成
//     anim::AnimationClip 与 anim::MorphClip
// 设计限制：
//   - 蒙皮权重支持 BDEF1/BDEF2/BDEF4/QDEF，SDEF 按 BDEF2 处理（球体参数
//     不参与引擎蒙皮）；IK/物理刚体/关节不导入
//   - 顶点形态键以外（骨骼/材质/UV/翻转/冲击）的形态键跳过
//   - VMD 贝塞尔插值曲线忽略，按线性采样；固定 30fps
//   - 坐标从 MMD 左手系镜像到引擎右手系：position/normal/translation 的
//     z 取反，旋转四元数的 z 分量取反
// 线程安全：解析与构建只使用局部状态，可并发调用。

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "ow/anim/clip.hpp"
#include "ow/anim/morph_clip.hpp"
#include "ow/anim/skeleton.hpp"
#include "ow/gfx/skinned_model.hpp"

namespace ow::mmd {

// 顶点蒙皮权重：最多 4 骨骼（MMD 的 QDEF/BDEF4 上限一致）
struct PmxSkinWeight {
    std::uint32_t bones_[4] = {0, 0, 0, 0};
    float weights_[4] = {1.0f, 0.0f, 0.0f, 0.0f};
};

struct PmxVertex {
    glm::vec3 position_{0.0f};
    glm::vec3 normal_{0.0f, 1.0f, 0.0f};
    glm::vec2 uv_{0.0f};
    PmxSkinWeight skin_;
};

struct PmxMaterial {
    std::string name_;
    glm::vec4 diffuse_{1.0f};
    glm::vec3 specular_{0.0f};
    float specular_strength_ = 0.0f;
    glm::vec3 ambient_{0.0f};
    bool double_sided_ = false;
    // MMD 描边（edge）：颜色与模型单位下的宽度（常见 1.0）
    glm::vec4 edge_color_{0.0f, 0.0f, 0.0f, 1.0f};
    float edge_size_ = 1.0f;
    // 纹理索引（texture_paths_ 下标）；0xFFFFFFFF = 无纹理
    std::uint32_t texture_index_ = 0xFFFFFFFFu;
    std::uint32_t sphere_texture_index_ = 0xFFFFFFFFu;
    std::uint8_t sphere_mode_ = 0;
    // 该材质覆盖的索引数量（= 三角形数 * 3）
    std::int32_t surface_count_ = 0;
};

struct PmxBone {
    std::string name_;
    // 绑定姿势世界位置（MMD 原始坐标，未镜像/未缩放）
    glm::vec3 position_{0.0f};
    std::int32_t parent_ = -1;
};

struct PmxVertexMorph {
    std::string name_;
    std::vector<std::pair<std::uint32_t, glm::vec3>> offsets_;
};

struct PmxModel {
    std::vector<PmxVertex> vertices_;
    std::vector<std::uint32_t> indices_;
    std::vector<std::string> texture_paths_;
    std::vector<PmxMaterial> materials_;
    std::vector<PmxBone> bones_;
    std::vector<PmxVertexMorph> vertex_morphs_;
};

// 解析 PMX 2.0/2.1；数据损坏/越界抛 std::runtime_error。
[[nodiscard]] PmxModel parsePmx(std::span<const std::byte> bytes);
[[nodiscard]] PmxModel loadPmxFile(std::string_view path);

// VMD 骨骼/形态键关键帧（名称已从 Shift-JIS 转为 UTF-8）
struct VmdBoneKey {
    std::string bone_name_;
    std::uint32_t frame_ = 0;
    glm::vec3 position_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
};

struct VmdMorphKey {
    std::string morph_name_;
    std::uint32_t frame_ = 0;
    float weight_ = 0.0f;
};

struct VmdMotion {
    std::vector<VmdBoneKey> bone_keys_;
    std::vector<VmdMorphKey> morph_keys_;
};

// 解析 VMD 动作；头部不符或数据越界抛 std::runtime_error。
[[nodiscard]] VmdMotion parseVmd(std::span<const std::byte> bytes);
[[nodiscard]] VmdMotion loadVmdFile(std::string_view path);

// VMD 固定 30fps
inline constexpr float kVmdFps = 30.0f;

struct BuildOptions {
    // MMD 单位到米的比例（典型模型 20 单位高约 1.6m）
    float scale_ = 0.08f;
};

// PMX → 引擎骨骼模型：
//   - position/normal 镜像（z 取反）并乘 scale
//   - 骨骼按拓扑序重排（parent < index），顶点权重索引同步重映射
//   - 按材质 surface_count 拆 parts；每 part 的 morphs_ 与
//     model.vertex_morphs_ 顺序一致（无影响顶点的 morph 为零偏移占位），
//     因此同一个 MorphClip 可对全部 parts 采样
[[nodiscard]] gfx::SkeletalModel buildSkeletalModel(
    const PmxModel& model, const BuildOptions& options = {});

// VMD → 骨骼动画剪辑（通道数为 skeleton.boneCount()）：
//   - 按骨骼名匹配，重名取首个
//   - 无关键帧的骨骼生成 rest 常量通道（避免采样塌到原点）
//   - translation = rest_translation + 镜像缩放后的 VMD 位移
//   - 无可用骨骼关键帧时返回空 optional
[[nodiscard]] std::optional<anim::AnimationClip> buildAnimationClip(
    const VmdMotion& motion, const anim::Skeleton& skeleton,
    std::string name = "vmd", bool loop = true, float scale = 0.08f);

// VMD → 形态键权重剪辑：target 顺序与 model.vertex_morphs_ 一致；
// 轨道的帧并集为关键帧，单轨道内线性插值。无形态键关键帧返回空 optional。
[[nodiscard]] std::optional<anim::MorphClip> buildMorphClip(
    const VmdMotion& motion, const PmxModel& model,
    std::string name = "vmd_morph", bool loop = true);

} // namespace ow::mmd
