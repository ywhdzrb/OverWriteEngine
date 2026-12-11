// 网格 SDF 体素化实现：点到三角形最近距离 + 三角形 AABB 剪枝 + 增量更新。

#include "ow/gfx/sdf.hpp"

#include "ow/gfx/mesh_component.hpp"
#include "ow/scene/scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>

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

// 八面体编码切线参考方向：子午线投影到 [-1,1]² 后量化到 [1,255]
// （低字节 0 保留为「未构建」哨兵，shader 据此回退任意切线基）。
glm::u8vec2 encodeTangentOct(const glm::vec3& direction) {
    glm::vec3 n = direction;
    const float length = glm::length(n);
    n = length > 1e-6f ? n / length : glm::vec3(1.0f, 0.0f, 0.0f);
    n /= std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
    if (n.z < 0.0f) {
        const float x = n.x;
        const float y = n.y;
        n.x = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        n.y = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
    }
    const auto quantize = [](float value) {
        return static_cast<std::uint8_t>(
            std::clamp(std::lround((value + 1.0f) * 127.0f) + 1L, 1L, 255L));
    };
    return {quantize(n.x), quantize(n.y)};
}

// 参考切线的世界空间方向：只应用变换的旋转/缩放部分并归一化
glm::vec3 transformTangent(const glm::mat4& transform, const glm::vec3& tangent) {
    const glm::vec3 world = glm::mat3(transform) * tangent;
    const float length = glm::length(world);
    return length > 1e-6f ? world / length : glm::vec3(1.0f, 0.0f, 0.0f);
}

// 从三角形位置与顶点 UV 推导局部空间切线（经典 UV 梯度法）。
// UV 退化（面积≈0）或结果退化时返回零向量，由调用方回退实例参考切线。
glm::vec3 triangleTangent(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c,
                          const glm::vec2& uv0, const glm::vec2& uv1,
                          const glm::vec2& uv2) {
    const glm::vec2 duv1 = uv1 - uv0;
    const glm::vec2 duv2 = uv2 - uv0;
    const float determinant = duv1.x * duv2.y - duv2.x * duv1.y;
    if (std::abs(determinant) < 1e-8f) {
        return glm::vec3(0.0f);
    }
    const float inverse = 1.0f / determinant;
    const glm::vec3 tangent = ((b - a) * duv2.y - (c - a) * duv1.y) * inverse;
    const float length = glm::length(tangent);
    return length > 1e-6f ? tangent / length : glm::vec3(0.0f);
}

// 写一个体素的切线编码（含并行数组缺失时的安全检查）
void writeTangentOct(std::vector<std::uint8_t>& tangent, std::size_t voxel,
                     const glm::vec3& direction) {
    if (tangent.size() < (voxel + 1U) * 2U) {
        return;
    }
    const glm::u8vec2 encoded = encodeTangentOct(direction);
    tangent[voxel * 2U] = encoded.x;
    tangent[voxel * 2U + 1U] = encoded.y;
}

using Triangle = SdfTriangle;
using PreparedInstance = SdfPreparedInstance;

// 实例变换后三角形与包围盒（增量更新与全量构建共用同一数据路径）
std::vector<PreparedInstance> prepareSceneInstances(std::span<const SdfMeshInstance> instances) {
    if (instances.size() > 65535U) {
        throw std::invalid_argument("SDF 实例数量超过 65535（最近索引为 uint16）");
    }
    std::vector<PreparedInstance> prepared;
    prepared.reserve(instances.size());
    for (const SdfMeshInstance& instance : instances) {
        if (instance.indices_.size() % 3 != 0) {
            throw std::invalid_argument("SDF 索引数量必须是 3 的倍数");
        }
        if (instance.indices_.empty()) {
            throw std::invalid_argument("SDF 实例没有三角形");
        }
        PreparedInstance result;
        result.albedo_ = instance.albedo_;
        result.emission_ = instance.emission_;
        result.albedo_layer_ = instance.albedo_layer_;
        result.uv_scale_ = instance.uv_scale_;
        result.tangent_ = transformTangent(instance.transform_, instance.tangent_);
        result.min_ = glm::vec3(std::numeric_limits<float>::max());
        result.max_ = glm::vec3(-std::numeric_limits<float>::max());
        result.triangles_.reserve(instance.indices_.size() / 3);
        for (std::size_t i = 0; i + 2 < instance.indices_.size(); i += 3) {
            std::uint32_t indices[3] = {instance.indices_[i], instance.indices_[i + 1],
                                        instance.indices_[i + 2]};
            glm::vec3 positions[3];
            glm::vec2 uvs[3];
            for (int k = 0; k < 3; ++k) {
                if (indices[k] >= instance.vertices_.size()) {
                    throw std::invalid_argument("SDF 索引越界：" +
                                                std::to_string(indices[k]));
                }
                const glm::vec4 world = instance.transform_ *
                                        glm::vec4(instance.vertices_[indices[k]].position_, 1.0f);
                positions[k] = glm::vec3(world);
                uvs[k] = instance.vertices_[indices[k]].uv_;
            }
            // 逐三角形切线：UV 梯度法推导后转到世界空间；
            // UV 退化时用实例参考切线回退
            glm::vec3 tangent = triangleTangent(
                instance.vertices_[indices[0]].position_,
                instance.vertices_[indices[1]].position_,
                instance.vertices_[indices[2]].position_, uvs[0], uvs[1], uvs[2]);
            tangent = glm::dot(tangent, tangent) > 1e-8f
                          ? transformTangent(instance.transform_, tangent)
                          : result.tangent_;
            Triangle triangle{positions[0], positions[1], positions[2],
                              glm::min(positions[0], glm::min(positions[1], positions[2])),
                              glm::max(positions[0], glm::max(positions[1], positions[2])),
                              tangent};
            result.min_ = glm::min(result.min_, triangle.min_);
            result.max_ = glm::max(result.max_, triangle.max_);
            result.triangles_.push_back(triangle);
        }
        prepared.push_back(std::move(result));
    }
    return prepared;
}

struct VoxelSample {
    float distance_ = 0.0f;
    glm::vec3 albedo_{0.0f};
    glm::vec3 emission_{0.0f};
    std::uint32_t instance_ = 0xFFFFFFFFu;  // 0xFFFFFFFF = 没有命中
    // 最近实例的材质纹理层索引（0 = 单色 albedo）
    std::uint32_t layer_ = 0;
    // 最近实例的 UV 缩放（写回时编码为 uint8）
    float uv_scale_ = 0.25f;
    // 最近实例的世界空间参考切线（写回时编码为八面体 uint8 对）
    glm::vec3 tangent_{1.0f, 0.0f, 0.0f};
    bool triangle_tested_ = false;         // 是否至少做过一次三角形距离
};

const PreparedInstance& preparedRef(const PreparedInstance& instance) noexcept {
    return instance;
}
const PreparedInstance& preparedRef(const PreparedInstance* instance) noexcept {
    return *instance;
}

// 单个世界坐标的最近实例采样（AABB 剪枝；与全量构建/增量更新共用）。
// 容器可为 vector<PreparedInstance> 或 vector<const PreparedInstance*>。
template <typename Container>
VoxelSample sampleSceneVoxel(const Container& prepared, const glm::vec3& p,
                             float max_distance) {
    VoxelSample sample;
    sample.distance_ = max_distance;
    for (std::uint32_t instance = 0; instance < prepared.size(); ++instance) {
        const PreparedInstance& candidate = preparedRef(prepared[instance]);
        if (pointAabbDistance(p, candidate.min_, candidate.max_) >= sample.distance_) {
            continue;
        }
        for (const Triangle& triangle : candidate.triangles_) {
            if (pointAabbDistance(p, triangle.min_, triangle.max_) >= sample.distance_) {
                continue;
            }
            sample.triangle_tested_ = true;
            const float distance =
                pointTriangleDistance(p, triangle.a_, triangle.b_, triangle.c_);
            if (distance < sample.distance_) {
                sample.distance_ = distance;
                sample.albedo_ = candidate.albedo_;
                sample.emission_ = candidate.emission_;
                sample.layer_ = candidate.albedo_layer_;
                sample.uv_scale_ = candidate.uv_scale_;
                sample.tangent_ = triangle.tangent_;
                sample.instance_ = instance;
            }
        }
    }
    return sample;
}

