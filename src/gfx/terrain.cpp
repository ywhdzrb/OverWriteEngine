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

void Terrain::markDirty(std::uint32_t min_x, std::uint32_t min_z, std::uint32_t max_x,
                        std::uint32_t max_z) noexcept {
    if (!dirty_.valid_) {
        dirty_ = DirtyRegion{true, min_x, min_z, max_x, max_z};
        return;
    }
    dirty_.min_x_ = std::min(dirty_.min_x_, min_x);
    dirty_.min_z_ = std::min(dirty_.min_z_, min_z);
    dirty_.max_x_ = std::max(dirty_.max_x_, max_x);
    dirty_.max_z_ = std::max(dirty_.max_z_, max_z);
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
    markDirty(ix, iz, ix, iz);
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
            float& target = heights_[static_cast<std::size_t>(iz) * resolution_ +
                                     static_cast<std::size_t>(ix)];
            const float next = target + delta * weight;
            if (next != target) {
                target = next;
                changed = true;
            }
        }
    }
    if (changed) {
        markDirty(static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(z0),
                  static_cast<std::uint32_t>(x1), static_cast<std::uint32_t>(z1));
        ++revision_;
    }
}

std::vector<TerrainChunkLods> Terrain::buildChunks(
    std::uint32_t chunk_count, std::uint32_t chunk_resolution,
    std::span<const std::uint32_t> lod_steps, float skirt_depth) const {
    if (chunk_count == 0U || chunk_resolution == 0U || lod_steps.empty()) {
        throw std::invalid_argument("地形分块参数无效");
    }
    std::vector<TerrainChunkLods> chunks;
    chunks.reserve(static_cast<std::size_t>(chunk_count) * chunk_count);
    for (std::uint32_t cz = 0; cz < chunk_count; ++cz) {
        for (std::uint32_t cx = 0; cx < chunk_count; ++cx) {
            chunks.push_back(buildChunk(cx, cz, chunk_count, chunk_resolution, lod_steps,
                                        skirt_depth));
        }
    }
    return chunks;
}

TerrainChunkLods Terrain::buildChunk(std::uint32_t chunk_x, std::uint32_t chunk_z,
                                      std::uint32_t chunk_count,
                                      std::uint32_t chunk_resolution,
                                      std::span<const std::uint32_t> lod_steps,
                                      float skirt_depth) const {
    if (chunk_count == 0U || chunk_resolution == 0U || lod_steps.empty()) {
        throw std::invalid_argument("地形分块参数无效");
    }
    if (chunk_x >= chunk_count || chunk_z >= chunk_count) {
        throw std::out_of_range("地形 chunk 索引越界");
    }
    const float chunk_size = size_ / static_cast<float>(chunk_count);
    const float half = size_ * 0.5f;
    TerrainChunkLods chunk;
    const glm::vec3 origin(-half + static_cast<float>(chunk_x) * chunk_size, 0.0f,
                           -half + static_cast<float>(chunk_z) * chunk_size);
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
    return chunk;
}

std::vector<std::uint32_t> Terrain::dirtyChunks(std::uint32_t chunk_count) const {
    if (!dirty_.valid_ || chunk_count == 0U || resolution_ < 2U || size_ <= 0.0f) {
        return {};
    }
    const float half = size_ * 0.5f;
    const float spacing = size_ / static_cast<float>(resolution_ - 1U);
    const float to_world = spacing;
    const float chunk_size = size_ / static_cast<float>(chunk_count);
    // normalAt 用中心差分（步长 max(0.5*采样间距, 0.01)），修改一个采样会影响
    // 两侧约 1.5 个采样距离内的法线；再给双线性插值留 1 格，按实际步长计算扩展量。
    const float normal_step = std::max(spacing * 0.5f, 0.01f);
    const std::uint32_t max_extra = resolution_ - 1U;
    std::uint32_t extra = 1U;
    if (spacing > 0.0f && std::isfinite(normal_step)) {
        const float steps = std::ceil(normal_step / spacing);
        if (std::isfinite(steps) && steps > 0.0f) {
            extra += static_cast<std::uint32_t>(std::min(steps, static_cast<float>(max_extra)));
        }
    }
    extra = std::min(extra, max_extra);
    const auto to_chunk = [&](std::uint32_t index) {
        const float world = static_cast<float>(index) * to_world - half;
        const int value =
            static_cast<int>(std::floor((world + half) / chunk_size));
        return static_cast<std::uint32_t>(
            std::clamp(value, 0, static_cast<int>(chunk_count) - 1));
    };
    const std::uint32_t min_x = dirty_.min_x_ > extra ? dirty_.min_x_ - extra : 0U;
    const std::uint32_t min_z = dirty_.min_z_ > extra ? dirty_.min_z_ - extra : 0U;
    const std::uint32_t max_x = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(dirty_.max_x_) + extra,
                                resolution_ - 1U));
    const std::uint32_t max_z = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(dirty_.max_z_) + extra,
                                resolution_ - 1U));
    const std::uint32_t cx0 = to_chunk(min_x);
    const std::uint32_t cx1 = to_chunk(max_x);
    const std::uint32_t cz0 = to_chunk(min_z);
    const std::uint32_t cz1 = to_chunk(max_z);
    std::vector<std::uint32_t> indices;
    indices.reserve(static_cast<std::size_t>(cx1 - cx0 + 1U) * (cz1 - cz0 + 1U));
    for (std::uint32_t cz = cz0; cz <= cz1; ++cz) {
        for (std::uint32_t cx = cx0; cx <= cx1; ++cx) {
            indices.push_back(cz * chunk_count + cx);
        }
    }
    return indices;
}

