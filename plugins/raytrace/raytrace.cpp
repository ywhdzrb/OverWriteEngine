// CPU 路径追踪插件实现：中位数BVH、Möller–Trumbore、太阳阴影、余弦半球弹射。

#include "raytrace.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <thread>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/plugin/plugin.hpp>

namespace raytrace {
namespace {

constexpr float kEpsilon = 1.0e-4f;
constexpr std::uint32_t kLeafSize = 4;

float randomUnit(std::uint64_t& state) {
    // xorshift64*：每像素独立状态，不需要全局同步
    state ^= state >> 12U;
    state ^= state << 25U;
    state ^= state >> 27U;
    return static_cast<float>((state * 2685821657736338717ULL) >> 40U) /
           static_cast<float>(1U << 24U);
}

glm::vec3 cosineHemisphere(const glm::vec3& normal, std::uint64_t& state) {
    const float r1 = randomUnit(state);
    const float r2 = randomUnit(state);
    const float phi = 2.0f * glm::pi<float>() * r1;
    const float radius = std::sqrt(r2);
    const glm::vec3 local{radius * std::cos(phi), radius * std::sin(phi),
                          std::sqrt(std::max(0.0f, 1.0f - r2))};
    const glm::vec3 helper = std::abs(normal.y) < 0.999f ? glm::vec3(0.0f, 1.0f, 0.0f)
                                                         : glm::vec3(0.0f, 0.0f, 1.0f);
    const glm::vec3 tangent = glm::normalize(glm::cross(helper, normal));
    const glm::vec3 bitangent = glm::cross(normal, tangent);
    return glm::normalize(tangent * local.x + bitangent * local.y + normal * local.z);
}

bool slab(const glm::vec3& origin, const glm::vec3& inverse_direction, const glm::vec3& min,
          const glm::vec3& max, float t_min, float t_max) {
    const glm::vec3 t0 = (min - origin) * inverse_direction;
    const glm::vec3 t1 = (max - origin) * inverse_direction;
    const glm::vec3 t_small = glm::min(t0, t1);
    const glm::vec3 t_large = glm::max(t0, t1);
    const float enter = std::max({t_small.x, t_small.y, t_small.z, t_min});
    const float exit = std::min({t_large.x, t_large.y, t_large.z, t_max});
    return exit >= enter;
}

void triangleBounds(const glm::vec3& v0, const glm::vec3& v1, const glm::vec3& v2,
                    glm::vec3& min, glm::vec3& max) {
    min = glm::min(v0, glm::min(v1, v2));
    max = glm::max(v0, glm::max(v1, v2));
}

} // namespace

RayTracer::RayTracer(ow::rhi::Device& device, RayTracerDesc desc)
    : device_(&device), desc_(desc) {
    desc_.width_ = std::clamp(desc_.width_, 1U, 1024U);
    desc_.height_ = std::clamp(desc_.height_, 1U, 1024U);
    desc_.max_bounces_ = std::clamp(desc_.max_bounces_, 0, 16);
    if (glm::dot(desc_.sun_direction_, desc_.sun_direction_) < 1e-8f) {
        desc_.sun_direction_ = {0.0f, 1.0f, 0.0f};
    }
    desc_.sun_direction_ = glm::normalize(desc_.sun_direction_);
    accumulation_.assign(static_cast<std::size_t>(desc_.width_) * desc_.height_,
                         glm::vec3(0.0f));

    ow::rhi::TextureDesc texture_desc{};
    texture_desc.size_ = {desc_.width_, desc_.height_};
    texture_desc.format_ = desc_.linear_output_ ? ow::rhi::TextureFormat::Rgba16Float
                                                : ow::rhi::TextureFormat::Rgba8Unorm;
    texture_desc.generateMipmaps_ = false;
    texture_desc.address_u_ = ow::rhi::SamplerAddressMode::ClampToEdge;
    texture_desc.address_v_ = ow::rhi::SamplerAddressMode::ClampToEdge;
    texture_desc.anisotropy_ = 1.0f;
    const std::size_t pixel_bytes = desc_.linear_output_ ? 8U : 4U;
    std::vector<std::byte> initial(
        static_cast<std::size_t>(desc_.width_) * desc_.height_ * pixel_bytes, std::byte{0});
    texture_desc.pixels_ = initial;
    texture_ = std::make_shared<ow::gfx::Texture>(device.createTexture(texture_desc));
}

RayTracer::~RayTracer() = default;

void RayTracer::build(const ow::scene::Scene& scene) {
    triangles_.clear();
    indices_.clear();
    nodes_.clear();
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            const ow::scene::Entity& entity) {
        const auto* component = entity.get<ow::gfx::MeshComponent>();
        if (component == nullptr) {
            return;
        }
        const glm::mat4 world = scene.worldMatrix(handle);
        const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(world)));
        const auto append_mesh = [&](const std::shared_ptr<ow::gfx::Mesh>& mesh,
                                     const ow::gfx::Material* material) {
            if (mesh == nullptr || mesh->cpuIndices().empty()) {
                return;
            }
            const ow::gfx::Material* effective = material;
            if (effective != nullptr && effective->transparent()) {
                return;
            }
            const glm::vec3 albedo = effective != nullptr ? effective->base_color_
                                                          : glm::vec3(0.8f);
            const glm::vec3 emission = effective != nullptr ? effective->emission_
                                                            : glm::vec3(0.0f);
            const auto vertices = mesh->cpuVertices();
            const auto source_indices = mesh->cpuIndices();
            for (std::size_t index = 0; index + 2U < source_indices.size(); index += 3U) {
                const std::uint32_t i0 = source_indices[index];
                const std::uint32_t i1 = source_indices[index + 1U];
                const std::uint32_t i2 = source_indices[index + 2U];
                if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) {
                    continue;
                }
                const glm::vec3 v0 = glm::vec3(world * glm::vec4(vertices[i0].position_, 1.0f));
                const glm::vec3 v1 = glm::vec3(world * glm::vec4(vertices[i1].position_, 1.0f));
                const glm::vec3 v2 = glm::vec3(world * glm::vec4(vertices[i2].position_, 1.0f));
                const glm::vec3 edge1 = v1 - v0;
                const glm::vec3 edge2 = v2 - v0;
                const glm::vec3 cross = glm::cross(edge1, edge2);
                if (glm::dot(cross, cross) < 1e-12f) {
                    continue;
                }
                Triangle triangle;
                triangle.v0_ = v0;
                triangle.edge1_ = edge1;
                triangle.edge2_ = edge2;
                triangle.normal_ = glm::normalize(normal_matrix * glm::normalize(cross));
                triangle.albedo_ = albedo;
                triangle.emission_ = emission;
                triangles_.push_back(triangle);
            }
        };
        if (!component->submeshes_.empty()) {
            for (const auto& submesh : component->submeshes_) {
                append_mesh(submesh.mesh_, submesh.material_.get());
            }
        } else {
            append_mesh(component->mesh_, component->material_.get());
        }
    });

    if (triangles_.empty()) {
        return;
    }
    indices_.resize(triangles_.size());
    for (std::uint32_t index = 0; index < indices_.size(); ++index) {
        indices_[index] = index;
    }
    nodes_.reserve(triangles_.size() * 2U);
    buildNode(0, static_cast<std::uint32_t>(indices_.size()));
    reset();
}

