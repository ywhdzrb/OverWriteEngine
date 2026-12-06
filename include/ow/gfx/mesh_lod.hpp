// 自动 LOD：基于二次误差度量（QEM）的网格减面链生成（纯 CPU）。
// 设计：
//   - 输入输出都是 MeshData，与 GPU 上传解耦，可在后台线程或离线工具中运行
//   - 每级以上一级为输入继续减面，避免对百万级源网格重复做全量简化
//   - UV/法线作为属性参与误差度量，尽量保持贴图接缝和硬边
// 依赖：meshoptimizer（vendored，MIT）
// 线程安全：无全局状态，可并发调用（不同 MeshData 之间互不影响）

#pragma once

#include <cstddef>
#include <vector>

#include "ow/gfx/mesh_loader.hpp"

namespace ow::gfx {

// LOD 生成参数
struct MeshLodOptions {
    // 目标三角形比例（相对源网格），必须严格递减；实际结果可能因误差上限而偏大
    std::vector<float> ratios_{0.5f, 0.25f, 0.125f};
    // 允许的几何误差（相对网格包围盒；0.01 = 1% 变形，0 = 几乎不允许误差）
    float target_error_ = 0.01f;
    // 属性权重：法线越低越容易合并硬边，UV 越高越不容易扭曲贴图
    float normal_weight_ = 0.5f;
    float uv_weight_ = 1.0f;
    // 锁定网格边界：叶片/布料等开放网格不会被收缩出洞
    bool lock_border_ = true;
    // alpha 卡片模式：先按表面积从最小的独立网格块开始整块丢弃（树叶），
    // 再对剩余网格做 QEM；避免边界锁定导致叶片无法减面
    bool alpha_card_mode_ = false;
    // 低于该三角形数时停止生成后续级别
    std::size_t min_triangles_ = 32;
};

// 一级 LOD 的结果与统计
struct MeshLodLevel {
    MeshData geometry_;
    float ratio_ = 0.0f;  // 实际三角形数 / 源三角形数
    float error_ = 0.0f;  // 本次简化的误差（相对网格包围盒对角线）
};

// 完整 LOD 链；levels_ 按从近到远排列，不含源网格
struct MeshLodChain {
    std::vector<MeshLodLevel> levels_;
    std::size_t source_triangles_ = 0;
};

// 生成 LOD 链；源网格为空、索引非三角形或比例无效时返回空链。
// 失败不会抛异常：单个级别减面失败时保留已生成的前几级。
[[nodiscard]] MeshLodChain generateMeshLods(const MeshData& source,
                                            const MeshLodOptions& options = {});

} // namespace ow::gfx
