// 着色器库：从 GLSL 源或 SPIR-V 加载着色器，运行时编译、反射并缓存。
// 设计：
//   - 源文件经 glslc 编译为 SPIR-V；已编译 .spv 直接读取
//   - SPIR-V 反射描述符 set/binding、push constant、顶点输入、compute local size
//   - 内存缓存按（源内容哈希 + 阶段 + 编译参数）命中；磁盘缓存跨进程复用
//   - 不绑定具体 RHI：ShaderModule::spirv() 直接喂给 rhi::PipelineDesc
// 依赖：glslc（运行时编译 GLSL；仅加载 .spv 时不需要）
// 线程安全：load/clear 内部加锁串行执行，编译期间会阻塞其它加载调用

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ow::gfx {

enum class ShaderStage : std::uint8_t {
    Vertex,
    Fragment,
    Compute,
};

// 描述符类别；与引擎固定描述符布局的名称对应
enum class DescriptorType : std::uint8_t {
    Unknown,
    UniformBuffer,
    StorageBuffer,
    CombinedImageSampler,
    SampledImage,
    StorageImage,
    Sampler,
};

struct DescriptorBinding {
    std::uint32_t set_ = 0;
    std::uint32_t binding_ = 0;
    DescriptorType type_ = DescriptorType::Unknown;
    // 描述符数组长度；0 = runtime array（运行时确定）
    std::uint32_t array_size_ = 1;
    std::string name_;
};

struct VertexInput {
    std::uint32_t location_ = 0;
    std::uint32_t component_count_ = 1;
    std::uint32_t component_width_ = 32;  // 16 / 32 / 64 位分量
    bool integer_ = false;
    std::string name_;
};

struct PushConstantMember {
    std::uint32_t offset_ = 0;
    std::uint32_t size_ = 0;
    std::string name_;
};

// 一个阶段的反射结果
struct ShaderReflection {
    ShaderStage stage_ = ShaderStage::Vertex;
    std::string entry_point_ = "main";
    std::vector<DescriptorBinding> descriptors_;
    std::vector<VertexInput> vertex_inputs_;
    std::vector<PushConstantMember> push_constant_members_;
    std::uint32_t push_constant_size_ = 0;
    std::array<std::uint32_t, 3> local_size_{1, 1, 1};  // 仅 compute 有意义

    // 查找指定 set/binding；不存在返回 nullptr
    [[nodiscard]] const DescriptorBinding* findDescriptor(std::uint32_t set,
                                                          std::uint32_t binding) const noexcept;
    [[nodiscard]] bool usesDescriptorSet(std::uint32_t set) const noexcept;
    [[nodiscard]] bool hasPushConstants() const noexcept { return push_constant_size_ > 0; }
};

// 已编译的着色器：SPIR-V 字节 + 反射结果；由 ShaderLibrary 缓存并共享
class ShaderModule {
public:
    ShaderModule(ShaderStage stage, std::string source_path, std::uint64_t source_hash,
                 std::vector<std::byte> spirv, ShaderReflection reflection);

    [[nodiscard]] ShaderStage stage() const noexcept { return stage_; }
    [[nodiscard]] const std::string& sourcePath() const noexcept { return source_path_; }
    [[nodiscard]] std::uint64_t sourceHash() const noexcept { return source_hash_; }
    [[nodiscard]] std::span<const std::byte> spirv() const noexcept { return spirv_; }
    [[nodiscard]] const ShaderReflection& reflection() const noexcept { return reflection_; }
    [[nodiscard]] std::size_t byteSize() const noexcept { return spirv_.size(); }

private:
    ShaderStage stage_;
    std::string source_path_;
    std::uint64_t source_hash_;
    std::vector<std::byte> spirv_;
    ShaderReflection reflection_;
};

struct ShaderLibraryOptions {
    // 磁盘缓存目录；空 = $XDG_CACHE_HOME/overwrite-engine/shaders（或 ~/.cache/...）
    std::filesystem::path cache_dir_;
    // glslc 可执行文件；默认从 PATH 查找
    std::string glslc_path_ = "glslc";
    std::vector<std::filesystem::path> include_dirs_;
    std::vector<std::string> defines_;
    bool enable_disk_cache_ = true;
    bool force_recompile_ = false;
    // 传给 glslc 的额外参数（例如 --target-env=vulkan1.3）
    std::vector<std::string> compiler_flags_;
};

struct ShaderLibraryStats {
    std::uint64_t memory_hits_ = 0;   // 命中内存缓存
    std::uint64_t disk_hits_ = 0;     // 命中磁盘 SPIR-V 缓存
    std::uint64_t compilations_ = 0;  // 实际调用 glslc 的次数
    std::uint64_t modules_ = 0;       // 当前内存缓存条目数
};

class ShaderLibrary {
public:
    explicit ShaderLibrary(ShaderLibraryOptions options = {});
    ~ShaderLibrary();
    ShaderLibrary(const ShaderLibrary&) = delete;
    ShaderLibrary& operator=(const ShaderLibrary&) = delete;

    // 加载 .glsl/.vert/.frag/.comp（运行时编译）或 .spv（直接读取）。
    // stage 为空时按扩展名推断；.spv 可从 SPIR-V 入口点自动识别阶段。
    [[nodiscard]] std::shared_ptr<const ShaderModule> load(
        const std::filesystem::path& path,
        std::optional<ShaderStage> stage = std::nullopt);

    // 从内存源码编译；name 仅用于日志和缓存标识
    [[nodiscard]] std::shared_ptr<const ShaderModule> loadFromSource(
        ShaderStage stage, std::string_view source, std::string_view name = "<memory>");

    // 清空内存缓存（磁盘缓存保留）
    void clear();

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] ShaderLibraryStats stats() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// 合并顶点/片段两个阶段的 push constant 大小（取最大）。
// PipelineDesc::pushConstantSize_ 可直接使用该值。
[[nodiscard]] std::uint32_t combinedPushConstantSize(const ShaderModule& vertex,
                                                     const ShaderModule& fragment);

[[nodiscard]] const char* shaderStageName(ShaderStage stage) noexcept;
[[nodiscard]] const char* descriptorTypeName(DescriptorType type) noexcept;

} // namespace ow::gfx
