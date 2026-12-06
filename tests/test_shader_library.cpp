// 着色器库测试：GLSL 运行时编译、SPIR-V 反射、内存/磁盘缓存与错误路径。
// 纯 CPU 测试，不创建窗口；需要 shaderc 的 glslc 在 PATH 中。

#include <ow/gfx/shader.hpp>

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

#ifndef OW_SHADER_SOURCE_DIR
#error "OW_SHADER_SOURCE_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

const ow::gfx::VertexInput* findVertexInput(const ow::gfx::ShaderReflection& reflection,
                                            std::uint32_t location) {
    for (const ow::gfx::VertexInput& input : reflection.vertex_inputs_) {
        if (input.location_ == location) {
            return &input;
        }
    }
    return nullptr;
}

} // namespace

int main() {
    const std::filesystem::path source_dir(OW_SHADER_SOURCE_DIR);
    const std::filesystem::path compiled_dir(OW_SHADER_DIR);
    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() /
        ("ow-shader-test-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir / "cache", ec);
    if (ec) {
        std::fprintf(stderr, "[FAIL] 无法创建测试目录：%s\n", ec.message().c_str());
        return 1;
    }

    try {
        ow::gfx::ShaderLibraryOptions options;
        options.cache_dir_ = temp_dir / "cache";
        options.glslc_path_ = "glslc";
        ow::gfx::ShaderLibrary library(options);

        // 顶点着色器：阶段推断、push constant 大小、顶点输入 location/分量数
        const auto vertex = library.load(source_dir / "object.vert");
        check(vertex != nullptr, "object.vert 加载失败");
        check(vertex->stage() == ow::gfx::ShaderStage::Vertex, "object.vert 阶段错误");
        check(vertex->reflection().entry_point_ == "main", "object.vert 入口点错误");
        check(vertex->reflection().push_constant_size_ == 128,
              "object.vert push constant 应为 128 字节");
        check(vertex->reflection().vertex_inputs_.size() == 4, "object.vert 顶点输入应为 4 个");
        const auto* position = findVertexInput(vertex->reflection(), 0);
        const auto* normal = findVertexInput(vertex->reflection(), 1);
        const auto* uv = findVertexInput(vertex->reflection(), 2);
        const auto* color = findVertexInput(vertex->reflection(), 3);
        check(position != nullptr && position->component_count_ == 3,
              "object.vert location 0 应为 vec3");
        check(normal != nullptr && normal->component_count_ == 3,
              "object.vert location 1 应为 vec3");
        check(uv != nullptr && uv->component_count_ == 2, "object.vert location 2 应为 vec2");
        check(color != nullptr && color->component_count_ == 3,
              "object.vert location 3 应为 vec3");
        const auto* frame = vertex->reflection().findDescriptor(0, 0);
        check(frame != nullptr && frame->type_ == ow::gfx::DescriptorType::UniformBuffer,
              "object.vert set0/binding0 应为 uniform buffer");

        // 片段着色器：多 set 采样器、无顶点输入
        const auto fragment = library.load(source_dir / "pbr.frag");
        check(fragment != nullptr, "pbr.frag 加载失败");
        check(fragment->stage() == ow::gfx::ShaderStage::Fragment, "pbr.frag 阶段错误");
        check(fragment->reflection().push_constant_size_ == 128,
              "pbr.frag push constant 应为 128 字节");
        check(fragment->reflection().vertex_inputs_.empty(), "片段着色器不应报告顶点输入");
        const auto* albedo = fragment->reflection().findDescriptor(1, 0);
        const auto* orm = fragment->reflection().findDescriptor(3, 0);
        const auto* probe = fragment->reflection().findDescriptor(7, 0);
        const auto* sdf = fragment->reflection().findDescriptor(13, 0);
        check(albedo != nullptr &&
                  albedo->type_ == ow::gfx::DescriptorType::CombinedImageSampler,
              "pbr.frag set1/binding0 应为 combined image sampler");
        check(orm != nullptr && orm->type_ == ow::gfx::DescriptorType::CombinedImageSampler,
              "pbr.frag set3/binding0 应为 combined image sampler");
        check(probe != nullptr, "pbr.frag 缺少 set7 探针采样器");
        check(sdf != nullptr, "pbr.frag 缺少 set13 SDF 采样器");

        // 计算着色器：storage buffer / 采样纹理 / local size / push constant
        const auto compute = library.load(source_dir / "hzb.comp");
        check(compute != nullptr, "hzb.comp 加载失败");
        check(compute->stage() == ow::gfx::ShaderStage::Compute, "hzb.comp 阶段错误");
        check(compute->reflection().local_size_[0] == 8 &&
                  compute->reflection().local_size_[1] == 8 &&
                  compute->reflection().local_size_[2] == 1,
              "hzb.comp local size 应为 8x8x1");
        check(compute->reflection().push_constant_size_ == 16,
              "hzb.comp push constant 应为 16 字节");
        const auto* hzb_buffer = compute->reflection().findDescriptor(0, 0);
        const auto* depth_texture = compute->reflection().findDescriptor(1, 0);
        check(hzb_buffer != nullptr &&
                  hzb_buffer->type_ == ow::gfx::DescriptorType::StorageBuffer,
              "hzb.comp set0/binding0 应为 storage buffer");
        check(depth_texture != nullptr &&
                  depth_texture->type_ == ow::gfx::DescriptorType::CombinedImageSampler,
              "hzb.comp set1/binding0 应为 combined image sampler");

        // storage image（image2D）不能被误判成采样纹理
        const auto storage_image = library.load(source_dir / "storage_image_test.comp");
        const auto* visibility = storage_image->reflection().findDescriptor(0, 0);
        check(visibility != nullptr &&
                  visibility->type_ == ow::gfx::DescriptorType::StorageImage,
              "storage_image_test.comp set0/binding0 应为 storage image");

        check(ow::gfx::combinedPushConstantSize(*vertex, *fragment) == 128,
              "合并 push constant 大小错误");

        // 内存缓存：同一文件第二次加载应返回同一对象
        const auto vertex_again = library.load(source_dir / "object.vert");
        check(vertex_again.get() == vertex.get(), "同一源文件应命中内存缓存");
        ow::gfx::ShaderLibraryStats stats = library.stats();
        check(stats.memory_hits_ >= 1, "内存缓存命中计数未增加");
        check(stats.compilations_ == 4, "首次加载应编译 4 个源文件");

        // 磁盘缓存：新实例应直接读取 SPIR-V，不调用 glslc
        ow::gfx::ShaderLibrary cached_library(options);
        const auto cached_vertex = cached_library.load(source_dir / "object.vert");
        check(cached_library.stats().disk_hits_ >= 1, "第二个实例应命中磁盘缓存");
        check(cached_library.stats().compilations_ == 0, "磁盘缓存命中不应调用编译器");
        check(cached_vertex->reflection().push_constant_size_ == 128,
              "磁盘缓存反射结果错误");

        // 预编译 SPIR-V 直接加载
        const auto compiled = library.load(compiled_dir / "object.vert.spv");
        check(compiled != nullptr && compiled->stage() == ow::gfx::ShaderStage::Vertex,
              "预编译 SPIR-V 阶段识别错误");
        check(compiled->reflection().push_constant_size_ == 128,
              "预编译 SPIR-V push constant 反射错误");

        // 内存源码缓存与失效：同名不同源码应生成不同模块
        constexpr std::string_view vertex_source = R"(#version 450
layout(location = 0) in vec3 position;
void main() { gl_Position = vec4(position, 1.0); }
)";
        constexpr std::string_view vertex_source_changed = R"(#version 450
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
void main() { gl_Position = vec4(position, 1.0) + vec4(uv, 0.0, 0.0); }
)";
        const auto memory_a = library.loadFromSource(ow::gfx::ShaderStage::Vertex,
                                                     vertex_source, "memory.vert");
        const auto memory_b = library.loadFromSource(ow::gfx::ShaderStage::Vertex,
                                                     vertex_source, "memory.vert");
        check(memory_a.get() == memory_b.get(), "相同内存源码应命中缓存");
        check(memory_a->reflection().vertex_inputs_.size() == 1, "内存源码顶点输入错误");
        const auto memory_c = library.loadFromSource(ow::gfx::ShaderStage::Vertex,
                                                     vertex_source_changed, "memory.vert");
        check(memory_c.get() != memory_a.get(), "源码变化后应生成新模块");
        check(memory_c->reflection().vertex_inputs_.size() == 2, "新源码反射未更新");

        // 编译错误必须抛出带编译器日志的异常
        bool threw = false;
        try {
            (void)library.loadFromSource(ow::gfx::ShaderStage::Vertex,
                                         "#version 450\nvoid main() { invalid; }\n",
                                         "broken.vert");
        } catch (const std::exception& error) {
            threw = std::string(error.what()).find("着色器编译失败") != std::string::npos;
        }
        check(threw, "非法 GLSL 应抛出编译失败异常");

        if (g_failures == 0) {
            std::printf("[OK] shader_library：反射/缓存/编译错误路径全部通过\n");
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 着色器库异常：%s\n", error.what());
        ++g_failures;
    }

    std::filesystem::remove_all(temp_dir, ec);
    return g_failures == 0 ? 0 : 1;
}
