// 地形叠加编辑层：逐采样增量高度，支持笔刷叠加、应用/撤销/提交。
// 设计：
//   - 层记录相对基础高度的 delta；applyTo 把 delta 加到地形当前采样，
//     revertFrom 减回去，层内容保持不变（可重复应用/撤销）
//   - 应用状态由 applied_ 跟踪，防止重复 apply 把增量叠加两次
//   - commitTo 应用后清空层；快照/恢复用于“撤销到上一次笔刷前”
// 线程安全：与 Terrain 一致，修改限单线程。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "ow/gfx/terrain.hpp"

namespace ow::gfx {

class TerrainEditLayer {
public:
    // resolution 必须与目标 Terrain 一致（apply/revert 时校验）
    explicit TerrainEditLayer(std::uint32_t resolution);

    [[nodiscard]] std::uint32_t resolution() const noexcept { return resolution_; }
    [[nodiscard]] std::span<const float> deltas() const noexcept { return deltas_; }
    [[nodiscard]] float deltaAt(std::uint32_t ix, std::uint32_t iz) const noexcept;
    // 全部增量为 0（与是否已应用无关）
    [[nodiscard]] bool empty() const noexcept;
    // 增量修改次数（setDelta/addBrush/restore/clear 成功时递增）
    [[nodiscard]] std::uint32_t revision() const noexcept { return revision_; }
    [[nodiscard]] bool applied() const noexcept { return applied_; }

    // 直接设置增量（越界/非有限忽略）；已应用时拒绝修改（抛 logic_error）
    void setDelta(std::uint32_t ix, std::uint32_t iz, float delta);
    // 圆形笔刷增量：坐标映射与衰减与 Terrain::applyBrush 一致
    void addBrush(const Terrain& terrain, float center_x, float center_z, float radius,
                  float delta, float falloff_power = 1.0f);

    // 把增量加到地形采样（要求未应用、分辨率一致）；调用方负责重建网格
    void applyTo(Terrain& terrain);
    // 从地形采样减回增量（要求已应用）
    void revertFrom(Terrain& terrain);
    // 应用并清空（提交编辑）；地形保留结果
    void commitTo(Terrain& terrain);

    // 增量快照（resolution² 个 float，行主序）；restore 校验长度
    [[nodiscard]] std::vector<float> snapshot() const;
    void restore(std::span<const float> snapshot);
    // 清空增量（未应用时）；清空后 revision 递增
    void clear();

private:
    std::uint32_t resolution_ = 0;
    std::vector<float> deltas_;
    std::uint32_t revision_ = 0;
    bool applied_ = false;
};

} // namespace ow::gfx