void validateVolumeExtent(const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                          std::uint32_t resolution) {
    if (resolution < 2) {
        throw std::invalid_argument("SDF 分辨率至少为 2");
    }
    const glm::vec3 extent = bounds_max - bounds_min;
    if (extent.x <= 0.0f || extent.y <= 0.0f || extent.z <= 0.0f) {
        throw std::invalid_argument("SDF 包围盒无效");
    }
}

} // namespace

struct SdfInstanceCache::Impl {
    struct GeometryKey {
        const void* vertices_ = nullptr;
        std::size_t vertex_count_ = 0;
        const void* indices_ = nullptr;
        std::size_t index_count_ = 0;
        std::uint64_t revision_ = 0;
        bool operator==(const GeometryKey&) const noexcept = default;
    };

    struct GeometryKeyHash {
        std::size_t operator()(const GeometryKey& key) const noexcept {
            std::size_t hash = std::hash<const void*>{}(key.vertices_);
            const auto mix = [&hash](std::size_t value) {
                hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6U) + (hash >> 2U);
            };
            mix(std::hash<const void*>{}(key.indices_));
            mix(key.vertex_count_);
            mix(key.index_count_);
            mix(static_cast<std::size_t>(key.revision_));
            return hash;
        }
    };

    struct LocalGeometry {
        GeometryKey key_;
        std::vector<SdfTriangle> triangles_;  // a/b/c 为局部空间顶点
    };

    struct Entry {
        std::shared_ptr<const LocalGeometry> geometry_;
        glm::mat4 transform_{1.0f};
        glm::vec3 albedo_{0.0f};
        glm::vec3 emission_{0.0f};
        std::shared_ptr<const SdfPreparedInstance> world_;
        std::uint32_t albedo_layer_ = 0;
        float uv_scale_ = 0.25f;
        glm::vec3 tangent_{1.0f, 0.0f, 0.0f};
        std::size_t generation_ = 0;
    };

    // 局部几何按几何身份共享（UE 的 per-mesh SDF card 缓存）
    std::shared_ptr<const LocalGeometry> findOrBuildGeometry(
        const SdfMeshInstance& instance, SdfInstanceCache::Stats& stats) {
        const GeometryKey key{instance.vertices_.data(), instance.vertices_.size(),
                              instance.indices_.data(), instance.indices_.size(),
                              instance.mesh_revision_};
        const auto it = geometry_.find(key);
        if (it != geometry_.end()) {
            if (std::shared_ptr<const LocalGeometry> cached = it->second.lock();
                cached != nullptr) {
                return cached;
            }
        }
        auto local = std::make_shared<LocalGeometry>();
        local->key_ = key;
        local->triangles_.reserve(instance.indices_.size() / 3);
        for (std::size_t i = 0; i + 2 < instance.indices_.size(); i += 3) {
            std::uint32_t indices[3] = {instance.indices_[i], instance.indices_[i + 1],
                                        instance.indices_[i + 2]};
            glm::vec3 positions[3];
            glm::vec2 uvs[3];
            for (int k = 0; k < 3; ++k) {
                if (indices[k] >= instance.vertices_.size()) {
                    throw std::invalid_argument("SDF 索引越界：" +
                                                std::to_string(indices[k]));
                }
                positions[k] = instance.vertices_[indices[k]].position_;
                uvs[k] = instance.vertices_[indices[k]].uv_;
            }
            // 零切线表示 UV 退化；几何缓存跨实例共享，实例回退值在
            // transformGeometry 中补充
            local->triangles_.push_back(
                SdfTriangle{positions[0], positions[1], positions[2],
                            glm::min(positions[0], glm::min(positions[1], positions[2])),
                            glm::max(positions[0], glm::max(positions[1], positions[2])),
                            triangleTangent(positions[0], positions[1], positions[2],
                                            uvs[0], uvs[1], uvs[2])});
        }
        geometry_[key] = local;
        ++stats.geometry_builds_;
        stats.rebuilt_triangles_ += local->triangles_.size();
        return local;
    }

    // 只做局部 → 世界的矩阵变换（不重新读取顶点/索引）
    std::shared_ptr<const SdfPreparedInstance> transformGeometry(
        const LocalGeometry& local, const glm::mat4& transform, const glm::vec3& albedo,
        const glm::vec3& emission, std::uint32_t albedo_layer, float uv_scale,
        const glm::vec3& tangent, SdfInstanceCache::Stats& stats) {
        auto prepared = std::make_shared<SdfPreparedInstance>();
        prepared->albedo_ = albedo;
        prepared->emission_ = emission;
        prepared->albedo_layer_ = albedo_layer;
        prepared->uv_scale_ = uv_scale;
        prepared->tangent_ = tangent;
        prepared->min_ = glm::vec3(std::numeric_limits<float>::max());
        prepared->max_ = glm::vec3(-std::numeric_limits<float>::max());
        prepared->triangles_.reserve(local.triangles_.size());
        for (const SdfTriangle& triangle : local.triangles_) {
            const glm::vec3 a = glm::vec3(transform * glm::vec4(triangle.a_, 1.0f));
            const glm::vec3 b = glm::vec3(transform * glm::vec4(triangle.b_, 1.0f));
            const glm::vec3 c = glm::vec3(transform * glm::vec4(triangle.c_, 1.0f));
            const SdfTriangle world{
                a, b, c, glm::min(a, glm::min(b, c)), glm::max(a, glm::max(b, c)),
                glm::dot(triangle.tangent_, triangle.tangent_) > 1e-8f
                    ? transformTangent(transform, triangle.tangent_)
                    : tangent};
            prepared->min_ = glm::min(prepared->min_, world.min_);
            prepared->max_ = glm::max(prepared->max_, world.max_);
            prepared->triangles_.push_back(world);
        }
        stats.transformed_triangles_ += local.triangles_.size();
        return prepared;
    }

    static bool sameTransform(const glm::mat4& a, const glm::mat4& b) noexcept {
        return std::memcmp(&a, &b, sizeof(glm::mat4)) == 0;
    }

    std::unordered_map<GeometryKey, std::weak_ptr<const LocalGeometry>, GeometryKeyHash>
        geometry_;
    std::unordered_map<std::uint64_t, Entry> instances_;
    // 无稳定 ID 的实例无法跨次复用，但本轮必须持有其世界三角形
    std::vector<std::shared_ptr<const SdfPreparedInstance>> untracked_;
    std::size_t generation_ = 0;
    SdfInstanceCache::Stats last_stats_{};
};

SdfInstanceCache::SdfInstanceCache() : impl_(std::make_unique<Impl>()) {}
SdfInstanceCache::~SdfInstanceCache() = default;
SdfInstanceCache::SdfInstanceCache(SdfInstanceCache&&) noexcept = default;
SdfInstanceCache& SdfInstanceCache::operator=(SdfInstanceCache&&) noexcept = default;

void SdfInstanceCache::clear() {
    impl_->geometry_.clear();
    impl_->instances_.clear();
    impl_->untracked_.clear();
    impl_->generation_ = 0;
    impl_->last_stats_ = Stats{};
}

const SdfInstanceCache::Stats& SdfInstanceCache::lastStats() const noexcept {
    return impl_->last_stats_;
}

