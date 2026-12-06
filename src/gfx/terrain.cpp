// 高度图地形实现：双线性采样、中心差分法线、分块 LOD + 裙边、高度图导入、
// 运行时笔刷编辑、抖动网格植被撒点。
#include "ow/gfx/terrain.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "ow/gfx/image_decode.hpp"

namespace ow::gfx {
namespace {

std::uint32_t nextRandom(std::uint32_t& state) noexcept {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return state;
}

float random01(std::uint32_t& state) noexcept {
    return static_cast<float>(nextRandom(state) >> 8U) * (1.0f / 16777216.0f);
}

} // namespace

Terrain::Terrain(std::uint32_t resolution, float size, std::vector<float> heights)
    : resolution_(resolution), size_(size), heights_(std::move(heights)) {
    if (resolution_ < 2U || size_ <= 0.0f ||
        heights_.size() != static_cast<std::size_t>(resolution_) * resolution_) {
        throw std::invalid_argument("地形高度图尺寸不匹配");
    }
}

float Terrain::sample(std::uint32_t ix, std::uint32_t iz) const noexcept {
    ix = std::min(ix, resolution_ - 1U);
    iz = std::min(iz, resolution_ - 1U);
    return heights_[static_cast<std::size_t>(iz) * resolution_ + ix];
}

float Terrain::heightAt(float x, float z) const noexcept {
    const float half = size_ * 0.5f;
    const float u = std::clamp((x + half) / size_, 0.0f, 1.0f) *
                    static_cast<float>(resolution_ - 1U);
    const float v = std::clamp((z + half) / size_, 0.0f, 1.0f) *
                    static_cast<float>(resolution_ - 1U);
    const auto ix = static_cast<std::uint32_t>(u);
    const auto iz = static_cast<std::uint32_t>(v);
    const std::uint32_t ix1 = std::min(ix + 1U, resolution_ - 1U);
    const std::uint32_t iz1 = std::min(iz + 1U, resolution_ - 1U);
    const float tx = u - static_cast<float>(ix);
    const float tz = v - static_cast<float>(iz);
    const float h00 = sample(ix, iz);
    const float h10 = sample(ix1, iz);
    const float h01 = sample(ix, iz1);
    const float h11 = sample(ix1, iz1);
    return (h00 * (1.0f - tx) + h10 * tx) * (1.0f - tz) +
           (h01 * (1.0f - tx) + h11 * tx) * tz;
}

glm::vec3 Terrain::normalAt(float x, float z) const noexcept {
    const float step = std::max(size_ / static_cast<float>(resolution_ - 1U) * 0.5f, 0.01f);
    const float hl = heightAt(x - step, z);
    const float hr = heightAt(x + step, z);
    const float hd = heightAt(x, z - step);
    const float hu = heightAt(x, z + step);
    return glm::normalize(glm::vec3(hl - hr, 2.0f * step, hd - hu));
}

void Terrain::setHeight(std::uint32_t ix, std::uint32_t iz, float height) noexcept {
    if (ix >= resolution_ || iz >= resolution_ || !std::isfinite(height)) {
        return;
    }
    const std::size_t index = static_cast<std::size_t>(iz) * resolution_ + ix;
    if (heights_[index] == height) {
        return;
    }
    heights_[index] = height;
    ++revision_;
}

void Terrain::applyBrush(float center_x, float center_z, float radius, float delta,
                         float falloff_power) noexcept {
    if (resolution_ < 2U || size_ <= 0.0f || radius <= 0.0f || delta == 0.0f ||
        !std::isfinite(center_x) || !std::isfinite(center_z) ||
        !std::isfinite(radius) || !std::isfinite(delta)) {
        return;
    }
    // 世界坐标 → 采样索引空间（0..resolution-1）
    const float half = size_ * 0.5f;
    const float to_index = static_cast<float>(resolution_ - 1U) / size_;
    const float fx = (center_x + half) * to_index;
    const float fz = (center_z + half) * to_index;
    if (!std::isfinite(fx) || !std::isfinite(fz)) {
        return;
    }
    float fr = radius * to_index;
    if (!(fr > 0.0f)) {
        return;
    }
    if (std::isinf(fr)) {
        // 半径大到溢出时按“覆盖全图”处理，权重归一化后趋近 1
        fr = std::numeric_limits<float>::max();
    }
    const float max_index = static_cast<float>(resolution_ - 1U);
    // 圆与地形索引范围不相交：直接返回，避免把远处笔刷夹到边缘
    if (fx + fr < 0.0f || fx - fr > max_index || fz + fr < 0.0f ||
        fz - fr > max_index) {
        return;
    }
    const float power =
        std::isfinite(falloff_power) ? std::max(falloff_power, 0.0f) : 1.0f;
    // 先在地形范围内夹取，再转 int，避免超大半径的 float→int 越界 UB
    const int x0 = static_cast<int>(std::clamp(std::floor(fx - fr), 0.0f, max_index));
    const int x1 = static_cast<int>(std::clamp(std::ceil(fx + fr), 0.0f, max_index));
    const int z0 = static_cast<int>(std::clamp(std::floor(fz - fr), 0.0f, max_index));
    const int z1 = static_cast<int>(std::clamp(std::ceil(fz + fr), 0.0f, max_index));
    if (x0 > x1 || z0 > z1) {
        return;
    }

    bool changed = false;
    const float radius_squared = fr * fr;
    for (int iz = z0; iz <= z1; ++iz) {
        const float dz = static_cast<float>(iz) - fz;
        for (int ix = x0; ix <= x1; ++ix) {
            const float dx = static_cast<float>(ix) - fx;
            const float distance_squared = dx * dx + dz * dz;
            if (distance_squared > radius_squared) {
                continue;
            }
            // smoothstep 衰减：中心权重 1，边缘 0
            const float normalized = std::sqrt(distance_squared) / fr;
            float weight = 1.0f - std::clamp(normalized, 0.0f, 1.0f);
            weight = weight * weight * (3.0f - 2.0f * weight);
            if (weight == 0.0f) {
                continue;
            }
            if (power != 1.0f) {
                weight = std::pow(weight, power);
            }
            heights_[static_cast<std::size_t>(iz) * resolution_ +
                    static_cast<std::size_t>(ix)] += delta * weight;
            changed = true;
        }
    }
    if (changed) {
        ++revision_;
    }
}

std::vector<TerrainChunkLods> Terrain::buildChunks(
    std::uint32_t chunk_count, std::uint32_t chunk_resolution,
    std::span<const std::uint32_t> lod_steps, float skirt_depth) const {
    if (chunk_count == 0U || chunk_resolution == 0U || lod_steps.empty()) {
        throw std::invalid_argument("地形分块参数无效");
    }
    const float chunk_size = size_ / static_cast<float>(chunk_count);
    const float half = size_ * 0.5f;
    std::vector<TerrainChunkLods> chunks;
    chunks.reserve(static_cast<std::size_t>(chunk_count) * chunk_count);

    for (std::uint32_t cz = 0; cz < chunk_count; ++cz) {
        for (std::uint32_t cx = 0; cx < chunk_count; ++cx) {
            TerrainChunkLods chunk;
            const glm::vec3 origin(-half + static_cast<float>(cx) * chunk_size, 0.0f,
                                   -half + static_cast<float>(cz) * chunk_size);
            chunk.origin_ = origin;
            const glm::vec3 center = origin + glm::vec3(chunk_size * 0.5f, 0.0f,
                                                         chunk_size * 0.5f);
            float max_radius_squared = 0.0f;

            for (const std::uint32_t step : lod_steps) {
                const std::uint32_t cells =
                    std::max(1U, chunk_resolution / std::max(step, 1U));
                const std::uint32_t row = cells + 1U;
                MeshData mesh;
                mesh.vertices_.reserve(static_cast<std::size_t>(row) * row);
                for (std::uint32_t iz = 0; iz <= cells; ++iz) {
                    for (std::uint32_t ix = 0; ix <= cells; ++ix) {
                        const float lx = chunk_size * static_cast<float>(ix) /
                                         static_cast<float>(cells);
                        const float lz = chunk_size * static_cast<float>(iz) /
                                         static_cast<float>(cells);
                        const glm::vec3 world = origin + glm::vec3(lx, 0.0f, lz);
                        Vertex vertex;
                        vertex.position_ = glm::vec3(lx, heightAt(world.x, world.z), lz);
                        vertex.normal_ = normalAt(world.x, world.z);
                        vertex.uv_ = glm::vec2((world.x + half) / size_,
                                               (world.z + half) / size_);
                        vertex.color_ = glm::vec3(1.0f);
                        mesh.vertices_.push_back(vertex);
                    }
                }
                mesh.indices_.reserve(static_cast<std::size_t>(cells) * cells * 6U);
                for (std::uint32_t iz = 0; iz < cells; ++iz) {
                    for (std::uint32_t ix = 0; ix < cells; ++ix) {
                        const std::uint32_t a = iz * row + ix;
                        const std::uint32_t b = a + 1U;
                        const std::uint32_t c = a + row;
                        const std::uint32_t d = c + 1U;
                        // 从上方看逆时针（面外 CCW）
                        mesh.indices_.push_back(a);
                        mesh.indices_.push_back(c);
                        mesh.indices_.push_back(b);
                        mesh.indices_.push_back(b);
                        mesh.indices_.push_back(c);
                        mesh.indices_.push_back(d);
                    }
                }

                // 裙边：四条边向下延伸，掩盖不同 LOD 的 T 形接缝
                const auto add_skirt = [&](std::span<const std::uint32_t> edge) {
                    const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices_.size());
                    for (const std::uint32_t index : edge) {
                        Vertex vertex = mesh.vertices_[index];
                        vertex.position_.y -= skirt_depth;
                        vertex.normal_ = glm::vec3(0.0f, -1.0f, 0.0f);
                        mesh.vertices_.push_back(vertex);
                    }
                    for (std::size_t i = 0; i + 1 < edge.size(); ++i) {
                        const std::uint32_t m0 = edge[i];
                        const std::uint32_t m1 = edge[i + 1U];
                        const std::uint32_t s0 = base + static_cast<std::uint32_t>(i);
                        const std::uint32_t s1 = s0 + 1U;
                        mesh.indices_.push_back(m0);
                        mesh.indices_.push_back(s0);
                        mesh.indices_.push_back(m1);
                        mesh.indices_.push_back(m1);
                        mesh.indices_.push_back(s0);
                        mesh.indices_.push_back(s1);
                    }
                };
                std::vector<std::uint32_t> top_row;
                std::vector<std::uint32_t> bottom_row;
                std::vector<std::uint32_t> left_column;
                std::vector<std::uint32_t> right_column;
                top_row.reserve(row);
                bottom_row.reserve(row);
                left_column.reserve(row);
                right_column.reserve(row);
                for (std::uint32_t i = 0; i < row; ++i) {
                    top_row.push_back(i);
                    bottom_row.push_back(cells * row + i);
                    left_column.push_back(i * row);
                    right_column.push_back(i * row + cells);
                }
                // 裙边：四条边向下延伸，掩盖不同 LOD 的 T 形接缝。
                // top/right 反向压入，保证三角形面向 chunk 外侧。
                std::reverse(top_row.begin(), top_row.end());
                std::reverse(right_column.begin(), right_column.end());
                add_skirt(top_row);
                add_skirt(bottom_row);
                add_skirt(left_column);
                add_skirt(right_column);

                for (const Vertex& vertex : mesh.vertices_) {
                    const glm::vec3 world = origin + vertex.position_;
                    max_radius_squared =
                        std::max(max_radius_squared, glm::dot(world - center, world - center));
                }
                chunk.lods_.push_back(std::move(mesh));
            }
            chunk.radius_ = std::sqrt(max_radius_squared);
            chunks.push_back(std::move(chunk));
        }
    }
    return chunks;
}

