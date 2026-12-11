// 骨骼模型导入：glTF/GLB/FBX → 骨架 + 蒙皮网格 + 动画剪辑（纯 CPU，不依赖 GPU）。
// 职责：把 glTF skin / animation 数据翻译成引擎的 anim::Skeleton / AnimationClip，
//       顶点保留每顶点骨骼索引与权重，供运行时蒙皮使用。
// 设计：
//   - glTF 支持多 skin：每个 skin 独立骨架/动画，SkinnedPart::skin_index_ 标记归属；
//     单 skin 资产的主 skeleton_/clips_ 与 skins_[0] 一致，旧调用方不受影响
//   - 骨骼顺序按拓扑排序（父索引 < 子索引）；顶点关节索引与动画通道同步重映射
//   - 顶点与蒙皮矩阵在 skin 空间：顶点应用 mesh 节点世界变换，运行时 skin = global * inverseBind
//   - 动画通道缺失时用骨骼 rest TRS 生成单帧常量通道，剪辑自包含
//   - 插值只支持 LINEAR；CUBICSPLINE 取关键值、STEP 按线性处理（各警告一次）
// 依赖：cgltf、GLM、anim 核心。
// 线程安全：无（解析过程只用局部状态）。

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/anim/clip.hpp"
#include "ow/anim/skeleton.hpp"
#include "ow/gfx/mesh_loader.hpp"

namespace ow::gfx {

// 蒙皮顶点：位置/法线/UV/颜色 + 4 关节索引与权重
struct SkinnedVertex {
    glm::vec3 position_{0.0f};
    glm::vec3 normal_{0.0f, 1.0f, 0.0f};
    glm::vec2 uv_{0.0f};
    glm::vec3 color_{1.0f};
    glm::uvec4 joints_{0};
    glm::vec4 weights_{1.0f, 0.0f, 0.0f, 0.0f};
};

struct SkinnedPart {
    std::vector<SkinnedVertex> vertices_;
    std::vector<std::uint32_t> indices_;
    std::vector<MorphTarget> morphs_;
    ModelMaterial material_;
    // 该网格所属的 skin（SkeletalModel::skins_ 下标）；单 skin 模型恒为 0
    std::uint32_t skin_index_ = 0;
};

// 一个 skin 的骨架与动画（多 skin 资产每个 skin 一份）
struct SkeletalSkin {
    ow::anim::Skeleton skeleton_;
    std::vector<ow::anim::AnimationClip> clips_;
};

struct SkeletalModel {
    // 所有 skin 的网格块；用 skin_index_ 区分
    std::vector<SkinnedPart> parts_;
    // 主 skin（skins_[0]）的骨架与动画，保留给单 skin 调用方
    ow::anim::Skeleton skeleton_;
    std::vector<ow::anim::AnimationClip> clips_;
    // 所有 skin；单 skin 模型也有一项，skins_[0] 与上面字段内容一致
    std::vector<SkeletalSkin> skins_;
};

// 加载带动画/蒙皮的模型（按扩展名：.gltf/.glb/.fbx）；无 skin 时抛 std::runtime_error
[[nodiscard]] SkeletalModel loadSkeletalModel(std::string_view path);

// 各格式显式入口（测试/工具用）
[[nodiscard]] SkeletalModel loadGltfSkeletalModel(std::string_view path);
[[nodiscard]] SkeletalModel loadFbxSkeletalModel(std::string_view path);

} // namespace ow::gfx
