// 屏幕空间 SDF GI 通道实现。

#include "ow/gfx/gi_pass.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <fstream>
#include <span>
#include <stdexcept>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>

namespace ow::gfx {
namespace {

float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = (half >> 15U) & 1U;
    const std::uint32_t exponent = (half >> 10U) & 0x1FU;
    const std::uint32_t mantissa = half & 0x3FFU;
    float value = 0.0f;
    if (exponent == 0U) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31U) {
        value = mantissa == 0U ? std::numeric_limits<float>::infinity()
                               : std::numeric_limits<float>::quiet_NaN();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400U),
                           static_cast<int>(exponent) - 25);
    }
    return sign != 0U ? -value : value;
}

std::vector<std::byte> readBinary(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error(std::format("无法打开着色器文件：{}", path));
    }
    const std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> buffer(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
        throw std::runtime_error(std::format("读取着色器文件失败：{}", path));
    }
    return buffer;
}

} // namespace

GiPass::GiPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent)
    : device_(device), extent_(extent) {
    // 每帧槽一份 uniform 缓冲与描述符集，避免覆盖在途帧仍在读取的数据
    const std::uint32_t frame_slots = std::max(device_.frameSlotCount(), 1U);
    uniform_buffers_.resize(frame_slots);
    uniform_sets_.resize(frame_slots);
    const Uniforms initial{};
    for (std::uint32_t slot = 0; slot < frame_slots; ++slot) {
        rhi::BufferDesc uniform_desc{};
        uniform_desc.usage_ = rhi::BufferUsage::Uniform;
        uniform_desc.dynamic_ = true;
        uniform_desc.data_ = std::as_bytes(std::span(&initial, 1));
        uniform_buffers_[slot] = device_.createBuffer(uniform_desc);
        uniform_sets_[slot] = device_.createPassUniformSet(*uniform_buffers_[slot]);
    }

    // 零发射体积：默认让所有既有调用方保持无自发光。
    // 用 32³ 而不是 1³：RHI 的 1×1×1 3D 纹理在部分驱动/验证层下
    // 与 sampler3D 组合会触发描述符集绑定告警。
    {
        std::vector<float> zeros(32U * 32U * 32U * 4U, 0.0f);
        rhi::TextureDesc desc{};
        desc.size_ = {32, 32};
        desc.format_ = rhi::TextureFormat::Rgba32Float;
        desc.pixels_ = std::as_bytes(std::span(zeros));
        desc.volume_ = true;
        desc.depth_ = 32;
        desc.generateMipmaps_ = false;
        emission_fallback_ = device_.createTexture(desc);
    }

    createTargets();
    createPipelines(shader_dir);
}

GiPass::~GiPass() = default;

void GiPass::resize(const rhi::Extent2D& extent) {
    if (extent.width_ == extent_.width_ && extent.height_ == extent_.height_) {
        return;
    }
    extent_ = extent;
    createTargets();
    resetHistory();
}

void GiPass::resetHistory() noexcept {
    frame_index_ = 0;
    has_previous_ = false;
}

void GiPass::clearWorldGi() {
    world_gi_.clear();
    world_gi_resolution_ = 0;
    world_gi_texture_.reset();
}