int RayTracer::buildNode(std::uint32_t start, std::uint32_t count) {
    const int node_index = static_cast<int>(nodes_.size());
    nodes_.push_back({});
    glm::vec3 min{std::numeric_limits<float>::max()};
    glm::vec3 max{-std::numeric_limits<float>::max()};
    glm::vec3 centroid_min = min;
    glm::vec3 centroid_max = max;
    for (std::uint32_t offset = 0; offset < count; ++offset) {
        const Triangle& triangle = triangles_[indices_[start + offset]];
        const glm::vec3 v1 = triangle.v0_ + triangle.edge1_;
        const glm::vec3 v2 = triangle.v0_ + triangle.edge2_;
        glm::vec3 triangle_min;
        glm::vec3 triangle_max;
        triangleBounds(triangle.v0_, v1, v2, triangle_min, triangle_max);
        min = glm::min(min, triangle_min);
        max = glm::max(max, triangle_max);
        const glm::vec3 centroid = (triangle.v0_ + v1 + v2) / 3.0f;
        centroid_min = glm::min(centroid_min, centroid);
        centroid_max = glm::max(centroid_max, centroid);
    }
    Node& node = nodes_[static_cast<std::size_t>(node_index)];
    node.min_ = min;
    node.max_ = max;
    if (count <= kLeafSize) {
        node.start_ = start;
        node.count_ = count;
        return node_index;
    }
    const glm::vec3 extent = centroid_max - centroid_min;
    int axis = 0;
    if (extent.y > extent.x && extent.y >= extent.z) {
        axis = 1;
    } else if (extent.z > extent.x) {
        axis = 2;
    }
    const std::uint32_t mid = start + count / 2U;
    std::nth_element(indices_.begin() + start, indices_.begin() + mid,
                     indices_.begin() + start + count,
                     [this, axis](std::uint32_t a, std::uint32_t b) {
                         const Triangle& ta = triangles_[a];
                         const Triangle& tb = triangles_[b];
                         const float ca =
                             ta.v0_[axis] + (ta.edge1_[axis] + ta.edge2_[axis]) / 3.0f;
                         const float cb =
                             tb.v0_[axis] + (tb.edge1_[axis] + tb.edge2_[axis]) / 3.0f;
                         return ca < cb;
                     });
    const int left = buildNode(start, mid - start);
    const int right = buildNode(mid, start + count - mid);
    nodes_[static_cast<std::size_t>(node_index)].left_ = left;
    nodes_[static_cast<std::size_t>(node_index)].right_ = right;
    return node_index;
}