std::vector<const SdfPreparedInstance*> SdfInstanceCache::prepare(
    std::span<const SdfMeshInstance> instances) {
    if (instances.size() > 65535U) {
        throw std::invalid_argument("SDF 实例数量超过 65535（最近索引为 uint16）");
    }
    Impl& impl = *impl_;
    SdfInstanceCache::Stats stats{};
    impl.untracked_.clear();
    ++impl.generation_;
    std::vector<const SdfPreparedInstance*> result;
    result.reserve(instances.size());

    for (const SdfMeshInstance& instance : instances) {
        if (instance.indices_.size() % 3 != 0) {
            throw std::invalid_argument("SDF 索引数量必须是 3 的倍数");
        }
        if (instance.indices_.empty()) {
            throw std::invalid_argument("SDF 实例没有三角形");
        }
        std::shared_ptr<const Impl::LocalGeometry> local =
            impl.findOrBuildGeometry(instance, stats);

        if (instance.id_ == 0) {
            // 无稳定 ID：几何可共享，但实例状态无法跨次复用
            impl.untracked_.push_back(impl.transformGeometry(
                *local, instance.transform_, instance.albedo_, instance.emission_,
                instance.albedo_layer_, instance.uv_scale_,
                transformTangent(instance.transform_, instance.tangent_), stats));
            result.push_back(impl.untracked_.back().get());
            ++stats.rebuilt_instances_;
            continue;
        }

        Impl::Entry& entry = impl.instances_[instance.id_];
        if (entry.generation_ == impl.generation_) {
            // 重复 ID：不缓存该实例，避免两个实例互相覆盖同一槽位
            impl.untracked_.push_back(impl.transformGeometry(
                *local, instance.transform_, instance.albedo_, instance.emission_,
                instance.albedo_layer_, instance.uv_scale_,
                transformTangent(instance.transform_, instance.tangent_), stats));
            result.push_back(impl.untracked_.back().get());
            ++stats.rebuilt_instances_;
            continue;
        }
        const bool geometry_same = entry.world_ != nullptr && entry.geometry_ == local;
        const glm::vec3 world_tangent =
            transformTangent(instance.transform_, instance.tangent_);
        const bool fully_same =
            geometry_same && Impl::sameTransform(entry.transform_, instance.transform_) &&
            entry.albedo_ == instance.albedo_ && entry.emission_ == instance.emission_ &&
            entry.albedo_layer_ == instance.albedo_layer_ &&
            entry.uv_scale_ == instance.uv_scale_ && entry.tangent_ == world_tangent;
        entry.generation_ = impl.generation_;
        if (fully_same) {
            ++stats.reused_instances_;
            result.push_back(entry.world_.get());
            continue;
        }
        if (geometry_same) {
            ++stats.transformed_instances_;
        } else {
            ++stats.rebuilt_instances_;
        }
        entry.world_ = impl.transformGeometry(*local, instance.transform_, instance.albedo_,
                                              instance.emission_, instance.albedo_layer_,
                                              instance.uv_scale_, world_tangent, stats);
        entry.geometry_ = std::move(local);
        entry.transform_ = instance.transform_;
        entry.albedo_ = instance.albedo_;
        entry.emission_ = instance.emission_;
        entry.albedo_layer_ = instance.albedo_layer_;
        entry.uv_scale_ = instance.uv_scale_;
        entry.tangent_ = world_tangent;
        result.push_back(entry.world_.get());
    }

    // 逐出本轮未出现的实例；局部几何由 weak_ptr 自然过期
    for (auto it = impl.instances_.begin(); it != impl.instances_.end();) {
        if (it->second.generation_ != impl.generation_) {
            it = impl.instances_.erase(it);
            ++stats.evicted_instances_;
        } else {
            ++it;
        }
    }
    for (auto it = impl.geometry_.begin(); it != impl.geometry_.end();) {
        if (it->second.expired()) {
            it = impl.geometry_.erase(it);
        } else {
            ++it;
        }
    }
    impl.last_stats_ = stats;
    return result;
}

