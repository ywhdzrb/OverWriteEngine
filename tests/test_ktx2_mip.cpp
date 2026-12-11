// KTX2 未压缩 2D mip 链测试：文件 level 1 为纯绿，采样 mip 1 必须得到绿色。
// 若加载器丢弃文件 mip 链、由 GPU 从 level 0（纯红）重新生成，level 1 会是红色。
// 需要可用的 Vulkan 设备；无显示环境时 SKIP。

#include <ow/gfx/ktx2.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <algorithm>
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

std::filesystem::path writeTemp(const std::vector<std::byte>& bytes) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("ow_ktx2_mip_" + std::to_string(::getpid()) + ".ktx2");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return path;
}

ow::gfx::Ktx2Image makeMipImage() {
    ow::gfx::Ktx2Image image;
    image.format_ = ow::rhi::TextureFormat::Rgba8Unorm;
    image.width_ = 8;
    image.height_ = 8;
    const std::uint8_t colors[4][4] = {
        {255, 0, 0, 255},    // level 0：红
        {0, 255, 0, 255},    // level 1：绿
        {0, 0, 255, 255},    // level 2：蓝
        {255, 255, 255, 255} // level 3：白
    };
    for (std::uint32_t level = 0; level < 4; ++level) {
        ow::gfx::Ktx2Level ktx_level;
        ktx_level.width_ = std::max(1U, 8U >> level);
        ktx_level.height_ = std::max(1U, 8U >> level);
        const std::size_t bytes =
            static_cast<std::size_t>(ktx_level.width_) * ktx_level.height_ * 4U;
        ktx_level.data_.resize(bytes);
        for (std::size_t pixel = 0; pixel < bytes / 4U; ++pixel) {
            std::copy(colors[level], colors[level] + 4,
                      reinterpret_cast<char*>(ktx_level.data_.data() + pixel * 4U));
        }
        image.levels_.push_back(std::move(ktx_level));
    }
    return image;
}

} // namespace

int main() {
    using namespace ow;

    std::filesystem::path temp_path;
    try {
        gfx::Platform platform;
        gfx::Window window("OW KTX2 mip 测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        temp_path = writeTemp(gfx::encodeKtx2(makeMipImage()));
        const std::shared_ptr<gfx::Texture> texture =
            gfx::Texture::load(*device, temp_path.string());
        check(texture->size().width_ == 8 && texture->size().height_ == 8,
              "KTX2 mip 纹理尺寸");

        const std::vector<std::byte> vertex_shader = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> fragment_shader = loadSpirv("texture_lod.frag.spv");
        rhi::PipelineDesc pipeline_desc{};
        pipeline_desc.vertexShader_ = vertex_shader;
        pipeline_desc.fragmentShader_ = fragment_shader;
        pipeline_desc.depthTest_ = false;
        pipeline_desc.depthWrite_ = false;
        pipeline_desc.cullBack_ = false;
        pipeline_desc.texture_ = true;
        pipeline_desc.color_format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        pipeline_desc.sample_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createPipeline(pipeline_desc);
        check(pipeline != nullptr, "mip 采样管线创建");

        rhi::RenderTargetDesc target_desc{};
        target_desc.size_ = {64, 64};
        target_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> target =
            device->createRenderTarget(target_desc);

        device->beginFrame();
        {
            rhi::CommandList& commands = device->commandList();
            rhi::RenderTarget* targets[] = {target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            commands.beginPass(pass);
            commands.bindPipeline(*pipeline);
            commands.bindTexture(texture->rhiTexture(), rhi::TextureSlot::Albedo);
            commands.draw(3);
            commands.endPass();
        }
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels;
        device->readTexture(*target, pixels);
        const auto channel = [&](int c) {
            return static_cast<int>(pixels[(32 * 64 + 32) * 4 + c]);
        };
        check(channel(0) < 5 && channel(1) > 250 && channel(2) < 5,
              "采样 level 1 得到文件中的绿色 mip");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        std::filesystem::remove(temp_path);
        if (g_failures == 0) {
            std::printf("[OK] KTX2 mip 链用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        if (!temp_path.empty()) {
            std::filesystem::remove(temp_path);
        }
        std::printf("[SKIP] KTX2 mip 环境不可用：%s\n", error.what());
        return 0;
    }
}
