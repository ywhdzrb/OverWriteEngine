// 分块高度图地形（CPU 构建）：双线性高度采样、法线、LOD 网格与裙边。
// 地形只负责几何/采样；材质、实体和植被由调用方创建。
// 线程安全：构建纯函数，可在后台线程调用；采样本类只读。

#pragma once

#include <cstdint>
#include <limits>
#include <span>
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
};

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