SdfVolume buildMeshSdf(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices,
                       const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                       std::uint32_t resolution, const glm::vec3& albedo) {
    validateVolumeExtent(bounds_min, bounds_max, resolution);
    if (indices.size() % 3 != 0) {
        throw std::invalid_argument("索引数量必须是 3 的倍数");
    }
    for (const std::uint32_t index : indices) {
        if (index >= vertices.size()) {
            throw std::invalid_argument("SDF 索引越界：" + std::to_string(index));
        }
    }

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
    volume.emission_.assign(volume.pixels_.size(), 0.0f);
    volume.layer_.assign(volume.pixels_.size() / 4U, 0U);
    volume.uv_scale_.assign(volume.pixels_.size() / 4U, 0U);
    volume.tangent_.assign(volume.pixels_.size() / 2U, 0U);

    const glm::vec3 extent = bounds_max - bounds_min;
    const float max_distance = glm::length(extent);
    volume.field_limit_ = max_distance;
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
                        std::uint32_t resolution, float max_distance) {
    validateVolumeExtent(bounds_min, bounds_max, resolution);
    const std::vector<PreparedInstance> prepared = prepareSceneInstances(instances);

    SdfVolume volume;
    volume.resolution_ = resolution;
    volume.bounds_min_ = bounds_min;
    volume.bounds_max_ = bounds_max;
    const std::size_t voxel_count =
        static_cast<std::size_t>(resolution) * resolution * resolution;
    volume.pixels_.assign(voxel_count * 4U, 0.0f);
    volume.emission_.assign(voxel_count * 4U, 0.0f);
    volume.nearest_.assign(voxel_count, 0xFFFFU);
    volume.layer_.assign(voxel_count, 0U);
    volume.uv_scale_.assign(voxel_count, 0U);
    volume.tangent_.assign(voxel_count * 2U, 0U);
    volume.instance_count_ = static_cast<std::uint32_t>(instances.size());

    const glm::vec3 extent = bounds_max - bounds_min;
    const glm::vec3 voxel = extent / static_cast<float>(resolution);
    // 全局体素格点索引：对齐体积的同一世界格点计算逐位一致（重叠复用前提）
    const glm::vec3 grid_origin = bounds_min / voxel;
    const float diagonal = glm::length(extent);
    const float field_limit =
        max_distance > 0.0f ? std::min(max_distance, diagonal) : diagonal;
    volume.field_limit_ = field_limit;
    for (std::uint32_t z = 0; z < resolution; ++z) {
        for (std::uint32_t y = 0; y < resolution; ++y) {
            for (std::uint32_t x = 0; x < resolution; ++x) {
                const glm::vec3 p =
                    (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel;
                const VoxelSample sample = sampleSceneVoxel(prepared, p, field_limit);
                const std::size_t voxel =
                    (static_cast<std::size_t>(z) * resolution + y) * resolution + x;
                volume.pixels_[voxel * 4U] = sample.distance_;
                volume.pixels_[voxel * 4U + 1U] = sample.albedo_.x;
                volume.pixels_[voxel * 4U + 2U] = sample.albedo_.y;
                volume.pixels_[voxel * 4U + 3U] = sample.albedo_.z;
                volume.emission_[voxel * 4U] = sample.emission_.x;
                volume.emission_[voxel * 4U + 1U] = sample.emission_.y;
                volume.emission_[voxel * 4U + 2U] = sample.emission_.z;
                volume.emission_[voxel * 4U + 3U] = 0.0f;
                volume.nearest_[voxel] =
                    sample.instance_ == 0xFFFFFFFFu ? 0xFFFFU
                                                    : static_cast<std::uint16_t>(sample.instance_);
                volume.layer_[voxel] = static_cast<std::uint8_t>(sample.layer_);
                volume.uv_scale_[voxel] = static_cast<std::uint8_t>(std::clamp(
                    std::lround(sample.uv_scale_ * 100.0f), 0L, 255L));
                writeTangentOct(volume.tangent_, voxel, sample.tangent_);
            }
        }
    }
    return volume;
}


namespace {

// 重算脏体素并返回包围盒（调用方已更新最近索引平移等元数据）
SdfDirtyRegion recomputeDirtyVoxels(SdfVolume& volume,
                                    const std::vector<PreparedInstance>& prepared,
                                    const std::vector<std::uint8_t>& dirty) {
    const glm::vec3 extent = volume.bounds_max_ - volume.bounds_min_;
    const glm::vec3 voxel_size = extent / static_cast<float>(volume.resolution_);
    const glm::vec3 grid_origin = volume.bounds_min_ / voxel_size;
    const float max_distance = glm::length(extent);
    SdfDirtyRegion region;
    region.min_ = glm::uvec3(volume.resolution_);
    region.max_ = glm::uvec3(0U);
    for (std::uint32_t z = 0; z < volume.resolution_; ++z) {
        for (std::uint32_t y = 0; y < volume.resolution_; ++y) {
            for (std::uint32_t x = 0; x < volume.resolution_; ++x) {
                const std::size_t voxel =
                    (static_cast<std::size_t>(z) * volume.resolution_ + y) *
                        volume.resolution_ +
                    x;
                if (dirty[voxel] == 0U) {
                    continue;
                }
                const glm::vec3 p =
                    (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel_size;
                const VoxelSample sample = sampleSceneVoxel(prepared, p, max_distance);
                volume.pixels_[voxel * 4U] = sample.distance_;
                volume.pixels_[voxel * 4U + 1U] = sample.albedo_.x;
                volume.pixels_[voxel * 4U + 2U] = sample.albedo_.y;
                volume.pixels_[voxel * 4U + 3U] = sample.albedo_.z;
                volume.emission_[voxel * 4U] = sample.emission_.x;
                volume.emission_[voxel * 4U + 1U] = sample.emission_.y;
                volume.emission_[voxel * 4U + 2U] = sample.emission_.z;
                volume.emission_[voxel * 4U + 3U] = 0.0f;
                volume.nearest_[voxel] =
                    sample.instance_ == 0xFFFFFFFFu
                        ? 0xFFFFU
                        : static_cast<std::uint16_t>(sample.instance_);
                volume.layer_[voxel] = static_cast<std::uint8_t>(sample.layer_);
                volume.uv_scale_[voxel] = static_cast<std::uint8_t>(std::clamp(
                    std::lround(sample.uv_scale_ * 100.0f), 0L, 255L));
                writeTangentOct(volume.tangent_, voxel, sample.tangent_);
                region.valid_ = true;
                region.min_ = glm::min(region.min_, glm::uvec3(x, y, z));
                region.max_ = glm::max(region.max_, glm::uvec3(x, y, z));
            }
        }
    }
    return region;
}

} // namespace

SdfDirtyRegion updateSceneSdf(SdfVolume& volume, std::span<const SdfMeshInstance> instances,
                              std::uint32_t instance_index) {
    if (volume.resolution_ < 2) {
        throw std::invalid_argument("SDF 体积无效：分辨率不足");
    }
    const std::size_t voxel_count = static_cast<std::size_t>(volume.resolution_) *
                                    volume.resolution_ * volume.resolution_;
    if (volume.nearest_.size() != voxel_count) {
        throw std::invalid_argument("SDF 体积缺少最近实例索引（需由 buildSceneSdf 生成）");
    }
    if (instance_index >= instances.size()) {
        throw std::invalid_argument("SDF 增量更新实例索引越界");
    }
    if (volume.instance_count_ != instances.size()) {
        throw std::invalid_argument("SDF 增量更新的实例列表长度与体积不一致（插入/删除需用专用接口）");
    }
    const std::vector<PreparedInstance> prepared = prepareSceneInstances(instances);
    const PreparedInstance& moved = prepared[instance_index];

    const glm::vec3 extent = volume.bounds_max_ - volume.bounds_min_;
    const glm::vec3 voxel_size = extent / static_cast<float>(volume.resolution_);
    const glm::vec3 grid_origin = volume.bounds_min_ / voxel_size;

    // 标记受影响体素：旧最近实例索引命中，或新包围盒可能成为最近
    std::vector<std::uint8_t> dirty(voxel_count, 0U);
    for (std::uint32_t z = 0; z < volume.resolution_; ++z) {
        for (std::uint32_t y = 0; y < volume.resolution_; ++y) {
            for (std::uint32_t x = 0; x < volume.resolution_; ++x) {
                const std::size_t voxel =
                    (static_cast<std::size_t>(z) * volume.resolution_ + y) *
                        volume.resolution_ +
                    x;
                bool affected = volume.nearest_[voxel] == instance_index;
                if (!affected) {
                    const glm::vec3 p =
                        (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel_size;
                    const float lower_bound = pointAabbDistance(p, moved.min_, moved.max_);
                    // 存储距离是"其他实例"的最近距离（旧实例不是最近），
                    // 新实例若可能更近则必须重算
                    affected = lower_bound <= volume.pixels_[voxel * 4U] + voxel_size.x * 0.01f;
                }
                dirty[voxel] = affected ? 1U : 0U;
            }
        }
    }

    return recomputeDirtyVoxels(volume, prepared, dirty);
}

SdfDirtyRegion insertSceneSdfInstance(SdfVolume& volume,
                                      std::span<const SdfMeshInstance> instances,
                                      std::uint32_t inserted_index) {
    const std::size_t voxel_count = static_cast<std::size_t>(volume.resolution_) *
                                    volume.resolution_ * volume.resolution_;
    if (volume.nearest_.size() != voxel_count) {
        throw std::invalid_argument("SDF 体积缺少最近实例索引（需由 buildSceneSdf 生成）");
    }
    if (instances.size() != static_cast<std::size_t>(volume.instance_count_) + 1U) {
        throw std::invalid_argument("SDF 插入实例：列表长度应为原数量 + 1");
    }
    if (inserted_index > volume.instance_count_) {
        throw std::invalid_argument("SDF 插入实例索引越界");
    }
    const std::vector<PreparedInstance> prepared = prepareSceneInstances(instances);
    const PreparedInstance& inserted = prepared[inserted_index];

    const glm::vec3 extent = volume.bounds_max_ - volume.bounds_min_;
    const glm::vec3 voxel_size = extent / static_cast<float>(volume.resolution_);
    const glm::vec3 grid_origin = volume.bounds_min_ / voxel_size;
    std::vector<std::uint8_t> dirty(voxel_count, 0U);
    for (std::uint32_t z = 0; z < volume.resolution_; ++z) {
        for (std::uint32_t y = 0; y < volume.resolution_; ++y) {
            for (std::uint32_t x = 0; x < volume.resolution_; ++x) {
                const std::size_t voxel =
                    (static_cast<std::size_t>(z) * volume.resolution_ + y) *
                        volume.resolution_ +
                    x;
                std::uint16_t& nearest = volume.nearest_[voxel];
                if (nearest != 0xFFFFU &&
                    static_cast<std::uint32_t>(nearest) >= inserted_index) {
                    ++nearest;  // 原实例整体后移一位
                }
                const glm::vec3 p =
                    (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel_size;
                const float lower_bound = pointAabbDistance(p, inserted.min_, inserted.max_);
                if (lower_bound <= volume.pixels_[voxel * 4U] + voxel_size.x * 0.01f) {
                    dirty[voxel] = 1U;
                }
            }
        }
    }
    ++volume.instance_count_;
    return recomputeDirtyVoxels(volume, prepared, dirty);
}

SdfDirtyRegion removeSceneSdfInstance(SdfVolume& volume,
                                      std::span<const SdfMeshInstance> instances,
                                      std::uint32_t removed_index) {
    const std::size_t voxel_count = static_cast<std::size_t>(volume.resolution_) *
                                    volume.resolution_ * volume.resolution_;
    if (volume.nearest_.size() != voxel_count) {
        throw std::invalid_argument("SDF 体积缺少最近实例索引（需由 buildSceneSdf 生成）");
    }
    if (instances.size() + 1U != static_cast<std::size_t>(volume.instance_count_)) {
        throw std::invalid_argument("SDF 删除实例：列表长度应为原数量 - 1");
    }
    if (removed_index >= volume.instance_count_) {
        throw std::invalid_argument("SDF 删除实例索引越界");
    }
    const std::vector<PreparedInstance> prepared = prepareSceneInstances(instances);

    std::vector<std::uint8_t> dirty(voxel_count, 0U);
    for (std::size_t voxel = 0; voxel < voxel_count; ++voxel) {
        std::uint16_t& nearest = volume.nearest_[voxel];
        if (nearest == removed_index) {
            dirty[voxel] = 1U;  // 被删除实例原本是最近：重算剩余实例
        } else if (nearest != 0xFFFFU && nearest > removed_index) {
            --nearest;  // 后续实例索引前移
        }
    }
    --volume.instance_count_;
    return recomputeDirtyVoxels(volume, prepared, dirty);
}

SdfVolume buildSceneSdfWithReuse(const SdfVolume& previous,
                                 std::span<const SdfMeshInstance> instances,
                                 const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                                 std::uint32_t resolution, std::size_t* reused_voxels,
                                 std::size_t* skipped_voxels, float max_distance) {
    if (reused_voxels != nullptr) {
        *reused_voxels = 0;
    }
    if (skipped_voxels != nullptr) {
        *skipped_voxels = 0;
    }
    validateVolumeExtent(bounds_min, bounds_max, resolution);
    const std::size_t voxel_count =
        static_cast<std::size_t>(resolution) * resolution * resolution;
    const glm::vec3 extent = bounds_max - bounds_min;
    const glm::vec3 voxel = extent / static_cast<float>(resolution);

    // 旧体积必须与新体积同一分辨率、同一体素尺寸且网格对齐，否则全量重建
    bool reusable = previous.resolution_ == resolution &&
                    previous.nearest_.size() == voxel_count &&
                    previous.pixels_.size() == voxel_count * 4U;
    if (reusable) {
        const glm::vec3 previous_voxel =
            (previous.bounds_max_ - previous.bounds_min_) / static_cast<float>(resolution);
        reusable = glm::length(previous_voxel - voxel) < 1e-5f;
    }
    glm::ivec3 shift{0};
    if (reusable) {
        // 新体积相对旧体积的整数体素偏移：source = new + shift
        const glm::vec3 offset_voxels = (bounds_min - previous.bounds_min_) / voxel;
        const glm::vec3 rounded = glm::round(offset_voxels);
        reusable = glm::length(offset_voxels - rounded) < 1e-3f;
        shift = glm::ivec3(rounded);
    }
    if (!reusable) {
        return buildSceneSdf(instances, bounds_min, bounds_max, resolution, max_distance);
    }

    const std::vector<PreparedInstance> prepared = prepareSceneInstances(instances);
    SdfVolume volume;
    volume.resolution_ = resolution;
    volume.bounds_min_ = bounds_min;
    volume.bounds_max_ = bounds_max;
    volume.pixels_.assign(voxel_count * 4U, 0.0f);
    volume.emission_.assign(voxel_count * 4U, 0.0f);
    volume.nearest_.assign(voxel_count, 0xFFFFU);
    volume.layer_.assign(voxel_count, 0U);
    volume.uv_scale_.assign(voxel_count, 0U);
    volume.tangent_.assign(voxel_count * 2U, 0U);
    volume.instance_count_ = static_cast<std::uint32_t>(instances.size());

    const glm::vec3 grid_origin = bounds_min / voxel;
    const float diagonal = glm::length(extent);
    const float field_limit =
        max_distance > 0.0f ? std::min(max_distance, diagonal) : diagonal;
    volume.field_limit_ = field_limit;
    const int resolution_i = static_cast<int>(resolution);
    std::size_t reused = 0;
    std::size_t skipped = 0;
    for (std::uint32_t z = 0; z < resolution; ++z) {
        for (std::uint32_t y = 0; y < resolution; ++y) {
            for (std::uint32_t x = 0; x < resolution; ++x) {
                const std::size_t voxel_index =
                    (static_cast<std::size_t>(z) * resolution + y) * resolution + x;
                const glm::ivec3 source{x + shift.x, y + shift.y, z + shift.z};
                if (source.x >= 0 && source.x < resolution_i && source.y >= 0 &&
                    source.y < resolution_i && source.z >= 0 && source.z < resolution_i) {
                    const std::size_t source_index =
                        (static_cast<std::size_t>(source.z) * resolution + source.y) *
                            resolution +
                        source.x;
                    std::memcpy(&volume.pixels_[voxel_index * 4U],
                                &previous.pixels_[source_index * 4U], 4U * sizeof(float));
                    if (previous.emission_.size() == previous.pixels_.size()) {
                        std::memcpy(&volume.emission_[voxel_index * 4U],
                                    &previous.emission_[source_index * 4U],
                                    4U * sizeof(float));
                    }
                    volume.nearest_[voxel_index] = previous.nearest_[source_index];
                    volume.layer_[voxel_index] =
                        previous.layer_.size() == previous.pixels_.size() / 4U
                            ? previous.layer_[source_index]
                            : 0U;
                    volume.uv_scale_[voxel_index] =
                        previous.uv_scale_.size() == previous.pixels_.size() / 4U
                            ? previous.uv_scale_[source_index]
                            : 0U;
                    if (previous.tangent_.size() == previous.pixels_.size() / 2U) {
                        volume.tangent_[voxel_index * 2U] =
                            previous.tangent_[source_index * 2U];
                        volume.tangent_[voxel_index * 2U + 1U] =
                            previous.tangent_[source_index * 2U + 1U];
                    }
                    ++reused;
                    continue;
                }
                const glm::vec3 p =
                    (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel;
                const VoxelSample sample = sampleSceneVoxel(prepared, p, field_limit);
                if (!sample.triangle_tested_) {
                    ++skipped;
                }
                volume.pixels_[voxel_index * 4U] = sample.distance_;
                volume.pixels_[voxel_index * 4U + 1U] = sample.albedo_.x;
                volume.pixels_[voxel_index * 4U + 2U] = sample.albedo_.y;
                volume.pixels_[voxel_index * 4U + 3U] = sample.albedo_.z;
                volume.layer_[voxel_index] =
                    static_cast<std::uint8_t>(sample.layer_);
                volume.uv_scale_[voxel_index] = static_cast<std::uint8_t>(std::clamp(
                    std::lround(sample.uv_scale_ * 100.0f), 0L, 255L));
                writeTangentOct(volume.tangent_, voxel_index, sample.tangent_);
                volume.emission_[voxel_index * 4U] = sample.emission_.x;
                volume.emission_[voxel_index * 4U + 1U] = sample.emission_.y;
                volume.emission_[voxel_index * 4U + 2U] = sample.emission_.z;
                volume.emission_[voxel_index * 4U + 3U] = 0.0f;
                volume.nearest_[voxel_index] =
                    sample.instance_ == 0xFFFFFFFFu
                        ? 0xFFFFU
                        : static_cast<std::uint16_t>(sample.instance_);
            }
        }
    }
    if (reused_voxels != nullptr) {
        *reused_voxels = reused;
    }
    if (skipped_voxels != nullptr) {
        *skipped_voxels = skipped;
    }
    return volume;
}

namespace {

// 实例内容是否相同（用于判断按 ID 匹配的实例是否移动/改色/换网格）
bool sameInstanceContent(const SdfMeshInstance& a, const SdfMeshInstance& b) {
    if (a.vertices_.data() != b.vertices_.data() || a.vertices_.size() != b.vertices_.size() ||
        a.indices_.data() != b.indices_.data() || a.indices_.size() != b.indices_.size() ||
        a.mesh_holder_.get() != b.mesh_holder_.get() || a.mesh_revision_ != b.mesh_revision_) {
        return false;
    }
    if (a.albedo_ != b.albedo_ || a.emission_ != b.emission_) {
        return false;
    }
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (a.transform_[column][row] != b.transform_[column][row]) {
                return false;
            }
        }
    }
    return true;
}

bool sameInstanceIdentity(const SdfMeshInstance& a, const SdfMeshInstance& b) {
    // 稳定 ID 优先：ID 相同即同一实例（允许移动/内容变化，由调用方决定脏区）
    if (a.id_ != 0 && b.id_ != 0) {
        return a.id_ == b.id_;
    }
    return sameInstanceContent(a, b);
}

// 实例所有顶点的世界空间 AABB（修改包围盒用；比三角形 AABB 略保守）
void instanceWorldBounds(const SdfMeshInstance& instance, glm::vec3& min, glm::vec3& max) {
    min = glm::vec3(std::numeric_limits<float>::max());
    max = glm::vec3(-std::numeric_limits<float>::max());
    for (const Vertex& vertex : instance.vertices_) {
        const glm::vec3 position = glm::vec3(instance.transform_ *
                                             glm::vec4(vertex.position_, 1.0f));
        min = glm::min(min, position);
        max = glm::max(max, position);
    }
}

// 按 ID 匹配且内容变化（移动/改色/网格修订）→ 需重算旧最近区与新影响域
std::vector<std::uint8_t> changedInstances(const std::vector<std::int32_t>& match,
                                           std::span<const SdfMeshInstance> previous,
                                           std::span<const SdfMeshInstance> current) {
    std::vector<std::uint8_t> changed(previous.size(), 0U);
    for (std::size_t p = 0; p < previous.size(); ++p) {
        if (match[p] >= 0 &&
            !sameInstanceContent(previous[p], current[static_cast<std::size_t>(match[p])])) {
            changed[p] = 1U;
        }
    }
    return changed;
}

} // namespace

SdfVolume buildSceneSdfWithDeltaReuse(const SdfVolume& previous,
                                      std::span<const SdfMeshInstance> previous_instances,
                                      std::span<const SdfMeshInstance> current_instances,
                                      const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                                      std::uint32_t resolution, std::size_t* reused_voxels,
                                      std::size_t* skipped_voxels, float max_distance,
                                      SdfDeltaStats* stats, SdfInstanceCache* instance_cache) {
    if (reused_voxels != nullptr) {
        *reused_voxels = 0;
    }
    if (skipped_voxels != nullptr) {
        *skipped_voxels = 0;
    }
    if (stats != nullptr) {
        *stats = SdfDeltaStats{};
    }
    validateVolumeExtent(bounds_min, bounds_max, resolution);
    const std::size_t voxel_count =
        static_cast<std::size_t>(resolution) * resolution * resolution;
    const glm::vec3 extent = bounds_max - bounds_min;
    const glm::vec3 voxel = extent / static_cast<float>(resolution);
    const float diagonal = glm::length(extent);
    const float field_limit =
        max_distance > 0.0f ? std::min(max_distance, diagonal) : diagonal;

    bool reusable = previous.resolution_ == resolution &&
                    previous.nearest_.size() == voxel_count &&
                    previous.pixels_.size() == voxel_count * 4U;
    if (reusable) {
        const glm::vec3 previous_voxel =
            (previous.bounds_max_ - previous.bounds_min_) / static_cast<float>(resolution);
        reusable = glm::length(previous_voxel - voxel) < 1e-5f;
    }
    // 距离钳制值变化时旧体素值不可直接复用（新旧场量的有效范围不同）
    if (reusable) {
        const float previous_limit = previous.field_limit_ > 0.0f
                                         ? previous.field_limit_
                                         : diagonal;
        reusable = std::abs(previous_limit - field_limit) <=
                   1e-4f * std::max(1.0f, field_limit);
    }
    glm::ivec3 shift{0};
    if (reusable) {
        const glm::vec3 offset_voxels = (bounds_min - previous.bounds_min_) / voxel;
        const glm::vec3 rounded = glm::round(offset_voxels);
        reusable = glm::length(offset_voxels - rounded) < 1e-3f;
        shift = glm::ivec3(rounded);
    }
    if (!reusable) {
        if (stats != nullptr) {
            stats->full_rebuild_ = true;
            stats->rebuilt_voxels_ = voxel_count;
            stats->candidate_voxels_ = voxel_count;
        }
        if (instance_cache != nullptr) {
            (void)instance_cache->prepare(current_instances);  // 保持缓存与当前实例同步
        }
        return buildSceneSdf(current_instances, bounds_min, bounds_max, resolution,
                             max_distance);
    }

    // 身份匹配：稳定 ID 优先（哈希 O(n)）；无 ID 时回退到指针/内容身份。
    // 参考 UE 的 PrimitiveId：流送重建/重排后同一实例仍能匹配到旧影响域。
    std::unordered_map<std::uint64_t, std::size_t> current_by_id;
    current_by_id.reserve(current_instances.size());
    for (std::size_t c = 0; c < current_instances.size(); ++c) {
        if (current_instances[c].id_ != 0) {
            current_by_id.emplace(current_instances[c].id_, c);
        }
    }
    std::vector<std::int32_t> match(previous_instances.size(), -1);
    std::vector<std::uint8_t> used(current_instances.size(), 0U);
    for (std::size_t p = 0; p < previous_instances.size(); ++p) {
        if (previous_instances[p].id_ != 0) {
            const auto it = current_by_id.find(previous_instances[p].id_);
            if (it != current_by_id.end() && used[it->second] == 0U) {
                match[p] = static_cast<std::int32_t>(it->second);
                used[it->second] = 1U;
                continue;
            }
        }
        for (std::size_t c = 0; c < current_instances.size(); ++c) {
            if (used[c] == 0U &&
                sameInstanceIdentity(previous_instances[p], current_instances[c])) {
                match[p] = static_cast<std::int32_t>(c);
                used[c] = 1U;
                break;
            }
        }
    }
    std::vector<std::uint16_t> remap(previous_instances.size(), 0xFFFFU);
    for (std::size_t p = 0; p < match.size(); ++p) {
        if (match[p] >= 0) {
            remap[p] = static_cast<std::uint16_t>(match[p]);
        }
    }
    const std::vector<std::uint8_t> previous_changed =
        changedInstances(match, previous_instances, current_instances);
    std::vector<std::uint8_t> current_changed(current_instances.size(), 0U);
    for (std::size_t p = 0; p < match.size(); ++p) {
        if (match[p] >= 0 && previous_changed[p] != 0U) {
            current_changed[static_cast<std::size_t>(match[p])] = 1U;
        }
    }
    std::size_t modified_count = 0;
    for (std::size_t p = 0; p < previous_instances.size(); ++p) {
        if (match[p] < 0 || previous_changed[p] != 0U) {
            ++modified_count;
        }
    }
    for (std::size_t c = 0; c < current_instances.size(); ++c) {
        if (used[c] == 0U) {
            ++modified_count;
        }
    }

    std::vector<const PreparedInstance*> prepared;
    std::vector<PreparedInstance> prepared_storage;
    if (instance_cache != nullptr) {
        prepared = instance_cache->prepare(current_instances);
    } else {
        prepared_storage = prepareSceneInstances(current_instances);
        prepared.reserve(prepared_storage.size());
        for (const PreparedInstance& instance : prepared_storage) {
            prepared.push_back(&instance);
        }
    }

    // UE 的 UpdateBounds 上限：修改实例过多时全量重建比维护大量脏区更划算
    constexpr std::size_t kMaxDeltaModifiedInstances = 1024;
    if (modified_count > kMaxDeltaModifiedInstances) {
        if (stats != nullptr) {
            stats->full_rebuild_ = true;
            stats->modified_instances_ = modified_count;
            stats->rebuilt_voxels_ = voxel_count;
            stats->candidate_voxels_ = voxel_count;
        }
        if (instance_cache != nullptr) {
            (void)instance_cache->prepare(current_instances);
        }
        return buildSceneSdf(current_instances, bounds_min, bounds_max, resolution,
                             max_distance);
    }

    SdfVolume volume;
    volume.resolution_ = resolution;
    volume.bounds_min_ = bounds_min;
    volume.bounds_max_ = bounds_max;
    volume.pixels_.assign(voxel_count * 4U, 0.0f);
    volume.emission_.assign(voxel_count * 4U, 0.0f);
    volume.nearest_.assign(voxel_count, 0xFFFFU);
    volume.layer_.assign(voxel_count, 0U);
    volume.uv_scale_.assign(voxel_count, 0U);
    volume.tangent_.assign(voxel_count * 2U, 0U);
    volume.instance_count_ = static_cast<std::uint32_t>(current_instances.size());
    volume.field_limit_ = field_limit;

    const glm::vec3 grid_origin = bounds_min / voxel;
    const int resolution_i = static_cast<int>(resolution);
    std::vector<std::uint8_t> dirty(voxel_count, 0U);

    // 旧场的有效距离上限决定影响域半径：无需扫描 AABB 之外的体素
    const float previous_limit =
        previous.field_limit_ > 0.0f ? previous.field_limit_ : diagonal;
    const float margin = previous_limit + glm::max(voxel.x, glm::max(voxel.y, voxel.z));
    std::size_t candidate_voxels = 0;
    std::size_t update_bounds = 0;

    // 把世界 AABB 裁剪到体积体素范围后逐个访问（UE 的 clipped update bounds）
    const auto visitBounds = [&](const glm::vec3& world_min, const glm::vec3& world_max,
                                 const auto& visit) {
        const glm::vec3 low = world_min / voxel - grid_origin - 0.5f;
        const glm::vec3 high = world_max / voxel - grid_origin - 0.5f;
        const glm::ivec3 lo =
            glm::max(glm::ivec3(0), glm::ivec3(glm::ceil(low - 1e-4f)));
        const glm::ivec3 hi = glm::min(glm::ivec3(resolution_i - 1),
                                       glm::ivec3(glm::floor(high + 1e-4f)));
        for (int z = lo.z; z <= hi.z; ++z) {
            for (int y = lo.y; y <= hi.y; ++y) {
                for (int x = lo.x; x <= hi.x; ++x) {
                    const std::size_t index =
                        (static_cast<std::size_t>(z) * resolution + y) * resolution + x;
                    ++candidate_voxels;
                    if (dirty[index] != 0U) {
                        continue;
                    }
                    visit(glm::ivec3(x, y, z), index);
                }
            }
        }
    };

    // 旧影响域：被删除或移动实例的旧 AABB；仅旧最近实例等于它的体素需重算
    for (std::size_t p = 0; p < previous_instances.size(); ++p) {
        if (match[p] >= 0 && previous_changed[p] == 0U) {
            continue;
        }
        glm::vec3 world_min{0.0f};
        glm::vec3 world_max{0.0f};
        instanceWorldBounds(previous_instances[p], world_min, world_max);
        world_min -= glm::vec3(margin);
        world_max += glm::vec3(margin);
        ++update_bounds;
        visitBounds(world_min, world_max, [&](const glm::ivec3& position,
                                              std::size_t index) {
            const glm::ivec3 source = position + shift;
            if (source.x < 0 || source.x >= resolution_i || source.y < 0 ||
                source.y >= resolution_i || source.z < 0 || source.z >= resolution_i) {
                return;
            }
            const std::size_t source_index =
                (static_cast<std::size_t>(source.z) * resolution + source.y) * resolution +
                source.x;
            if (previous.nearest_[source_index] == p) {
                dirty[index] = 1U;
            }
        });
    }

    // 新影响域：新增或移动实例的新 AABB；用旧体素距离做细剔除（对应
    // "cull objects to modified bricks + sample SDF for fine culling" 的做法）
    for (std::size_t c = 0; c < current_instances.size(); ++c) {
        if (used[c] != 0U && current_changed[c] == 0U) {
            continue;
        }
        const PreparedInstance& instance = *prepared[c];
        const glm::vec3 world_min = instance.min_ - glm::vec3(margin);
        const glm::vec3 world_max = instance.max_ + glm::vec3(margin);
        ++update_bounds;
        visitBounds(world_min, world_max, [&](const glm::ivec3& position,
                                              std::size_t index) {
            const glm::ivec3 source = position + shift;
            if (source.x < 0 || source.x >= resolution_i || source.y < 0 ||
                source.y >= resolution_i || source.z < 0 || source.z >= resolution_i) {
                return;
            }
            const std::size_t source_index =
                (static_cast<std::size_t>(source.z) * resolution + source.y) * resolution +
                source.x;
            const glm::vec3 p =
                (grid_origin + glm::vec3(position) + 0.5f) * voxel;
            if (pointAabbDistance(p, instance.min_, instance.max_) <=
                previous.pixels_[source_index * 4U] + voxel.x * 0.01f) {
                dirty[index] = 1U;
            }
        });
    }

    std::size_t reused = 0;
    std::size_t skipped = 0;
    for (std::uint32_t z = 0; z < resolution; ++z) {
        for (std::uint32_t y = 0; y < resolution; ++y) {
            for (std::uint32_t x = 0; x < resolution; ++x) {
                const std::size_t voxel_index =
                    (static_cast<std::size_t>(z) * resolution + y) * resolution + x;
                const glm::ivec3 source{x + shift.x, y + shift.y, z + shift.z};
                const bool in_overlap =
                    source.x >= 0 && source.x < resolution_i && source.y >= 0 &&
                    source.y < resolution_i && source.z >= 0 && source.z < resolution_i;
                if (in_overlap && dirty[voxel_index] == 0U) {
                    const std::size_t source_index =
                        (static_cast<std::size_t>(source.z) * resolution + source.y) *
                            resolution +
                        source.x;
                    std::memcpy(&volume.pixels_[voxel_index * 4U],
                                &previous.pixels_[source_index * 4U], 4U * sizeof(float));
                    if (previous.emission_.size() == previous.pixels_.size()) {
                        std::memcpy(&volume.emission_[voxel_index * 4U],
                                    &previous.emission_[source_index * 4U],
                                    4U * sizeof(float));
                    }
                    const std::uint16_t nearest = previous.nearest_[source_index];
                    volume.nearest_[voxel_index] =
                        nearest != 0xFFFFU && nearest < remap.size() ? remap[nearest] : 0xFFFFU;
                    volume.layer_[voxel_index] =
                        previous.layer_.size() == previous.pixels_.size() / 4U
                            ? previous.layer_[source_index]
                            : 0U;
                    volume.uv_scale_[voxel_index] =
                        previous.uv_scale_.size() == previous.pixels_.size() / 4U
                            ? previous.uv_scale_[source_index]
                            : 0U;
                    if (previous.tangent_.size() == previous.pixels_.size() / 2U) {
                        volume.tangent_[voxel_index * 2U] =
                            previous.tangent_[source_index * 2U];
                        volume.tangent_[voxel_index * 2U + 1U] =
                            previous.tangent_[source_index * 2U + 1U];
                    }
                    ++reused;
                    continue;
                }
                const glm::vec3 p =
                    (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel;
                const VoxelSample sample = sampleSceneVoxel(prepared, p, field_limit);
                if (!sample.triangle_tested_) {
                    ++skipped;
                }
                volume.pixels_[voxel_index * 4U] = sample.distance_;
                volume.pixels_[voxel_index * 4U + 1U] = sample.albedo_.x;
                volume.pixels_[voxel_index * 4U + 2U] = sample.albedo_.y;
                volume.pixels_[voxel_index * 4U + 3U] = sample.albedo_.z;
                volume.layer_[voxel_index] =
                    static_cast<std::uint8_t>(sample.layer_);
                volume.uv_scale_[voxel_index] = static_cast<std::uint8_t>(std::clamp(
                    std::lround(sample.uv_scale_ * 100.0f), 0L, 255L));
                writeTangentOct(volume.tangent_, voxel_index, sample.tangent_);
                volume.emission_[voxel_index * 4U] = sample.emission_.x;
                volume.emission_[voxel_index * 4U + 1U] = sample.emission_.y;
                volume.emission_[voxel_index * 4U + 2U] = sample.emission_.z;
                volume.emission_[voxel_index * 4U + 3U] = 0.0f;
                volume.nearest_[voxel_index] =
                    sample.instance_ == 0xFFFFFFFFu
                        ? 0xFFFFU
                        : static_cast<std::uint16_t>(sample.instance_);
            }
        }
    }
    if (reused_voxels != nullptr) {
        *reused_voxels = reused;
    }
    if (skipped_voxels != nullptr) {
        *skipped_voxels = skipped;
    }
    if (stats != nullptr) {
        stats->reused_voxels_ = reused;
        stats->rebuilt_voxels_ = voxel_count - reused;
        stats->skipped_voxels_ = skipped;
        stats->modified_instances_ = modified_count;
        stats->update_bounds_ = update_bounds;
        stats->candidate_voxels_ = candidate_voxels;
        stats->full_rebuild_ = false;
    }
    return volume;
}

std::size_t updateSdfBricks(SdfVolume& volume,
                            std::span<const SdfMeshInstance> instances,
                            std::span<const glm::ivec3> brick_origins,
                            std::uint32_t brick_size) {
    if (brick_size == 0) {
        throw std::invalid_argument("SDF 砖块尺寸必须大于 0");
    }
    if (volume.resolution_ == 0 || volume.pixels_.empty() ||
        volume.nearest_.empty()) {
        throw std::invalid_argument("SDF 砖块更新需要已构建的体积");
    }
    if (instances.size() != volume.instance_count_) {
        throw std::invalid_argument("SDF 砖块更新的实例数量与体积不一致");
    }
    const std::vector<PreparedInstance> prepared = prepareSceneInstances(instances);
    if (volume.emission_.size() != volume.pixels_.size()) {
        volume.emission_.assign(volume.pixels_.size(), 0.0f);
    }
    const std::uint32_t resolution = volume.resolution_;
    const glm::vec3 extent = volume.bounds_max_ - volume.bounds_min_;
    const glm::vec3 voxel = extent / static_cast<float>(resolution);
    const glm::vec3 grid_origin = volume.bounds_min_ / voxel;
    const float field_limit =
        volume.field_limit_ > 0.0f ? volume.field_limit_ : glm::length(extent);
    const int resolution_i = static_cast<int>(resolution);
    std::size_t updated = 0;
    for (const glm::ivec3& origin : brick_origins) {
        bool touched = false;
        const int max_x = std::min(origin.x + static_cast<int>(brick_size), resolution_i);
        const int max_y = std::min(origin.y + static_cast<int>(brick_size), resolution_i);
        const int max_z = std::min(origin.z + static_cast<int>(brick_size), resolution_i);
        for (int z = std::max(origin.z, 0); z < max_z; ++z) {
            for (int y = std::max(origin.y, 0); y < max_y; ++y) {
                for (int x = std::max(origin.x, 0); x < max_x; ++x) {
                    const std::size_t index =
                        (static_cast<std::size_t>(z) * resolution + y) * resolution + x;
                    const glm::vec3 p =
                        (grid_origin + glm::vec3(x, y, z) + 0.5f) * voxel;
                    const VoxelSample sample =
                        sampleSceneVoxel(prepared, p, field_limit);
                    volume.pixels_[index * 4U] = sample.distance_;
                    volume.pixels_[index * 4U + 1U] = sample.albedo_.x;
                    volume.pixels_[index * 4U + 2U] = sample.albedo_.y;
                    volume.pixels_[index * 4U + 3U] = sample.albedo_.z;
                    volume.layer_[index] = static_cast<std::uint8_t>(sample.layer_);
                    volume.uv_scale_[index] = static_cast<std::uint8_t>(std::clamp(
                        std::lround(sample.uv_scale_ * 100.0f), 0L, 255L));
                    writeTangentOct(volume.tangent_, index, sample.tangent_);
                    volume.emission_[index * 4U] = sample.emission_.x;
                    volume.emission_[index * 4U + 1U] = sample.emission_.y;
                    volume.emission_[index * 4U + 2U] = sample.emission_.z;
                    volume.emission_[index * 4U + 3U] = 0.0f;
                    volume.nearest_[index] =
                        sample.instance_ == 0xFFFFFFFFu
                            ? 0xFFFFU
                            : static_cast<std::uint16_t>(sample.instance_);
                    touched = true;
                }
            }
        }
        if (touched) {
            ++updated;
        }
    }
    return updated;
}

std::vector<SdfMeshInstance> collectSceneSdfInstances(const scene::Scene& scene) {
    std::vector<SdfMeshInstance> instances;
    scene.forEachEntity([&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const auto* component = entity.get<MeshComponent>();
        if (component == nullptr || component->mesh_ == nullptr) {
            return;
        }
        std::uint64_t entity_id =
            component->sdf_instance_id_ != 0
                ? component->sdf_instance_id_
                : (((static_cast<std::uint64_t>(handle.index) << 32) ^
                    static_cast<std::uint64_t>(handle.generation)) +
                   1U);  // 0 保留为"未提供 ID"
        if (!component->submeshes_.empty()) {
            for (std::size_t submesh_index = 0;
                 submesh_index < component->submeshes_.size(); ++submesh_index) {
                const MeshComponent::SubMesh& submesh = component->submeshes_[submesh_index];
                if (submesh.mesh_ == nullptr) {
                    continue;
                }
                // alpha 卡片（树叶/草）不进入 SDF：逐像素裁剪无法在体素化里表达，
                // 会把树冠灌成实心球并拖慢 240 万三角形的构建
                if (submesh.material_ != nullptr &&
                    (submesh.material_->alpha_cutoff_ > 0.0f ||
                     submesh.material_->alpha_ < 0.999f)) {
                    continue;
                }
                const std::span<const Vertex> sub_vertices = submesh.mesh_->cpuVertices();
                const std::span<const std::uint32_t> sub_indices = submesh.mesh_->cpuIndices();
                if (sub_vertices.empty() || sub_indices.empty()) {
                    continue;
                }
                const glm::vec3 albedo = submesh.material_ != nullptr
                                             ? submesh.material_->base_color_
                                             : glm::vec3(0.8f);
                const glm::vec3 emission = submesh.material_ != nullptr
                                               ? submesh.material_->emission_
                                               : glm::vec3(0.0f);
                const std::uint64_t submesh_id =
                    entity_id ^ (0x9e3779b97f4a7c15ULL * (submesh_index + 1U));
                instances.push_back({sub_vertices, sub_indices,
                                     scene.worldMatrix(handle), albedo, submesh.mesh_,
                                     submesh.mesh_->revision(), submesh_id, emission});
            }
            return;
        }
        if (component->material_ != nullptr &&
            (component->material_->alpha_cutoff_ > 0.0f ||
             component->material_->alpha_ < 0.999f)) {
            return;
        }
        const std::span<const Vertex> vertices = component->mesh_->cpuVertices();
        const std::span<const std::uint32_t> indices = component->mesh_->cpuIndices();
        if (vertices.empty() || indices.empty()) {
            return;
        }
        const glm::vec3 albedo = component->material_ != nullptr
                                     ? component->material_->base_color_
                                     : glm::vec3(0.8f);
        const glm::vec3 emission = component->material_ != nullptr
                                       ? component->material_->emission_
                                       : glm::vec3(0.0f);
        instances.push_back({vertices, indices, scene.worldMatrix(handle), albedo,
                             component->mesh_, component->mesh_->revision(), entity_id,
                             emission});
    });
    return instances;
}



std::shared_ptr<Texture> createSdfLayerTexture(rhi::Device& device,
                                               const SdfVolume& volume) {
    if (volume.layer_.empty() || volume.resolution_ == 0U) {
        return nullptr;
    }
    // Rgba8Unorm 3D：R = 层索引（0 = 无纹理），G = UV 缩放，
    // B/A = 参考切线八面体编码（B = 0 表示未构建，A 保持 0xFF 兼容旧路径）
    std::vector<std::byte> pixels(volume.layer_.size() * 4U, std::byte{0});
    const bool has_tangent = volume.tangent_.size() == volume.layer_.size() * 2U;
    for (std::size_t i = 0; i < volume.layer_.size(); ++i) {
        pixels[i * 4U] = static_cast<std::byte>(volume.layer_[i]);
        if (volume.uv_scale_.size() == volume.layer_.size()) {
            pixels[i * 4U + 1U] = static_cast<std::byte>(volume.uv_scale_[i]);
        }
        if (has_tangent) {
            pixels[i * 4U + 2U] = static_cast<std::byte>(volume.tangent_[i * 2U]);
            pixels[i * 4U + 3U] = static_cast<std::byte>(volume.tangent_[i * 2U + 1U]);
        } else {
            pixels[i * 4U + 3U] = std::byte{0xFF};
        }
    }
    rhi::TextureDesc desc{};
    desc.size_ = {volume.resolution_, volume.resolution_};
    desc.format_ = rhi::TextureFormat::Rgba8Unorm;
    desc.pixels_ = pixels;
    desc.volume_ = true;
    desc.depth_ = volume.resolution_;
    desc.generateMipmaps_ = false;
    desc.address_u_ = rhi::SamplerAddressMode::ClampToEdge;
    desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
    desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
    return std::make_shared<Texture>(device.createTexture(desc));
}

} // namespace ow::gfx
