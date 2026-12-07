// TAA 实现：每帧 Halton 抖动、历史重投影、深度拒绝与邻域钳制。
#include "ow/gfx/taa.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <glm/gtc/matrix_inverse.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

std::vector<std::byte> readBinaryFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("无法读取着色器：" + path);
    }
    stream.seekg(0, std::ios::end);
    const std::streamoff size = stream.tellg();
    if (size <= 0) {
        throw std::runtime_error("着色器为空：" + path);
    }
    stream.seekg(0, std::ios::beg);
    std::vector<std::byte> data(static_cast<std::size_t>(size));
    stream.read(reinterpret_cast<char*>(data.data()), size);
    if (!stream) {
        throw std::runtime_error("着色器读取失败：" + path);
    }
    return data;
}

// Halton 低差异序列：2/3 基底，8 帧内覆盖亚像素
float halton(std::uint32_t index, std::uint32_t base) noexcept {
    float result = 0.0f;
    float fraction = 1.0f;
    while (index > 0U) {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}

} // namespace

TaaPass::TaaPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent,
                 rhi::RenderTargetFormat color_format)
    : device_(device), shader_dir_(shader_dir), extent_(extent), format_(color_format) {
    createTargets();
    createPipelineAndUniforms();
}

TaaPass::~TaaPass() = default;

void TaaPass::createTargets() {
    rhi::RenderTargetDesc desc{};
    desc.size_ = extent_;
    desc.format_ = format_;
    history_[0] = device_.createRenderTarget(desc);
    history_[1] = device_.createRenderTarget(desc);
}

void TaaPass::createPipelineAndUniforms() {
    static_assert(sizeof(Uniforms) == 160,
                  "TAA uniform 必须匹配 std140（mat4 + mat4 + vec4 + vec4）");
    const std::vector<std::byte> vertex_shader =
        readBinaryFile(shader_dir_ + "/fullscreen.vert.spv");
    const std::vector<std::byte> fragment_shader =
        readBinaryFile(shader_dir_ + "/taa.frag.spv");

    rhi::PipelineDesc desc{};
    desc.vertexShader_ = vertex_shader;
    desc.fragmentShader_ = fragment_shader;
    desc.vertexLayout_ = {};
    desc.depthTest_ = false;
    desc.depthWrite_ = false;
    desc.cullBack_ = false;
    desc.pushConstantSize_ = 0;
    desc.uniformBuffer_ = false;
    desc.texture_ = true;
    desc.blend_ = false;
    desc.color_format_ = format_;
    pipeline_ = device_.createPipeline(desc);

    // 1x1 Rgba16Float 黑色占位速度纹理
    {
        rhi::TextureDesc fallback_desc{};
        fallback_desc.size_ = {1, 1};
        fallback_desc.format_ = rhi::TextureFormat::Rgba16Float;
        fallback_desc.generateMipmaps_ = false;
        const std::byte fallback_pixels[8] = {};
        fallback_desc.pixels_ = fallback_pixels;
        velocity_fallback_ = device_.createTexture(fallback_desc);
    }

    const std::uint32_t slots = std::max(device_.frameSlotCount(), 1U);
    uniform_buffers_.resize(slots);
    uniform_sets_.resize(slots);
    for (std::uint32_t slot = 0; slot < slots; ++slot) {
        rhi::BufferDesc buffer_desc{};
        buffer_desc.usage_ = rhi::BufferUsage::Uniform;
        buffer_desc.size_ = static_cast<std::uint32_t>(sizeof(Uniforms));
        buffer_desc.dynamic_ = true;
        uniform_buffers_[slot] = device_.createBuffer(buffer_desc);
        uniform_sets_[slot] = device_.createPassUniformSet(*uniform_buffers_[slot]);
    }
}

void TaaPass::resize(rhi::Extent2D extent) {
    if (extent.width_ == extent_.width_ && extent.height_ == extent_.height_) {
        return;
    }
    device_.waitIdle();
    extent_ = extent;
    createTargets();
    reset();
}

void TaaPass::reset() noexcept {
    has_history_ = false;
    frame_index_ = 0;
    prev_view_projection_ = glm::mat4(1.0f);
    history_index_ = 0;
    jitter_ndc_ = glm::vec2(0.0f);
}

void TaaPass::beginFrame(Camera& camera) {
    if (extent_.width_ == 0 || extent_.height_ == 0) {
        return;
    }
    const std::uint32_t index = frame_index_++;
    const float x = halton(index + 1U, 2U) - 0.5f;
    const float y = halton(index + 1U, 3U) - 0.5f;
    jitter_ndc_ = glm::vec2(x * 2.0f / static_cast<float>(extent_.width_),
                            y * 2.0f / static_cast<float>(extent_.height_));
    camera.setJitter(jitter_ndc_);
}

rhi::RenderTarget& TaaPass::resolve(rhi::CommandList& commands, rhi::Texture& scene_color,
                                    rhi::Texture& scene_depth, const Camera& camera,
                                    rhi::Texture* velocity) {
    if (extent_.width_ == 0 || extent_.height_ == 0) {
        throw std::runtime_error("TAA resolve：目标尺寸为 0");
    }
    const std::uint32_t slot = device_.frameSlot();
    const glm::mat4 current_view_projection =
        camera.projectionMatrix() * camera.viewMatrix();

    Uniforms uniforms{};
    uniforms.inv_view_projection_ = glm::inverse(current_view_projection);
    uniforms.prev_view_projection_ = prev_view_projection_;
    const float current_weight =
        has_history_ ? std::max(1.0f / static_cast<float>(std::max(frame_index_, 1U)), 0.1f)
                     : 1.0f;
    uniforms.params_ = glm::vec4(has_history_ ? 1.0f : 0.0f, current_weight,
                                 1.0f / static_cast<float>(extent_.width_),
                                 1.0f / static_cast<float>(extent_.height_));
    uniforms.params2_ = glm::vec4(velocity != nullptr ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    uniform_buffers_[slot]->update(std::as_bytes(std::span(&uniforms, 1)));

    rhi::RenderTarget& output = *history_[history_index_];
    rhi::RenderTarget& previous = *history_[1U - history_index_];

    commands.bindPipeline(*pipeline_);
    commands.bindPassUniformSet(*uniform_sets_[slot]);
    commands.bindTexture(scene_color, rhi::TextureSlot::Albedo);
    // 首帧/重置后历史纹理还没有写入过（layout=UNDEFINED），先绑当前颜色占位；
    // shader 在 params.x=0 时不会采样历史。
    rhi::Texture& history_source = has_history_ ? static_cast<rhi::Texture&>(previous)
                                                : scene_color;
    commands.bindTexture(history_source, rhi::TextureSlot::Normal);
    commands.bindTexture(scene_depth, rhi::TextureSlot::MetallicRoughness);
    commands.bindTexture(velocity != nullptr ? *velocity : *velocity_fallback_,
                         rhi::TextureSlot::Environment);

    rhi::RenderTarget* targets[] = {&output};
    rhi::RenderPassDesc pass{};
    pass.color_targets_ = targets;
    pass.depth_target_ = nullptr;
    pass.clear_color_enabled_ = false;
    pass.clear_depth_ = false;
    commands.beginPass(pass);
    commands.draw(3);
    commands.endPass();

    prev_view_projection_ = current_view_projection;
    has_history_ = true;
    history_index_ = 1U - history_index_;
    return output;
}

} // namespace ow::gfx
