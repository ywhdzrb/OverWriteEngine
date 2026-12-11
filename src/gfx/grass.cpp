// GPU 草实现。

#include "ow/gfx/grass.hpp"

#include "ow/gfx/camera.hpp"

#include <array>
#include <cstddef>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace ow::gfx {
namespace {

std::vector<std::byte> readShaderFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开 SPIR-V：" + path);
    }
    const auto size = static_cast<std::size_t>(input.tellg());
    input.seekg(0);
    std::vector<std::byte> data(size);
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

struct GrassPushConstants {
    glm::mat4 view_projection_{1.0f};
    glm::vec4 time_wind_{0.0f};    // x = 时间，y = 风强，z = 太阳亮度，w = 环境亮度
    glm::vec4 camera_cull_{0.0f};  // xyz = 相机位置，w = 最大绘制距离
    // x = 单面 LOD 距离，y = 最小密度，z = 低模切换距离
    glm::vec4 cull_misc_{0.0f};
    // x = 低模阈值（0 = 无低模网格），y = 本 draw 的模式（0 主网格 / 1 低模）
    glm::vec4 lod_split_{0.0f};
};
static_assert(sizeof(GrassPushConstants) == 128, "草推送常量布局");

} // namespace

GpuGrass::GpuGrass(rhi::Device& device, std::string_view shader_dir,
                   std::optional<rhi::RenderTargetFormat> color_format,
                   std::uint32_t sample_count)
    : device_(device) {
    const std::string dir(shader_dir);
    const std::vector<std::byte> vertex_shader = readShaderFile(dir + "/grass.vert.spv");
    const std::vector<std::byte> fragment_shader = readShaderFile(dir + "/grass.frag.spv");

    // 交叉草叶：两片单位 quad（底部 y=0，顶部 y=1）
    constexpr float kVertices[] = {
        // 片 1（法线 +Z）：位置 xyz、法线 xyz、uv
        -0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f,
        0.5f,  0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f,
        0.5f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f,
        -0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
        // 片 2（法线 +X）
        0.0f, 0.0f, -0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.5f,  1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
        0.0f, 1.0f, 0.5f,  1.0f, 0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 1.0f, -0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
    };
    constexpr std::uint32_t kIndices[] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};

    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(std::span(kVertices));
    vertex_buffer_ = device_.createBuffer(vertex_desc);
    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.data_ = std::as_bytes(std::span(kIndices));
    index_buffer_ = device_.createBuffer(index_desc);

    const std::array<rhi::VertexAttribute, 5> attributes{{
        {.location_ = 0, .offset_ = 0, .componentCount_ = 3,
         .format_ = rhi::VertexFormat::Float, .binding_ = 0},
        {.location_ = 1, .offset_ = 12, .componentCount_ = 3,
         .format_ = rhi::VertexFormat::Float, .binding_ = 0},
        {.location_ = 2, .offset_ = 24, .componentCount_ = 2,
         .format_ = rhi::VertexFormat::Float, .binding_ = 0},
        {.location_ = 3, .offset_ = 0, .componentCount_ = 4,
         .format_ = rhi::VertexFormat::Float, .binding_ = 1},
        {.location_ = 4, .offset_ = 16, .componentCount_ = 4,
         .format_ = rhi::VertexFormat::Float, .binding_ = 1},
    }};

    rhi::PipelineDesc pipeline_desc{};
    pipeline_desc.vertexShader_ = vertex_shader;
    pipeline_desc.fragmentShader_ = fragment_shader;
    pipeline_desc.vertexLayout_ = {
        .stride_ = 32,
        .attributes_ = attributes,
        .instance_stride_ = static_cast<std::uint32_t>(sizeof(Instance)),
    };
    pipeline_desc.depthTest_ = false;
    pipeline_desc.depthWrite_ = false;
    pipeline_desc.cullBack_ = false;  // 草叶双面可见
    pipeline_desc.pushConstantSize_ =
        static_cast<std::uint32_t>(sizeof(GrassPushConstants));
    if (color_format.has_value()) {
        pipeline_desc.color_format_ = *color_format;
    }
    pipeline_desc.sample_count_ = sample_count;
    pipeline_desc.texture_ = true;   // 草叶贴图（alpha cutout）
    pipeline_ = device_.createPipeline(pipeline_desc);
    default_texture_ = Texture::createSolid(device_, glm::vec4(1.0f), false);
}

GpuGrass::~GpuGrass() = default;

