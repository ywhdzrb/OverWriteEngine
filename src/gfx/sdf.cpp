// 网格 SDF 体素化实现：点到三角形最近距离 + 三角形 AABB 剪枝。

#include "ow/gfx/sdf.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace ow::gfx {
namespace {

// 点到三角形最短距离（Ericson, Real-Time Collision Detection）
float pointTriangleDistance(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b,
                            const glm::vec3& c) {
    const glm::vec3 ab = b - a;
    const glm::vec3 ac = c - a;
    const glm::vec3 ap = p - a;
    const float d1 = glm::dot(ab, ap);
    const float d2 = glm::dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) {
        return glm::length(ap);
    }
    const glm::vec3 bp = p - b;
    const float d3 = glm::dot(ab, bp);
    const float d4 = glm::dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) {
        return glm::length(bp);
    }
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = d1 / (d1 - d3);
        return glm::length(p - (a + v * ab));
    }
    const glm::vec3 cp = p - c;
    const float d5 = glm::dot(ab, cp);
    const float d6 = glm::dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) {
        return glm::length(cp);
    }
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = d2 / (d2 - d6);
        return glm::length(p - (a + w * ac));
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return glm::length(p - (b + w * (c - b)));
    }
    const float denom = 1.0f / (va + vb + vc);
    const float v = vb * denom;
    const float w = vc * denom;
    return glm::length(p - (a + ab * v + ac * w));
}

// 点到 AABB 的下界距离（剪枝用）
float pointAabbDistance(const glm::vec3& p, const glm::vec3& min, const glm::vec3& max) {
    const glm::vec3 closest = glm::clamp(p, min, max);
    return glm::length(p - closest);
}

} // namespace

SdfVolume buildMeshSdf(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices,
                       const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                       std::uint32_t resolution, const glm::vec3& albedo) {
    if (resolution < 2) {
        throw std::invalid_argument("SDF 分辨率至少为 2");
    }
    if (indices.size() % 3 != 0) {
        throw std::invalid_argument("索引数量必须是 3 的倍数");
    }
    for (const std::uint32_t index : indices) {
        if (index >= vertices.size()) {
            throw std::invalid_argument("SDF 索引越界：" + std::to_string(index));
        }
    }
    const glm::vec3 extent = bounds_max - bounds_min;
    if (extent.x <= 0.0f || extent.y <= 0.0f || extent.z <= 0.0f) {
        throw std::invalid_argument("SDF 包围盒无效");
    }

    // 预提取三角形与 AABB
    struct Triangle {
        glm::vec3 a_;
        glm::vec3 b_;
        glm::vec3 c_;
        glm::vec3 min_;
        glm::vec3 max_;
    };
    std::vector<Triangle> triangles;
    triangles.reserve(indices.size() / 3);
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const glm::vec3& a = vertices[indices[i]].position_;
        const glm::vec3& b = vertices[indices[i + 1]].position_;
        const glm::vec3& c = vertices[indices[i + 2]].position_;
        triangles.push_back(Triangle{a, b, c, glm::min(a, glm::min(b, c)),
                                     glm::max(a, glm::max(b, c))});
    }

    SdfVolume volume;
    volume.resolution_ = resolution;
    volume.bounds_min_ = bounds_min;
    volume.bounds_max_ = bounds_max;
    volume.pixels_.assign(static_cast<std::size_t>(resolution) * resolution * resolution * 4U,
                          0.0f);

    const float max_distance = glm::length(extent);
    for (std::uint32_t z = 0; z < resolution; ++z) {
        for (std::uint32_t y = 0; y < resolution; ++y) {
            for (std::uint32_t x = 0; x < resolution; ++x) {
                const glm::vec3 p =
                    bounds_min + (glm::vec3(x, y, z) + 0.5f) / static_cast<float>(resolution) *
                                     extent;
                float nearest = max_distance;
                for (const Triangle& triangle : triangles) {
                    if (pointAabbDistance(p, triangle.min_, triangle.max_) >= nearest) {
                        continue;  // 剪枝：该三角形不可能更近
                    }
                    nearest = std::min(nearest, pointTriangleDistance(p, triangle.a_,
                                                                      triangle.b_,
                                                                      triangle.c_));
                }
                const std::size_t index =
                    ((static_cast<std::size_t>(z) * resolution + y) * resolution + x) * 4U;
                volume.pixels_[index] = nearest;
                volume.pixels_[index + 1] = albedo.x;
                volume.pixels_[index + 2] = albedo.y;
                volume.pixels_[index + 3] = albedo.z;
            }
        }
    }
    return volume;
}