bool RayTracer::intersect(const glm::vec3& origin, const glm::vec3& direction, float t_min,
                          float t_max, float& out_t, std::uint32_t& out_triangle) const {
    if (nodes_.empty()) {
        return false;
    }
    const glm::vec3 inverse_direction = 1.0f / direction;
    int stack[64];
    int stack_size = 0;
    stack[stack_size++] = 0;
    bool hit = false;
    float closest = t_max;
    while (stack_size > 0) {
        const int node_index = stack[--stack_size];
        const Node& node = nodes_[static_cast<std::size_t>(node_index)];
        if (!slab(origin, inverse_direction, node.min_, node.max_, t_min, closest)) {
            continue;
        }
        if (node.count_ > 0) {
            for (std::uint32_t offset = 0; offset < node.count_; ++offset) {
                const std::uint32_t triangle_index =
                    indices_[node.start_ + offset];
                const Triangle& triangle = triangles_[triangle_index];
                const glm::vec3 pvec = glm::cross(direction, triangle.edge2_);
                const float det = glm::dot(triangle.edge1_, pvec);
                if (std::abs(det) < 1e-8f) {
                    continue;
                }
                const float inv_det = 1.0f / det;
                const glm::vec3 tvec = origin - triangle.v0_;
                const float u = glm::dot(tvec, pvec) * inv_det;
                if (u < 0.0f || u > 1.0f) {
                    continue;
                }
                const glm::vec3 qvec = glm::cross(tvec, triangle.edge1_);
                const float v = glm::dot(direction, qvec) * inv_det;
                if (v < 0.0f || u + v > 1.0f) {
                    continue;
                }
                const float distance = glm::dot(triangle.edge2_, qvec) * inv_det;
                if (distance > t_min && distance < closest) {
                    closest = distance;
                    out_t = distance;
                    out_triangle = triangle_index;
                    hit = true;
                }
            }
            continue;
        }
        if (stack_size + 2 <= 64) {
            stack[stack_size++] = node.left_;
            stack[stack_size++] = node.right_;
        }
    }
    return hit;
}

