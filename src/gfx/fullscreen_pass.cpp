// 全屏 pass 实现：加载全屏顶点着色器与指定片元着色器，创建无顶点输入管线。

#include "ow/gfx/fullscreen_pass.hpp"

#include <format>
#include <fstream>
#include <stdexcept>
#include <vector>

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

FullscreenPass::FullscreenPass(rhi::Device& device, std::string_view shader_dir,
                               std::string_view fragment_name) {
    const std::vector<std::byte> vertex_shader =
        readBinary(std::format("{}/fullscreen.vert.spv", shader_dir));
    const std::vector<std::byte> fragment_shader =
        readBinary(std::format("{}/{}.frag.spv", shader_dir, fragment_name));

    rhi::PipelineDesc desc{};
    desc.vertexShader_ = vertex_shader;
    desc.fragmentShader_ = fragment_shader;
    desc.vertexLayout_ = {};  // 全屏三角形不使用顶点缓冲
    desc.depthTest_ = false;
    desc.depthWrite_ = false;
    desc.cullBack_ = false;
    desc.pushConstantSize_ = 0;
    desc.uniformBuffer_ = false;
    desc.texture_ = true;
    desc.blend_ = false;
    pipeline_ = device.createPipeline(desc);
}

FullscreenPass::~FullscreenPass() = default;

void FullscreenPass::draw(rhi::CommandList& commands, rhi::Texture& source) {
    commands.bindPipeline(*pipeline_);
    commands.bindTexture(source);
    commands.draw(3);
}

} // namespace ow::gfx