namespace {

// 图像 R 通道双线性采样，坐标已归一化到 [0,1]
float sampleHeightmapR(const ModelImage& image, float u, float v) noexcept {
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(image.width_ - 1U);
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(image.height_ - 1U);
    const auto x0 = static_cast<std::uint32_t>(fx);
    const auto y0 = static_cast<std::uint32_t>(fy);
    const std::uint32_t x1 = std::min(x0 + 1U, image.width_ - 1U);
    const std::uint32_t y1 = std::min(y0 + 1U, image.height_ - 1U);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const float r00 = imagePixelFloat(image, x0, y0)[0];
    const float r10 = imagePixelFloat(image, x1, y0)[0];
    const float r01 = imagePixelFloat(image, x0, y1)[0];
    const float r11 = imagePixelFloat(image, x1, y1)[0];
    return (r00 * (1.0f - tx) + r10 * tx) * (1.0f - ty) +
           (r01 * (1.0f - tx) + r11 * tx) * ty;
}

} // namespace

Terrain loadTerrainHeightmap(std::string_view path,
                             const HeightmapImportOptions& options) {
    if (!std::isfinite(options.world_size_) || options.world_size_ <= 0.0f ||
        !std::isfinite(options.height_scale_) || !std::isfinite(options.height_offset_)) {
        throw std::invalid_argument("地形高度图导入参数非法");
    }
    const std::shared_ptr<ModelImage> image = loadImageFile(path);
    if (image == nullptr) {
        throw std::runtime_error("高度图解码失败: " + std::string(path));
    }
    if (image->width_ < 2U || image->height_ < 2U) {
        throw std::runtime_error("高度图至少需要 2x2");
    }

    const std::uint32_t cap = std::max(options.max_resolution_, 2U);
    std::uint32_t resolution = options.resolution_;
    if (resolution == 0U) {
        resolution = std::min({image->width_, image->height_, cap});
    } else {
        resolution = std::min(std::max(resolution, 2U), cap);
    }

    std::vector<float> heights(static_cast<std::size_t>(resolution) * resolution);
    const float inverse = 1.0f / static_cast<float>(resolution - 1U);
    for (std::uint32_t iz = 0; iz < resolution; ++iz) {
        const float v = static_cast<float>(iz) * inverse;
        const float source_v = options.flip_z_ ? 1.0f - v : v;
        for (std::uint32_t ix = 0; ix < resolution; ++ix) {
            const float u = static_cast<float>(ix) * inverse;
            float value = sampleHeightmapR(*image, u, source_v);
            if (options.invert_) {
                value = 1.0f - value;
            }
            heights[static_cast<std::size_t>(iz) * resolution + ix] =
                value * options.height_scale_ + options.height_offset_;
        }
    }
    return Terrain(resolution, options.world_size_, std::move(heights));
}