bool RayTracer::occluded(const glm::vec3& origin, const glm::vec3& direction,
                         float t_max) const {
    float ignored_t = 0.0f;
    std::uint32_t ignored_triangle = 0;
    return intersect(origin, direction, 0.0005f, t_max, ignored_t, ignored_triangle);
}

glm::vec3 RayTracer::sky(const glm::vec3& direction) const {
    const float t = std::clamp(direction.y * 0.5f + 0.5f, 0.0f, 1.0f);
    const glm::vec3 base = glm::mix(desc_.sky_bottom_, desc_.sky_top_, t);
    const float sun = std::max(0.0f, glm::dot(direction, desc_.sun_direction_));
    const float disk = std::pow(sun, 512.0f);
    return base + desc_.sun_color_ * (disk * 4.0f);
}

glm::vec3 RayTracer::trace(const glm::vec3& origin, const glm::vec3& direction,
                           std::uint64_t& random_state) const {
    glm::vec3 radiance(0.0f);
    glm::vec3 throughput(1.0f);
    glm::vec3 ray_origin = origin;
    glm::vec3 ray_direction = direction;
    for (int bounce = 0; bounce <= desc_.max_bounces_; ++bounce) {
        float distance = 0.0f;
        std::uint32_t triangle_index = 0;
        if (!intersect(ray_origin, ray_direction, 0.001f,
                       std::numeric_limits<float>::max(), distance, triangle_index)) {
            radiance += throughput * sky(ray_direction);
            break;
        }
        const Triangle& triangle = triangles_[triangle_index];
        const glm::vec3 hit = ray_origin + ray_direction * distance;
        glm::vec3 normal = triangle.normal_;
        if (glm::dot(normal, ray_direction) > 0.0f) {
            normal = -normal;
        }
        radiance += throughput * triangle.emission_;
        // 太阳直射 + 阴影射线
        const float sun_cos = std::max(0.0f, glm::dot(normal, desc_.sun_direction_));
        if (sun_cos > 0.0f &&
            !occluded(hit + normal * 0.001f, desc_.sun_direction_, 1.0e8f)) {
            radiance += throughput * triangle.albedo_ * desc_.sun_color_ * sun_cos;
        }
        // 环境光：天空作为无限远光源的粗糙近似
        radiance += throughput * triangle.albedo_ * 0.06f;
        throughput *= triangle.albedo_;
        if (bounce == desc_.max_bounces_) {
            break;
        }
        ray_origin = hit + normal * 0.002f;
        ray_direction = cosineHemisphere(normal, random_state);
    }
    return radiance;
}