std::vector<std::pair<std::uint32_t, TerrainChunkLods>> Terrain::buildDirtyChunks(
    std::uint32_t chunk_count, std::uint32_t chunk_resolution,
    std::span<const std::uint32_t> lod_steps, float skirt_depth) const {
    std::vector<std::pair<std::uint32_t, TerrainChunkLods>> chunks;
    const std::vector<std::uint32_t> indices = dirtyChunks(chunk_count);
    chunks.reserve(indices.size());
    for (const std::uint32_t index : indices) {
        const std::uint32_t cx = index % chunk_count;
        const std::uint32_t cz = index / chunk_count;
        chunks.emplace_back(index, buildChunk(cx, cz, chunk_count, chunk_resolution,
                                              lod_steps, skirt_depth));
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

namespace {

// 密度曲线采样：按 value 升序线性插值，两端夹到端点；density 夹到 [0,1]。
// keys 为空时返回 1（不调制）。
float sampleDensity(std::span<const VegetationDensityKey> keys, float value) {
    if (keys.empty()) {
        return 1.0f;
    }
    const auto clampDensity = [](float density) {
        return std::clamp(density, 0.0f, 1.0f);
    };
    if (value <= keys.front().value_) {
        return clampDensity(keys.front().density_);
    }
    if (value >= keys.back().value_) {
        return clampDensity(keys.back().density_);
    }
    for (std::size_t i = 0; i + 1 < keys.size(); ++i) {
        const float lower = keys[i].value_;
        const float upper = keys[i + 1].value_;
        if (value <= upper) {
            const float span = upper - lower;
            const float t = span > 1e-6f ? (value - lower) / span : 0.0f;
            return clampDensity(keys[i].density_ +
                                (keys[i + 1].density_ - keys[i].density_) * t);
        }
    }
    return clampDensity(keys.back().density_);
}

} // namespace

std::vector<VegetationPlacement> scatterVegetation(
    const Terrain& terrain, const VegetationScatterConfig& config) {
    std::vector<VegetationPlacement> placements;
    if (config.count_ == 0U) {
        return placements;
    }
    // 曲线副本按 value 升序，允许调用方乱序输入
    std::vector<VegetationDensityKey> height_curve = config.height_density_;
    std::vector<VegetationDensityKey> slope_curve = config.slope_density_;
    const auto sortCurve = [](std::vector<VegetationDensityKey>& curve) {
        std::stable_sort(curve.begin(), curve.end(),
                         [](const VegetationDensityKey& left,
                            const VegetationDensityKey& right) {
                             return left.value_ < right.value_;
                         });
    };
    sortCurve(height_curve);
    sortCurve(slope_curve);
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
            // 密度调制：高度 × 坡度；无曲线的维度不消耗随机数（保持旧结果确定性）
            if (!height_curve.empty() || !slope_curve.empty()) {
                const float density = sampleDensity(height_curve, height) *
                                      sampleDensity(slope_curve, normal.y);
                if (density <= 0.0f || random01(rng) >= density) {
                    continue;
                }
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
