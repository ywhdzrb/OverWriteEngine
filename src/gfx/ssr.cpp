// SSR 实现：上一帧颜色/深度 + 相机 VP 做世界空间 ray march。
#include "ow/gfx/ssr.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/texture.hpp"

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

} // namespace

SsrPass::SsrPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent,
                 rhi::RenderTargetFormat color_format)
    : device_(device), shader_dir_(shader_dir), extent_(extent), format_(color_format) {
    createOutputs();
    createPipelineAndUniforms();
}

SsrPass::~SsrPass() = default;

void SsrPass::createOutputs() {
    const std::uint32_t slots = std::max(device_.frameSlotCount(), 1U);
    outputs_.clear();
    outputs_.resize(slots);
    rhi::RenderTargetDesc desc{};
    desc.size_ = extent_;
    desc.format_ = format_;
    for (auto& output : outputs_) {
        output = device_.createRenderTarget(desc);
    }
}

void SsrPass::createPipelineAndUniforms() {
    static_assert(sizeof(Uniforms) == 144,
                  "SSR uniform 必须匹配 std140（mat4 + mat4 + vec4）");
    const std::vector<std::byte> vertex_shader =
        readBinaryFile(shader_dir_ + "/fullscreen.vert.spv");
    const std::vector<std::byte> fragment_shader =
        readBinaryFile(shader_dir_ + "/ssr.frag.spv");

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

    // 首帧/无历史时绑定 1x1 黑纹理占位（shader 用 valid=0 跳过采样）
    const std::array<std::byte, 4> black{std::byte{0}, std::byte{0}, std::byte{0},
                                         std::byte{255}};
    rhi::TextureDesc fallback_desc{};
    fallback_desc.size_ = {1, 1};
    fallback_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
    fallback_desc.pixels_ = std::as_bytes(std::span(black));
    fallback_desc.generateMipmaps_ = false;
    fallback_color_ = device_.createTexture(fallback_desc);
}

void SsrPass::resize(rhi::Extent2D extent) {
    if (extent.width_ == extent_.width_ && extent.height_ == extent_.height_) {
        return;
    }
    device_.waitIdle();
    extent_ = extent;
    createOutputs();
    reset();
}

void SsrPass::reset() noexcept {
    has_history_ = false;
    prev_view_projection_ = glm::mat4(1.0f);
    prev_camera_position_ = glm::vec3(0.0f);
}

void SsrPass::setCurrentView(const Camera& camera) {
    prev_view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
    prev_camera_position_ = camera.position();
    has_history_ = true;
}

rhi::RenderTarget& SsrPass::resolve(rhi::CommandList& commands, rhi::Texture& prev_color,
                                    rhi::Texture& prev_depth) {
    const std::uint32_t slot = device_.frameSlot();
    rhi::RenderTarget& output = *outputs_[slot];

    Uniforms uniforms{};
    uniforms.prev_view_projection_ = prev_view_projection_;
    uniforms.inv_prev_view_projection_ = glm::inverse(prev_view_projection_);
    uniforms.prev_camera_position_ =
        glm::vec4(prev_camera_position_, has_history_ ? 1.0f : 0.0f);
    uniform_buffers_[slot]->update(std::as_bytes(std::span(&uniforms, 1)));

    commands.bindPipeline(*pipeline_);
    commands.bindPassUniformSet(*uniform_sets_[slot]);
    rhi::Texture& color_source = has_history_ ? prev_color : *fallback_color_;
    rhi::Texture& depth_source = has_history_ ? prev_depth : *fallback_color_;
    commands.bindTexture(color_source, rhi::TextureSlot::Albedo);
    commands.bindTexture(depth_source, rhi::TextureSlot::Normal);

    rhi::RenderTarget* targets[] = {&output};
    rhi::RenderPassDesc pass{};
    pass.color_targets_ = targets;
    pass.clear_color_enabled_ = false;
    pass.clear_depth_ = false;
    commands.beginPass(pass);
    commands.draw(3);
    commands.endPass();
    return output;
}

} // namespace ow::gfx