void RayTracer::render(const ow::gfx::Camera& camera, int samples) {
    if (triangles_.empty() || accumulation_.empty()) {
        return;
    }
    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
    bool same_camera = has_history_;
    if (same_camera) {
        for (int column = 0; column < 4 && same_camera; ++column) {
            for (int row = 0; row < 4; ++row) {
                if (std::abs(view_projection[column][row] - last_view_projection_[column][row]) >
                    1e-7f) {
                    same_camera = false;
                    break;
                }
            }
        }
    }
    if (!same_camera) {
        resetAccumulation();
        last_view_projection_ = view_projection;
        has_history_ = true;
    }

    const glm::vec3 forward = glm::normalize(camera.target() - camera.position());
    const glm::vec3 right = glm::normalize(glm::cross(forward, camera.up()));
    const glm::vec3 up = glm::cross(right, forward);
    const float half_height = std::tan(glm::radians(camera.fovYDegrees()) * 0.5f);
    const float half_width = half_height * camera.aspectRatio();
    const glm::vec2 jitter = camera.jitter();
    const int requested_samples = std::max(samples, 1);
    const std::uint32_t width = desc_.width_;
    const std::uint32_t height = desc_.height_;
    const std::uint32_t thread_count =
        std::max(1U, std::min(8U, std::thread::hardware_concurrency()));
    std::atomic<std::uint32_t> next_row{0};
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (std::uint32_t worker = 0; worker < thread_count; ++worker) {
        workers.emplace_back([&, worker] {
            std::uint64_t random_state =
                0x9E3779B97F4A7C15ULL * (worker + 1U) + 0x123456789ULL;
            for (;;) {
                const std::uint32_t y = next_row.fetch_add(1);
                if (y >= height) {
                    break;
                }
                for (std::uint32_t x = 0; x < width; ++x) {
                    glm::vec3 color(0.0f);
                    for (int sample = 0; sample < requested_samples; ++sample) {
                        const float jx = (static_cast<float>(x) + randomUnit(random_state)) /
                                             static_cast<float>(width) *
                                             2.0f -
                                         1.0f + jitter.x;
                        const float jy = (static_cast<float>(y) + randomUnit(random_state)) /
                                             static_cast<float>(height) *
                                             2.0f -
                                         1.0f + jitter.y;
                        const glm::vec3 direction = glm::normalize(
                            forward + right * (jx * half_width) + up * (jy * half_height));
                        color += trace(camera.position(), direction, random_state);
                    }
                    // 累加原始采样值，updateTexture 统一除以总样本数；
                    // 在每次 render 内先平均再除总采样数会低估多次累积的亮度
                    accumulation_[static_cast<std::size_t>(y) * width + x] += color;
                }
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    sample_count_ += static_cast<std::uint64_t>(requested_samples);
}

void RayTracer::resetAccumulation() {
    std::fill(accumulation_.begin(), accumulation_.end(), glm::vec3(0.0f));
    sample_count_ = 0;
}

void RayTracer::reset() {
    resetAccumulation();
    has_history_ = false;
}

void RayTracer::updateTexture() {
    if (texture_ == nullptr || device_ == nullptr || sample_count_ == 0) {
        return;
    }
    const float inverse_samples = 1.0f / static_cast<float>(sample_count_);
    if (desc_.linear_output_) {
        const std::size_t pixel_bytes = 8U;
        std::vector<std::byte> pixels(
            static_cast<std::size_t>(desc_.width_) * desc_.height_ * pixel_bytes);
        for (std::size_t index = 0; index < accumulation_.size(); ++index) {
            const glm::vec3 average = accumulation_[index] * inverse_samples;
            const auto half = glm::packHalf(glm::vec4(average, 1.0f));
            static_assert(sizeof(half) == 8, "half4 必须为 8 字节");
            std::memcpy(pixels.data() + index * pixel_bytes, &half, sizeof(half));
        }
        device_->updateTexture(texture_->rhiTexture(), pixels);
        return;
    }
    std::vector<std::byte> pixels(
        static_cast<std::size_t>(desc_.width_) * desc_.height_ * 4U);
    for (std::size_t index = 0; index < accumulation_.size(); ++index) {
        const glm::vec3 average = accumulation_[index] * inverse_samples;
        const glm::vec3 mapped = average / (average + glm::vec3(1.0f));
        const glm::vec3 gamma = glm::pow(mapped, glm::vec3(1.0f / 2.2f));
        pixels[index * 4U] =
            static_cast<std::byte>(std::clamp(gamma.x, 0.0f, 1.0f) * 255.0f);
        pixels[index * 4U + 1U] =
            static_cast<std::byte>(std::clamp(gamma.y, 0.0f, 1.0f) * 255.0f);
        pixels[index * 4U + 2U] =
            static_cast<std::byte>(std::clamp(gamma.z, 0.0f, 1.0f) * 255.0f);
        pixels[index * 4U + 3U] = std::byte{0xFF};
    }
    device_->updateTexture(texture_->rhiTexture(), pixels);
}

std::uint32_t RayTracer::triangleCount() const noexcept {
    return static_cast<std::uint32_t>(triangles_.size());
}

std::uint64_t RayTracer::sampleCount() const noexcept {
    return sample_count_;
}

std::shared_ptr<ow::gfx::Texture> RayTracer::texture() const noexcept {
    return texture_;
}

} // namespace raytrace

namespace {

struct RaytraceModule final : ow::plugin::Module {};

} // namespace

OW_PLUGIN(raytrace, RaytraceModule);