void GiPass::captureWorldGi(rhi::Texture& depth, const glm::vec3& bounds_min,
                            const glm::vec3& bounds_size, const glm::mat4& view_projection,
                            std::uint32_t resolution, std::uint32_t pixel_stride) {
    if (resolution < 2) {
        throw std::invalid_argument("GI 世界缓存分辨率至少为 2");
    }
    pixel_stride = std::max(pixel_stride, 1U);
    const rhi::Extent2D depth_extent = depth.size();
    if (depth_extent.width_ != extent_.width_ || depth_extent.height_ != extent_.height_) {
        throw std::runtime_error("GiPass：世界缓存深度尺寸与 GI 目标不一致");
    }
    if (world_gi_resolution_ != resolution || world_gi_min_ != bounds_min ||
        world_gi_size_ != bounds_size) {
        world_gi_.assign(static_cast<std::size_t>(resolution) * resolution * resolution,
                         glm::vec3(0.0f));
        world_gi_resolution_ = resolution;
        world_gi_min_ = bounds_min;
        world_gi_size_ = bounds_size;
    }
    std::vector<std::byte> depth_bytes;
    std::vector<std::byte> gi_bytes;
    device_.readTexture(depth, depth_bytes);
    device_.readTexture(result(), gi_bytes);
    const std::size_t pixel_count =
        static_cast<std::size_t>(extent_.width_) * extent_.height_;
    if (depth_bytes.size() < pixel_count * sizeof(float) ||
        gi_bytes.size() < pixel_count * 8U) {
        throw std::runtime_error("GiPass：世界缓存读回尺寸不足");
    }
    const glm::mat4 inv_view_projection = glm::inverse(view_projection);
    const int resolution_i = static_cast<int>(resolution);
    for (std::uint32_t y = 0; y < extent_.height_; y += pixel_stride) {
        for (std::uint32_t x = 0; x < extent_.width_; x += pixel_stride) {
            const std::size_t index = static_cast<std::size_t>(y) * extent_.width_ + x;
            float depth_value = 0.0f;
            std::memcpy(&depth_value, depth_bytes.data() + index * sizeof(float),
                        sizeof(depth_value));
            if (!std::isfinite(depth_value) || depth_value <= 0.0f ||
                depth_value >= 0.99999f) {
                continue;
            }
            std::uint16_t raw[3] = {0, 0, 0};
            std::memcpy(&raw[0], gi_bytes.data() + index * 8U, 2U);
            std::memcpy(&raw[1], gi_bytes.data() + index * 8U + 2U, 2U);
            std::memcpy(&raw[2], gi_bytes.data() + index * 8U + 4U, 2U);
            const float ndc_x = 2.0f * (static_cast<float>(x) + 0.5f) /
                                    static_cast<float>(extent_.width_) -
                                1.0f;
            const float ndc_y = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) /
                                           static_cast<float>(extent_.height_);
            glm::vec4 world = inv_view_projection *
                              glm::vec4(ndc_x, ndc_y, depth_value, 1.0f);
            if (std::abs(world.w) < 1e-6f) {
                continue;
            }
            world /= world.w;
            const glm::vec3 uv = (glm::vec3(world) - bounds_min) / bounds_size;
            if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f ||
                uv.z < 0.0f || uv.z > 1.0f) {
                continue;
            }
            const glm::ivec3 voxel =
                glm::clamp(glm::ivec3(uv * static_cast<float>(resolution)), glm::ivec3(0),
                           glm::ivec3(resolution_i - 1));
            const std::size_t cache_index =
                (static_cast<std::size_t>(voxel.z) * resolution + voxel.y) * resolution +
                voxel.x;
            world_gi_[cache_index] =
                glm::vec3(halfToFloat(raw[0]), halfToFloat(raw[1]), halfToFloat(raw[2]));
        }
    }
    // 上传为 3D 纹理（材质路径可采样；离屏查询也走同一缓存）
    std::vector<float> upload(static_cast<std::size_t>(resolution) * resolution *
                                  resolution * 4U,
                              0.0f);
    for (std::size_t i = 0; i < world_gi_.size(); ++i) {
        upload[i * 4U] = world_gi_[i].r;
        upload[i * 4U + 1U] = world_gi_[i].g;
        upload[i * 4U + 2U] = world_gi_[i].b;
        upload[i * 4U + 3U] = 1.0f;
    }
    if (world_gi_texture_ == nullptr ||
        world_gi_texture_->size().width_ != resolution) {
        rhi::TextureDesc desc{};
        desc.size_ = {resolution, resolution};
        desc.format_ = rhi::TextureFormat::Rgba32Float;
        desc.volume_ = true;
        desc.depth_ = resolution;
        desc.generateMipmaps_ = false;
        desc.pixels_ = std::as_bytes(std::span(upload));
        world_gi_texture_ = std::make_shared<Texture>(device_.createTexture(desc));
    } else {
        device_.updateTexture(world_gi_texture_->rhiTexture(),
                              std::as_bytes(std::span(upload)));
    }
}

glm::vec3 GiPass::worldGi(const glm::vec3& world_position) const {
    if (world_gi_.empty() || world_gi_resolution_ < 2) {
        return glm::vec3(0.0f);
    }
    const glm::vec3 uv = (world_position - world_gi_min_) / world_gi_size_;
    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f || uv.z < 0.0f ||
        uv.z > 1.0f) {
        return glm::vec3(0.0f);
    }
    const int res = static_cast<int>(world_gi_resolution_);
    const glm::ivec3 voxel =
        glm::clamp(glm::ivec3(uv * static_cast<float>(res)), glm::ivec3(0),
                   glm::ivec3(res - 1));
    const std::size_t index =
        (static_cast<std::size_t>(voxel.z) * world_gi_resolution_ + voxel.y) *
            world_gi_resolution_ +
        voxel.x;
    return world_gi_[index];
}

std::uint32_t GiPass::frameSlotCount() const noexcept {
    return static_cast<std::uint32_t>(uniform_buffers_.size());
}

void GiPass::createTargets() {
    const auto make_target = [&]() {
        rhi::RenderTargetDesc desc{};
        desc.size_ = extent_;
        // GI 是线性辐射度，路径追踪多反弹可能超过 1.0：用半浮点避免每帧钳制
        desc.format_ = rhi::RenderTargetFormat::Rgba16Float;
        return device_.createRenderTarget(desc);
    };
    current_ = make_target();
    history_a_ = make_target();
    history_b_ = make_target();
    history_ = history_a_.get();
    has_previous_ = false;
    frame_index_ = 0;
}

void GiPass::createPipelines(std::string_view shader_dir) {
    const std::vector<std::byte> fullscreen_vertex =
        readBinary(std::format("{}/fullscreen.vert.spv", shader_dir));

    const auto make_fullscreen = [&](const std::vector<std::byte>& fragment) {
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = fullscreen_vertex;
        desc.fragmentShader_ = fragment;
        desc.vertexLayout_ = {};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.color_format_ = rhi::RenderTargetFormat::Rgba16Float;
        return device_.createPipeline(desc);
    };

    screen_pipeline_ = make_fullscreen(readBinary(std::format("{}/gi_screen.frag.spv", shader_dir)));
    reproject_pipeline_ =
        make_fullscreen(readBinary(std::format("{}/gi_reproject.frag.spv", shader_dir)));
}

