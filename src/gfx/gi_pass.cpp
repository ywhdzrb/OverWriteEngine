// 屏幕空间 SDF GI 通道实现。

#include "ow/gfx/gi_pass.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <span>
#include <stdexcept>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>

namespace ow::gfx {
namespace {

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
