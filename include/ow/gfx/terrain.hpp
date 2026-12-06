// 分块高度图地形（CPU 构建）：双线性高度采样、法线、LOD 网格与裙边。
// 地形只负责几何/采样；材质、实体和植被由调用方创建。

#pragma once

#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh_loader.hpp"

namespace ow::gfx {

// 一个 chunk 的 LOD 链：lods_[0] 最精细，往后三角形递减。
struct TerrainChunkLods {
    glm::vec3 origin_{0.0f};  // chunk 左下角的世界坐标；网格局部坐标从 0 到 chunk_size
    float radius_ = 0.0f;     // 包围球半径（含高度范围）
    std::vector<MeshData> lods_;
};

// 高度图：resolution × resolution 个采样，覆盖 size × size 世界区域。
// 线程安全：采样/分块/导入是纯函数，可并发调用；setHeight/applyBrush 修改内部
// 状态，不是线程安全的，需由调用方与读取串行化。
class Terrain {
public:
    Terrain(std::uint32_t resolution, float size, std::vector<float> heights);

    [[nodiscard]] float heightAt(float x, float z) const noexcept;
    [[nodiscard]] glm::vec3 normalAt(float x, float z) const noexcept;
    [[nodiscard]] std::uint32_t resolution() const noexcept {
        return resolution_;
    }
    [[nodiscard]] float size() const noexcept {
        return size_;
    }
    // 行主序高度采样（physics::createTerrainBody 等桥接使用）
    [[nodiscard]] std::span<const float> heights() const noexcept {
        return heights_;
    }
    // 每次高度修改递增，供上层判断是否需要重建网格/碰撞体
    [[nodiscard]] std::uint32_t revision() const noexcept {
        return revision_;
    }

    // 修改单个采样（越界忽略）；修改后调用方负责重建分块网格/HeightField。
    void setHeight(std::uint32_t ix, std::uint32_t iz, float height) noexcept;
    // 圆形笔刷：世界坐标 center、半径 radius、delta（米），falloff_power 控制边缘衰减；
    // 内部用 smoothstep 衰减，半径外不变。修改后 revision 递增。
    void applyBrush(float center_x, float center_z, float radius, float delta,
                    float falloff_power = 1.0f) noexcept;

    // 分块构建 LOD 网格：chunk_count² 块，每块 chunk_resolution 个格子；
    // lod_steps 是各 LOD 的采样步长（1,2,4,...），网格带向下裙边掩盖接缝。
    [[nodiscard]] std::vector<TerrainChunkLods> buildChunks(
        std::uint32_t chunk_count, std::uint32_t chunk_resolution,
        std::span<const std::uint32_t> lod_steps, float skirt_depth = 1.5f) const;

private:
    [[nodiscard]] float sample(std::uint32_t ix, std::uint32_t iz) const noexcept;

    std::uint32_t resolution_ = 0;
    float size_ = 0.0f;
    std::vector<float> heights_;
    std::uint32_t revision_ = 0;
};

// 高度图导入选项。非 EXR 图像只有 8-bit 精度；EXR 保留半浮点。
struct HeightmapImportOptions {
    float world_size_ = 100.0f;
    float height_scale_ = 1.0f;
    float height_offset_ = 0.0f;
    // 0 = 自动：min(图像宽, 图像高)；>0 = 指定输出分辨率（至少 2）
    std::uint32_t resolution_ = 0;
    // 输出分辨率上限（0/1 按 2），自动/指定分辨率都会夹到该值
    std::uint32_t max_resolution_ = 1024;
    bool invert_ = false;   // 采样值取 1-r 后再乘 scale/加 offset
    bool flip_z_ = false;   // 默认图像第 0 行对应 z=-size/2；true 时上下翻转
};

// 从 PNG/JPG/TGA/EXR 高度图创建 Terrain：R 通道作为高度，按世界尺寸缩放。
// 自动分辨率按 min(宽,高,max_resolution) 双线性重采样；非正方形图像拉伸到正方形。
// 解码失败/尺寸不足/参数非法抛 std::runtime_error 或 std::invalid_argument；
// 分辨率上限配置过大时内存分配可能抛 std::length_error/std::bad_alloc。
// EXR 中的 NaN/Inf 像素不做替换，会原样进入高度数组。
[[nodiscard]] Terrain loadTerrainHeightmap(std::string_view path,
                                           const HeightmapImportOptions& options = {});

struct VegetationScatterConfig {
    std::uint32_t count_ = 1000;
    float min_normal_y_ = 0.75f;  // 坡度上限：法线 Y 小于该值不种
    float min_height_ = -std::numeric_limits<float>::infinity();
    float max_height_ = std::numeric_limits<float>::infinity();
    float min_scale_ = 0.8f;
    float max_scale_ = 1.4f;
    std::uint32_t seed_ = 0x9E3779B9u;
};

struct VegetationPlacement {
    glm::vec3 position_{0.0f};
    float yaw_ = 0.0f;
    float scale_ = 1.0f;
};

// 在高度图上按抖动网格撒点（均匀覆盖、确定性），跳过过陡/越界的点。
[[nodiscard]] std::vector<VegetationPlacement> scatterVegetation(
    const Terrain& terrain, const VegetationScatterConfig& config);

} // namespace ow::gfx
