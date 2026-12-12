// 后处理链实现。

#include "ow/gfx/post_process.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "ow/log.hpp"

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

rhi::RenderTargetDesc bloomTargetDesc(rhi::Extent2D extent, rhi::RenderTargetFormat format) {
    rhi::RenderTargetDesc desc{};
    desc.size_ = {std::max(extent.width_ / 2U, 1U), std::max(extent.height_ / 2U, 1U)};
    desc.format_ = format;
    return desc;
}

} // namespace

PostProcess::PostProcess(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent,
                         float bloom_threshold, float bloom_strength)
    : device_(device), extent_(extent), bloom_threshold_(bloom_threshold),
      bloom_strength_(bloom_strength) {
    createTargets();
    createPipelines(shader_dir);
}

PostProcess::~PostProcess() = default;

void PostProcess::resize(const rhi::Extent2D& extent) {
    if (extent.width_ == extent_.width_ && extent.height_ == extent_.height_) {
        return;
    }
    extent_ = extent;
    createTargets();
}

void PostProcess::createTargets() {
    // Bloom 链固定 16F：亮部与模糊结果保留 HDR 动态范围，合成时才做色调映射
    constexpr rhi::RenderTargetFormat BLOOM_FORMAT = rhi::RenderTargetFormat::Rgba16Float;
    bloom_a_ = device_.createRenderTarget(bloomTargetDesc(extent_, BLOOM_FORMAT));
    bloom_b_ = device_.createRenderTarget(bloomTargetDesc(extent_, BLOOM_FORMAT));
}

void PostProcess::createPipelines(std::string_view shader_dir) {
    const std::vector<std::byte> fullscreen_vertex =
        readBinary(std::format("{}/fullscreen.vert.spv", shader_dir));

    const auto makeFullscreen = [&](const std::vector<std::byte>& fragment, bool with_push) {
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = fullscreen_vertex;
        desc.fragmentShader_ = fragment;
        desc.vertexLayout_ = {};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.pushConstantSize_ = with_push ? 16U : 0U;
        desc.pushConstantsToFragment_ = with_push;
        desc.uniformBuffer_ = false;
        desc.texture_ = true;
        desc.blend_ = false;
        desc.sample_count_ = 1;  // Bloom 目标为单采样
        desc.color_format_ = rhi::RenderTargetFormat::Rgba16Float;
        return desc;
    };

    // 注意：desc 持有 span，shader 字节必须活到 createPipeline 返回
    const std::vector<std::byte> bright_fragment =
        readBinary(std::format("{}/bright.frag.spv", shader_dir));
    bright_pipeline_ =
        device_.createPipeline(makeFullscreen(bright_fragment, true));

    const std::vector<std::byte> blur_fragment =
        readBinary(std::format("{}/blur.frag.spv", shader_dir));
    blur_pipeline_ = device_.createPipeline(makeFullscreen(blur_fragment, true));

    // 合成输出到交换链（采样数跟随交换链）
    const std::vector<std::byte> composite_fragment =
        readBinary(std::format("{}/composite.frag.spv", shader_dir));
    rhi::PipelineDesc composite_desc{};
    composite_desc.vertexShader_ = fullscreen_vertex;
    composite_desc.fragmentShader_ = composite_fragment;
    composite_desc.vertexLayout_ = {};
    composite_desc.depthTest_ = false;
    composite_desc.depthWrite_ = false;
    composite_desc.cullBack_ = false;
    composite_desc.texture_ = true;
    composite_desc.pushConstantSize_ = 112U;  // 7 个 vec4：调色/tone/highlight/CA
    composite_desc.pushConstantsToFragment_ = true;
    composite_pipeline_ = device_.createPipeline(composite_desc);

    // 截图/photo mode 用的合成分支：同一套着色器，输出与交换链同格式的离屏目标，
    // 这样 UI（SpriteBatch 默认跟随交换链格式）也能画进同一张截图。
    rhi::PipelineDesc capture_desc = composite_desc;
    capture_desc.color_format_ = device_.swapchainFormat();
    capture_desc.sample_count_ = 1;
    composite_capture_pipeline_ = device_.createPipeline(capture_desc);
}

