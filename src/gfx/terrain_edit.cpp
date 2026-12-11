// 地形叠加编辑层实现。

#include "ow/gfx/terrain_edit.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace ow::gfx {

TerrainEditLayer::TerrainEditLayer(std::uint32_t resolution) : resolution_(resolution) {
    if (resolution_ == 0U) {
        throw std::invalid_argument("地形编辑层分辨率必须大于 0");
    }
    deltas_.assign(static_cast<std::size_t>(resolution_) * resolution_, 0.0f);
}

float TerrainEditLayer::deltaAt(std::uint32_t ix, std::uint32_t iz) const noexcept {
    if (ix >= resolution_ || iz >= resolution_) {
        return 0.0f;
    }
    return deltas_[static_cast<std::size_t>(iz) * resolution_ + ix];
}

bool TerrainEditLayer::empty() const noexcept {
    for (const float delta : deltas_) {
        if (delta != 0.0f) {
            return false;
        }
    }
    return true;
}

void TerrainEditLayer::setDelta(std::uint32_t ix, std::uint32_t iz, float delta) {
    if (applied_) {
        throw std::logic_error("地形编辑层已应用，先 revertFrom 再修改");
    }
    if (ix >= resolution_ || iz >= resolution_ || !std::isfinite(delta)) {
        return;
    }
    float& target = deltas_[static_cast<std::size_t>(iz) * resolution_ + ix];
    if (target == delta) {
        return;
    }
    target = delta;
    ++revision_;
}

void TerrainEditLayer::addBrush(const Terrain& terrain, float center_x, float center_z,
                                float radius, float delta, float falloff_power) {
    if (applied_) {
        throw std::logic_error("地形编辑层已应用，先 revertFrom 再修改");
    }
    if (resolution_ < 2U || terrain.resolution() != resolution_ || radius <= 0.0f ||
        delta == 0.0f || !std::isfinite(center_x) || !std::isfinite(center_z) ||
        !std::isfinite(radius) || !std::isfinite(delta)) {
        return;
    }
    const float size = terrain.size();
    if (size <= 0.0f) {
        return;
    }
    // 世界坐标 → 采样索引空间，与 Terrain::applyBrush 一致
    const float half = size * 0.5f;
    const float to_index = static_cast<float>(resolution_ - 1U) / size;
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
        fr = std::numeric_limits<float>::max();
    }
    const float max_index = static_cast<float>(resolution_ - 1U);
    if (fx + fr < 0.0f || fx - fr > max_index || fz + fr < 0.0f ||
        fz - fr > max_index) {
        return;
    }
    const float power =
        std::isfinite(falloff_power) ? std::max(falloff_power, 0.0f) : 1.0f;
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
            const float normalized = std::sqrt(distance_squared) / fr;
            float weight = 1.0f - std::clamp(normalized, 0.0f, 1.0f);
            weight = weight * weight * (3.0f - 2.0f * weight);
            if (weight == 0.0f) {
                continue;
            }
            if (power != 1.0f) {
                weight = std::pow(weight, power);
            }
            float& target = deltas_[static_cast<std::size_t>(iz) * resolution_ +
                                     static_cast<std::size_t>(ix)];
            const float next = target + delta * weight;
            if (next != target) {
                target = next;
                changed = true;
            }
        }
    }
    if (changed) {
        ++revision_;
    }
}

void TerrainEditLayer::applyTo(Terrain& terrain) {
    if (applied_) {
        throw std::logic_error("地形编辑层已应用，不能重复 applyTo");
    }
    if (terrain.resolution() != resolution_) {
        throw std::invalid_argument("地形编辑层分辨率与地形不一致");
    }
    const std::span<const float> heights = terrain.heights();
    for (std::uint32_t iz = 0; iz < resolution_; ++iz) {
        for (std::uint32_t ix = 0; ix < resolution_; ++ix) {
            const std::size_t index = static_cast<std::size_t>(iz) * resolution_ + ix;
            terrain.setHeight(ix, iz, heights[index] + deltas_[index]);
        }
    }
    applied_ = true;
}

void TerrainEditLayer::revertFrom(Terrain& terrain) {
    if (!applied_) {
        throw std::logic_error("地形编辑层未应用，无法 revertFrom");
    }
    if (terrain.resolution() != resolution_) {
        throw std::invalid_argument("地形编辑层分辨率与地形不一致");
    }
    const std::span<const float> heights = terrain.heights();
    for (std::uint32_t iz = 0; iz < resolution_; ++iz) {
        for (std::uint32_t ix = 0; ix < resolution_; ++ix) {
            const std::size_t index = static_cast<std::size_t>(iz) * resolution_ + ix;
            terrain.setHeight(ix, iz, heights[index] - deltas_[index]);
        }
    }
    applied_ = false;
}

void TerrainEditLayer::commitTo(Terrain& terrain) {
    applyTo(terrain);
    std::fill(deltas_.begin(), deltas_.end(), 0.0f);
    applied_ = false;
    ++revision_;
}

std::vector<float> TerrainEditLayer::snapshot() const {
    return deltas_;
}

void TerrainEditLayer::restore(std::span<const float> snapshot) {
    if (applied_) {
        throw std::logic_error("地形编辑层已应用，先 revertFrom 再恢复快照");
    }
    if (snapshot.size() != deltas_.size()) {
        throw std::invalid_argument("地形编辑层快照长度与分辨率不一致");
    }
    deltas_.assign(snapshot.begin(), snapshot.end());
    ++revision_;
}

void TerrainEditLayer::clear() {
    if (applied_) {
        throw std::logic_error("地形编辑层已应用，先 revertFrom 再清空");
    }
    std::fill(deltas_.begin(), deltas_.end(), 0.0f);
    ++revision_;
}

} // namespace ow::gfx