std::vector<VegetationPlacement> scatterVegetation(
    const Terrain& terrain, const VegetationScatterConfig& config) {
    std::vector<VegetationPlacement> placements;
    if (config.count_ == 0U) {
        return placements;
    }
    placements.reserve(config.count_);
    std::uint32_t rng = config.seed_ == 0U ? 0x9E3779B9u : config.seed_;
    const std::uint32_t grid =
        std::max(1U, static_cast<std::uint32_t>(std::ceil(std::sqrt(
                         static_cast<float>(config.count_)))));
    const float cell = terrain.size() / static_cast<float>(grid);
    const float half = terrain.size() * 0.5f;
    const float min_normal_y = std::clamp(config.min_normal_y_, -1.0f, 1.0f);

    for (std::uint32_t gz = 0; gz < grid && placements.size() < config.count_; ++gz) {
        for (std::uint32_t gx = 0; gx < grid && placements.size() < config.count_; ++gx) {
            const float x = -half + (static_cast<float>(gx) + random01(rng)) * cell;
            const float z = -half + (static_cast<float>(gz) + random01(rng)) * cell;
            const float height = terrain.heightAt(x, z);
            if (height < config.min_height_ || height > config.max_height_) {
                continue;
            }
            const glm::vec3 normal = terrain.normalAt(x, z);
            if (normal.y < min_normal_y) {
                continue;
            }
            VegetationPlacement placement;
            placement.position_ = glm::vec3(x, height, z);
            placement.yaw_ = random01(rng) * 6.28318530718f;
            placement.scale_ = config.min_scale_ +
                               (config.max_scale_ - config.min_scale_) * random01(rng);
            placements.push_back(placement);
        }
    }
    return placements;
}

} // namespace ow::gfx