void PostProcess::prepare(rhi::CommandList& commands, rhi::Texture& scene_color) {
    // bright：场景 → bloom_a
    {
        std::array<rhi::RenderTarget*, 1> targets{bloom_a_.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.clear_color_enabled_ = true;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(pass);
        commands.bindPipeline(*bright_pipeline_);
        commands.bindTexture(scene_color, rhi::TextureSlot::Albedo);
        const float params[4] = {bloom_threshold_, 0.0f, 0.0f, 0.0f};
        commands.pushConstants(params, 16);
        commands.draw(3);
        commands.endPass();
    }

    // 水平模糊：bloom_a → bloom_b
    {
        std::array<rhi::RenderTarget*, 1> targets{bloom_b_.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.clear_color_enabled_ = true;
        commands.beginPass(pass);
        commands.bindPipeline(*blur_pipeline_);
        commands.bindTexture(*bloom_a_, rhi::TextureSlot::Albedo);
        const float direction[4] = {1.0f, 0.0f, 1.0f / static_cast<float>(bloom_a_->size().width_),
                                    0.0f};
        commands.pushConstants(direction, 16);
        commands.draw(3);
        commands.endPass();
    }

    // 垂直模糊：bloom_b → bloom_a
    {
        std::array<rhi::RenderTarget*, 1> targets{bloom_a_.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.clear_color_enabled_ = true;
        commands.beginPass(pass);
        commands.bindPipeline(*blur_pipeline_);
        commands.bindTexture(*bloom_b_, rhi::TextureSlot::Albedo);
        const float direction[4] = {0.0f, 1.0f, 1.0f / static_cast<float>(bloom_b_->size().height_),
                                    0.0f};
        commands.pushConstants(direction, 16);
        commands.draw(3);
        commands.endPass();
    }
}

void PostProcess::setWhiteBalanceTemperature(float kelvin) {
    // Tanner Helland 黑体色近似；白平衡增益取倒数并把绿通道归一到 1
    const float temperature = std::clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
    glm::vec3 color{1.0f};
    if (temperature <= 66.0f) {
        color.r = 1.0f;
        color.g = 0.3900815788f * std::log(temperature) - 0.6318414438f;
        color.b = temperature <= 19.0f
                      ? 0.0f
                      : 0.5432067891f * std::log(temperature - 10.0f) - 1.1962540891f;
    } else {
        color.r = 1.2929361861f * std::pow(temperature - 60.0f, -0.1332047592f);
        color.g = 1.1298908610f * std::pow(temperature - 60.0f, -0.0755148492f);
        color.b = 1.0f;
    }
    color = glm::clamp(color, glm::vec3(0.01f), glm::vec3(1.0f));
    glm::vec3 gains = glm::vec3(1.0f) / color;
    gains /= std::max(gains.g, 1e-6f);
    white_balance_ = gains;
}

void PostProcess::pushCompositeConstants(rhi::CommandList& commands) const {
    const struct {
        float params[4];         // x = Bloom 强度, y = 曝光档数, z = 饱和度, w = 对比度
        float white_balance[4];  // rgb = 白平衡增益, w = 暗角强度
        float grade[4];          // x = lift, y = gain, z = 颗粒强度, w = 时间
        float tint[4];           // rgb = 暗部染色, w = 强度
        float tone[4];           // x = hue-safe k, y = tonemap 前对比, z = 前饱和, w = dither
        float highlight[4];      // rgb = 高光染色, w = 强度
        float ca[4];             // x = 径向色差强度, 其余保留
    } push{
        {bloom_strength_, exposure_, saturation_, contrast_},
        {white_balance_.r, white_balance_.g, white_balance_.b, vignette_},
        {lift_, gain_, grain_, grade_time_},
        {shadow_tint_.r, shadow_tint_.g, shadow_tint_.b, shadow_tint_strength_},
        {tonemap_hue_safe_, pre_contrast_, pre_saturation_, dither_},
        {highlight_tint_.r, highlight_tint_.g, highlight_tint_.b,
         highlight_tint_strength_},
        {chromatic_aberration_, 0.0f, 0.0f, 0.0f},
    };
    commands.pushConstants(&push, 112);
}

void PostProcess::composite(rhi::CommandList& commands, rhi::Texture& scene_color) {
    commands.bindPipeline(*composite_pipeline_);
    commands.bindTexture(scene_color, rhi::TextureSlot::Albedo);
    commands.bindTexture(*bloom_a_, rhi::TextureSlot::Normal);  // set2 = Bloom
    pushCompositeConstants(commands);
    commands.draw(3);
}

void PostProcess::compositeTo(rhi::CommandList& commands, rhi::Texture& scene_color,
                              rhi::RenderTarget& target) {
    std::array<rhi::RenderTarget*, 1> targets{&target};
    rhi::RenderPassDesc pass{};
    pass.color_targets_ = targets;
    pass.clear_color_enabled_ = true;
    pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
    commands.beginPass(pass);
    commands.bindPipeline(*composite_capture_pipeline_);
    commands.bindTexture(scene_color, rhi::TextureSlot::Albedo);
    commands.bindTexture(*bloom_a_, rhi::TextureSlot::Normal);
    pushCompositeConstants(commands);
    commands.draw(3);
    commands.endPass();
}

} // namespace ow::gfx