void GiPass::render(rhi::CommandList& commands, rhi::Texture& depth, rhi::Texture& sdf_texture,
                    const glm::vec3& sdf_bounds_min, const glm::vec3& sdf_bounds_size,
                    const glm::mat4& view_projection, const glm::vec3& camera_position,
                    rhi::Texture* emission_texture) {
    const rhi::Extent2D depth_extent = depth.size();
    if (depth_extent.width_ != extent_.width_ || depth_extent.height_ != extent_.height_) {
        throw std::runtime_error("GiPass：深度缓冲尺寸与 GI 目标不一致");
    }

    Uniforms uniforms{};
    uniforms.inv_view_projection_ = glm::inverse(view_projection);
    uniforms.prev_view_projection_ = has_previous_ ? previous_view_projection_ : view_projection;
    uniforms.sdf_bounds_min_ = glm::vec4(sdf_bounds_min, 0.0f);
    uniforms.sdf_bounds_size_ = glm::vec4(sdf_bounds_size, 0.0f);
    uniforms.camera_position_ = glm::vec4(camera_position, 1.0f);
    // 首帧直接采用当前帧；之后 1/n 收敛，最低保留 8% 当前帧权重以适缓动场景
    const float current_weight =
        has_previous_ ? std::max(1.0f / static_cast<float>(frame_index_ + 1U), 0.08f) : 1.0f;
    uniforms.params_ = glm::vec4(static_cast<float>(frame_index_) * 0.6180339f, intensity_,
                                 reprojection_enabled_ ? 1.0f : 0.0f, current_weight);
    // y = 最大追踪距离：由 SDF 包围盒决定，避免大场景炉膛被固定 3.5m 截断
    const float max_trace_distance =
        std::max(3.5f, glm::length(sdf_bounds_size) * 1.1f);
    uniforms.trace_params_ =
        glm::vec4(static_cast<float>(bounce_count_), max_trace_distance, 0.0f, 0.0f);
    uniforms.screen_ = glm::vec4(static_cast<float>(extent_.width_),
                                 static_cast<float>(extent_.height_),
                                 1.0f / static_cast<float>(extent_.width_),
                                 1.0f / static_cast<float>(extent_.height_));
    const std::uint32_t frame_slot = std::min(device_.frameSlot(), frameSlotCount() - 1U);
    uniform_buffers_[frame_slot]->update(std::as_bytes(std::span(&uniforms, 1)));

    rhi::RenderTarget* current_target = current_.get();

    // ① 当前帧 GI：深度 + SDF → GI 目标
    {
        rhi::RenderPassDesc pass{};
        rhi::RenderTarget* targets[] = {current_target};
        pass.color_targets_ = targets;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(pass);
        commands.bindPipeline(*screen_pipeline_);
        commands.bindPassUniformSet(*uniform_sets_[frame_slot]);
        commands.bindTexture(depth, rhi::TextureSlot::Albedo);
        commands.bindTexture(sdf_texture, rhi::TextureSlot::Sdf);
        commands.bindTexture(emission_texture != nullptr ? *emission_texture
                                                         : *emission_fallback_,
                             rhi::TextureSlot::Emissive);
        commands.draw(3);
        commands.endPass();
    }

    // 首帧历史目标尚未使用过（布局未定义）：先清空一次，使其转为可采样布局。
    // 否则重投影 pass 采样历史会违反描述符布局要求（VUID-vkCmdDraw-None-09600）。
    if (!has_previous_) {
        rhi::RenderPassDesc init_pass{};
        rhi::RenderTarget* init_targets[] = {history_};
        init_pass.color_targets_ = init_targets;
        init_pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(init_pass);
        commands.endPass();
    }

    // ② 重投影累积：当前 GI + 历史 → 另一张历史目标（双缓冲避免读写同一纹理）
    rhi::RenderTarget* history_source = history_;
    rhi::RenderTarget* output =
        (history_source == history_a_.get()) ? history_b_.get() : history_a_.get();
    {
        rhi::RenderPassDesc pass{};
        rhi::RenderTarget* targets[] = {output};
        pass.color_targets_ = targets;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(pass);
        commands.bindPipeline(*reproject_pipeline_);
        commands.bindPassUniformSet(*uniform_sets_[frame_slot]);
        commands.bindTexture(depth, rhi::TextureSlot::Albedo);
        commands.bindTexture(*current_target, rhi::TextureSlot::Normal);
        commands.bindTexture(*history_source, rhi::TextureSlot::MetallicRoughness);
        commands.draw(3);
        commands.endPass();
    }

    history_ = output;
    previous_view_projection_ = view_projection;
    has_previous_ = true;
    ++frame_index_;
}

rhi::Texture& GiPass::result() noexcept {
    return *history_;
}

rhi::Texture& GiPass::current() noexcept {
    return *current_;
}

} // namespace ow::gfx
