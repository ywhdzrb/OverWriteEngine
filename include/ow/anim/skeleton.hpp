// 骨骼与姿态核心数据。
// 职责：骨骼层次（父索引拓扑序）、绑定姿势逆矩阵、局部 TRS 姿态、蒙皮矩阵计算。
// 约定：
//   - 骨骼数组必须按拓扑序排列：父索引 < 子索引（导入器负责排序），根为 -1。
//     该约束让全局变换可以单遍前向累乘，避免运行期做图遍历与环检测。
//   - 姿态与骨骼一一对应，单位姿态 = 无旋转、无平移、缩放 1。
// 线程安全：数据类本身无锁；并发读写由调用方保证。

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ow::anim {

struct Bone {
    std::string name_;
    int parent_ = -1;
    // 绑定姿势下骨骼世界变换的逆矩阵（蒙皮公式 global * inverseBind）
    glm::mat4 inverse_bind_{1.0f};
    // 绑定姿势的局部 TRS（缺动画剪辑时的静止姿态）
    glm::vec3 rest_translation_{0.0f};
    glm::quat rest_rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 rest_scale_{1.0f};
};

class Skeleton {
public:
    Skeleton() = default;
    explicit Skeleton(std::vector<Bone> bones);

    [[nodiscard]] std::size_t boneCount() const noexcept;
    [[nodiscard]] const Bone& bone(std::size_t index) const;
    // 找不到返回 -1；重名时返回首个
    [[nodiscard]] int findBone(std::string_view name) const noexcept;

    // 校验父索引拓扑序（parent < index 或 -1）
    [[nodiscard]] bool valid() const noexcept;

private:
    std::vector<Bone> bones_;
};

// 每骨骼局部 TRS 姿态。尺寸需与骨骼数一致。
class Pose {
public:
    Pose() = default;
    explicit Pose(std::size_t bone_count);

    void resize(std::size_t bone_count);
    [[nodiscard]] std::size_t boneCount() const noexcept;
    void reset() noexcept;  // 恢复单位姿态（不改变尺寸）

    [[nodiscard]] glm::vec3& translation(std::size_t index) noexcept;
    [[nodiscard]] const glm::vec3& translation(std::size_t index) const noexcept;
    [[nodiscard]] glm::quat& rotation(std::size_t index) noexcept;
    [[nodiscard]] const glm::quat& rotation(std::size_t index) const noexcept;
    [[nodiscard]] glm::vec3& scale(std::size_t index) noexcept;
    [[nodiscard]] const glm::vec3& scale(std::size_t index) const noexcept;

private:
    std::vector<glm::vec3> translations_;
    std::vector<glm::quat> rotations_;
    std::vector<glm::vec3> scales_;

    friend void blendPoses(const Pose&, const Pose&, float, Pose&);
};

// 两姿态加权混合：位置/缩放线性插值，旋转球面插值；weight 夹紧到 [0,1]。
// out 与输入可以是同一对象（a/b 亦可与 out 重合）。
void blendPoses(const Pose& a, const Pose& b, float weight, Pose& out);

// 计算每骨骼蒙皮矩阵：local = T*R*S；global = parentGlobal * local；out = global * inverseBind。
// 返回 false 表示骨骼/姿态尺寸不匹配或骨骼拓扑非法（out 内容未定义）。
[[nodiscard]] bool computeSkinningMatrices(const Skeleton& skeleton, const Pose& pose,
                                          std::vector<glm::mat4>& out);

} // namespace ow::anim