SdfVolume buildSceneSdf(std::span<const SdfMeshInstance> instances,
                        const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                        std::uint32_t resolution) {
    if (resolution < 2) {
        throw std::invalid_argument("SDF 分辨率至少为 2");
    }
    const glm::vec3 extent = bounds_max - bounds_min;
    if (extent.x <= 0.0f || extent.y <= 0.0f || extent.z <= 0.0f) {
        throw std::invalid_argument("SDF 包围盒无效");
    }

    struct Triangle {
        glm::vec3 a_;
        glm::vec3 b_;
        glm::vec3 c_;
        glm::vec3 min_;
        glm::vec3 max_;
    };
    struct Instance {
        std::vector<Triangle> triangles_;
        glm::vec3 min_;
        glm::vec3 max_;
        glm::vec3 albedo_;
    };
    std::vector<Instance> prepared;
    prepared.reserve(instances.size());
    for (const SdfMeshInstance& instance : instances) {
        if (instance.indices_.size() % 3 != 0) {
            throw std::invalid_argument("SDF 索引数量必须是 3 的倍数");
        }
        Instance item;
        item.albedo_ = instance.albedo_;
        item.min_ = glm::vec3(std::numeric_limits<float>::max());
        item.max_ = glm::vec3(std::numeric_limits<float>::lowest());
        for (std::size_t i = 0; i + 2 < instance.indices_.size(); i += 3) {
            const std::uint32_t ia = instance.indices_[i];
            const std::uint32_t ib = instance.indices_[i + 1];
            const std::uint32_t ic = instance.indices_[i + 2];
            if (ia >= instance.vertices_.size() || ib >= instance.vertices_.size() ||
                ic >= instance.vertices_.size()) {
                throw std::invalid_argument("SDF 索引越界");
            }
            const auto world = [&](std::uint32_t index) {
                return glm::vec3(instance.transform_ *
                                 glm::vec4(instance.vertices_[index].position_, 1.0f));
            };
            const glm::vec3 a = world(ia);
            const glm::vec3 b = world(ib);
            const glm::vec3 c = world(ic);
            item.triangles_.push_back(Triangle{a, b, c, glm::min(a, glm::min(b, c)),
                                               glm::max(a, glm::max(b, c))});
            item.min_ = glm::min(item.min_, glm::min(a, glm::min(b, c)));
            item.max_ = glm::max(item.max_, glm::max(a, glm::max(b, c)));
        }
        prepared.push_back(std::move(item));
    }

    SdfVolume volume;
    volume.resolution_ = resolution;
    volume.bounds_min_ = bounds_min;
    volume.bounds_max_ = bounds_max;
    volume.pixels_.assign(static_cast<std::size_t>(resolution) * resolution * resolution * 4U,
                          0.0f);
    const float max_distance = glm::length(extent);
    for (std::uint32_t z = 0; z < resolution; ++z) {
        for (std::uint32_t y = 0; y < resolution; ++y) {
            for (std::uint32_t x = 0; x < resolution; ++x) {
                const glm::vec3 p =
                    bounds_min + (glm::vec3(x, y, z) + 0.5f) / static_cast<float>(resolution) *
                                     extent;
                float nearest = max_distance;
                glm::vec3 albedo(0.0f);
                for (const Instance& instance : prepared) {
                    if (pointAabbDistance(p, instance.min_, instance.max_) >= nearest) {
                        continue;
                    }
                    for (const Triangle& triangle : instance.triangles_) {
                        if (pointAabbDistance(p, triangle.min_, triangle.max_) >= nearest) {
                            continue;
                        }
                        const float distance = pointTriangleDistance(p, triangle.a_, triangle.b_,
                                                                     triangle.c_);
                        if (distance < nearest) {
                            nearest = distance;
                            albedo = instance.albedo_;
                        }
                    }
                }
                const std::size_t index =
                    ((static_cast<std::size_t>(z) * resolution + y) * resolution + x) * 4U;
                volume.pixels_[index] = nearest;
                volume.pixels_[index + 1] = albedo.x;
                volume.pixels_[index + 2] = albedo.y;
                volume.pixels_[index + 3] = albedo.z;
            }
        }
    }
    return volume;
}

} // namespace ow::gfx