void GpuGrass::setPlacements(std::span<const VegetationPlacement> placements,
                             float height_scale) {
    instances_.clear();
    instances_.reserve(placements.size());
    for (const VegetationPlacement& placement : placements) {
        // 位置哈希做颜色/高度微变化，避免整片草地同色同高
        const std::uint32_t hash =
            static_cast<std::uint32_t>(placement.position_.x * 17.0f +
                                       placement.position_.z * 31.0f) *
            2654435761U;
        const float shade = 0.85f + static_cast<float>(hash & 0xFFU) / 255.0f * 0.3f;
        Instance instance;
        instance.position_height_ = glm::vec4(
            placement.position_,
            std::max(placement.scale_ * height_scale, 0.05f));
        instance.color_yaw_ = glm::vec4(0.18f * shade, 0.45f * shade,
                                        0.16f * shade, placement.yaw_);
        instances_.push_back(instance);
    }
    instances_dirty_ = true;
}

void GpuGrass::clear() {
    instances_.clear();
    instances_dirty_ = true;
}

void GpuGrass::setLowMesh(std::span<const GrassVertex> vertices,
                          std::span<const std::uint32_t> indices) {
    if (vertices.empty() || indices.empty()) {
        low_vertex_buffer_.reset();
        low_index_buffer_.reset();
        low_index_count_ = 0;
        return;
    }
    if (indices.size() % 3 != 0) {
        throw std::invalid_argument("低模网格索引数量必须是 3 的倍数");
    }
    for (const std::uint32_t index : indices) {
        if (index >= vertices.size()) {
            throw std::invalid_argument("低模网格索引越界：" + std::to_string(index));
        }
    }
    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(vertices);
    low_vertex_buffer_ = device_.createBuffer(vertex_desc);
    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.data_ = std::as_bytes(indices);
    low_index_buffer_ = device_.createBuffer(index_desc);
    low_index_count_ = static_cast<std::uint32_t>(indices.size());
}

void GpuGrass::uploadInstances() {
    if (!instances_dirty_) {
        return;
    }
    instances_dirty_ = false;
    const auto count = static_cast<std::uint32_t>(instances_.size());
    if (count == 0) {
        return;
    }
    if (count > instance_capacity_) {
        std::uint32_t capacity = std::max(instance_capacity_, 256U);
        while (capacity < count) {
            capacity *= 2U;
        }
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.size_ = capacity * static_cast<std::uint32_t>(sizeof(Instance));
        desc.dynamic_ = true;
        instance_buffer_ = device_.createBuffer(desc);
        instance_capacity_ = capacity;
    }
    instance_buffer_->update(
        std::as_bytes(std::span(instances_.data(), instances_.size())));
}

void GpuGrass::draw(rhi::CommandList& commands, const Camera& camera,
                    float time_seconds, const glm::vec3& sun_direction,
                    const glm::vec3& sun_color, float sun_intensity,
                    const glm::vec3& ambient, float wind_strength) {
    draw_calls_ = 0;
    if (instances_.empty() || pipeline_ == nullptr) {
        return;
    }
    uploadInstances();
    if (instance_buffer_ == nullptr) {
        return;
    }
    GrassPushConstants push;
    push.view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
    // 简化光照：太阳颜色按亮度并入强度（草叶不采样材质）
    const float sun_luminance =
        (sun_color.x + sun_color.y + sun_color.z) / 3.0f;
    const float ambient_luminance =
        (ambient.x + ambient.y + ambient.z) / 3.0f;
    push.time_wind_ = glm::vec4(time_seconds, wind_strength,
                                sun_intensity * sun_luminance, ambient_luminance);
    push.camera_cull_ = glm::vec4(camera.position(), cull_distance_);
    push.cull_misc_ =
        glm::vec4(cull_fade_start_, cull_min_density_, leaf_lod_distance_, 0.0f);
    commands.bindPipeline(*pipeline_);
    commands.bindInstanceBuffer(*instance_buffer_);
    Texture* texture = texture_ != nullptr ? texture_ : default_texture_.get();
    commands.bindTexture(texture->rhiTexture(), rhi::TextureSlot::Albedo);
    const float low_distance = low_vertex_buffer_ != nullptr ? low_distance_ : 0.0f;
    // 主网格：有低模时远处实例退化；低模：近处实例退化，两次 draw 共用实例缓冲
    push.lod_split_ = glm::vec4(low_distance, 0.0f, 0.0f, 0.0f);
    commands.bindVertexBuffer(*vertex_buffer_);
    commands.bindIndexBuffer(*index_buffer_);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    commands.drawIndexedInstanced(12, static_cast<std::uint32_t>(instances_.size()));
    draw_calls_ = 1;
    if (low_vertex_buffer_ != nullptr && low_index_buffer_ != nullptr) {
        push.lod_split_ = glm::vec4(low_distance, 1.0f, 0.0f, 0.0f);
        commands.bindVertexBuffer(*low_vertex_buffer_);
        commands.bindIndexBuffer(*low_index_buffer_);
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        commands.drawIndexedInstanced(low_index_count_,
                                      static_cast<std::uint32_t>(instances_.size()));
        draw_calls_ = 2;
    }
}

} // namespace ow::gfx
