// KTX2 BC7 2D 数组端到端测试：解码、逐层 mip 上传、sampler2DArray 采样。
// 两层分别红/绿，level1 层1 蓝；按 layer/lod 采样并回读像素。

#include <ow/gfx/ktx2.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include "bc7enc.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

std::vector<std::byte> loadSpirv(const char* name) {
    const std::string path = std::string(OW_SHADER_DIR) + "/" + name;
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

// 用 bc7enc 编码一个 4x4 纯色块
std::array<std::byte, 16> encodeBlock(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    std::array<unsigned char, 64> rgba{};
    for (std::size_t i = 0; i < 16; ++i) {
        rgba[i * 4 + 0] = r;
        rgba[i * 4 + 1] = g;
        rgba[i * 4 + 2] = b;
        rgba[i * 4 + 3] = 255;
    }
    bc7enc_compress_block_params params{};
    bc7enc_compress_block_params_init(&params);
    std::array<std::byte, 16> block{};
    // 返回值只表示块是否含透明像素，不是错误码；块总会编码
    (void)bc7enc_compress_block(block.data(), rgba.data(), &params);
    return block;
}

void appendBlocks(std::vector<std::byte>& out, const std::array<std::byte, 16>& block,
                  int count) {
    for (int i = 0; i < count; ++i) {
        out.insert(out.end(), block.begin(), block.end());
    }
}

ow::gfx::Ktx2Image makeImage() {
    bc7enc_compress_block_init();
    ow::gfx::Ktx2Image image;
    image.format_ = ow::rhi::TextureFormat::Bc7Unorm;
    image.width_ = 8;
    image.height_ = 8;
    image.layers_ = 2;

    // level0：每层 8x8 = 4 个块
    ow::gfx::Ktx2Level level0;
    level0.width_ = 8;
    level0.height_ = 8;
    appendBlocks(level0.data_, encodeBlock(255, 0, 0), 4);
    appendBlocks(level0.data_, encodeBlock(0, 255, 0), 4);
    image.levels_.push_back(std::move(level0));

    // level1：每层 4x4 = 1 个块
    ow::gfx::Ktx2Level level1;
    level1.width_ = 4;
    level1.height_ = 4;
    appendBlocks(level1.data_, encodeBlock(255, 255, 0), 1);
    appendBlocks(level1.data_, encodeBlock(0, 0, 255), 1);
    image.levels_.push_back(std::move(level1));
    return image;
}

std::filesystem::path writeTemp(const std::vector<std::byte>& bytes) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("ow_ktx2_array_" + std::to_string(::getpid()) + ".ktx2");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return path;
}

} // namespace

int main() {
    using namespace ow;
    std::filesystem::path temp_path;
    try {
        gfx::Platform platform;
        gfx::Window window("OW KTX2 BC7 数组测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        temp_path = writeTemp(gfx::encodeKtx2(makeImage()));
        const std::shared_ptr<gfx::Texture> texture =
            gfx::Texture::load(*device, temp_path.string());
        check(texture->size().width_ == 8 && texture->size().height_ == 8,
              "KTX2 BC7 数组尺寸");

        const std::vector<std::byte> vertex_shader = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> fragment_shader = loadSpirv("texture_array.frag.spv");
        rhi::PipelineDesc pipeline_desc{};
        pipeline_desc.vertexShader_ = vertex_shader;
        pipeline_desc.fragmentShader_ = fragment_shader;
        pipeline_desc.depthTest_ = false;
        pipeline_desc.depthWrite_ = false;
        pipeline_desc.cullBack_ = false;
        pipeline_desc.texture_ = true;
        pipeline_desc.pushConstantSize_ = 2 * sizeof(float);
        pipeline_desc.pushConstantsToFragment_ = true;
        pipeline_desc.color_format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        pipeline_desc.sample_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createPipeline(pipeline_desc);
        check(pipeline != nullptr, "数组采样管线创建");

        rhi::RenderTargetDesc target_desc{};
        target_desc.size_ = {64, 64};
        target_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> target =
            device->createRenderTarget(target_desc);

        const auto render_layer = [&](float layer, float lod) {
            device->beginFrame();
            {
                rhi::CommandList& commands = device->commandList();
                rhi::RenderTarget* targets[] = {target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.clear_color_ = {
                    .red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                commands.beginPass(pass);
                commands.bindPipeline(*pipeline);
                commands.bindTexture(texture->rhiTexture(), rhi::TextureSlot::Albedo);
                const std::array<float, 2> push{layer, lod};
                commands.pushConstants(push.data(), sizeof(float) * 2);
                commands.draw(3);
                commands.endPass();
            }
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(*target, pixels);
            const std::size_t index = (32 * 64 + 32) * 4;
            return std::array<int, 3>{static_cast<int>(pixels[index]),
                                      static_cast<int>(pixels[index + 1]),
                                      static_cast<int>(pixels[index + 2])};
        };

        const std::array<int, 3> red = render_layer(0.0f, 0.0f);
        check(red[0] > 200 && red[1] < 60 && red[2] < 60,
              "level0 层0 采样红色");
        const std::array<int, 3> green = render_layer(1.0f, 0.0f);
        check(green[1] > 200 && green[0] < 60 && green[2] < 60,
              "level0 层1 采样绿色");
        const std::array<int, 3> blue = render_layer(1.0f, 1.0f);
        check(blue[2] > 200 && blue[0] < 60 && blue[1] < 60,
              "level1 层1 采样蓝色");
        const std::array<int, 3> yellow = render_layer(0.0f, 1.0f);
        check(yellow[0] > 200 && yellow[1] > 200 && yellow[2] < 60,
              "level1 层0 采样黄色");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        std::filesystem::remove(temp_path);
        if (g_failures == 0) {
            std::printf("[OK] KTX2 BC7 数组全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        if (!temp_path.empty()) {
            std::filesystem::remove(temp_path);
        }
        std::printf("[FAIL] KTX2 BC7 数组异常：%s\n", error.what());
        return 1;
    }
}
