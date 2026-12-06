// 着色器库实现：glslc 运行时编译、SPIR-V 反射、内存/磁盘缓存。
// 反射只解析管线用得到的元数据（描述符、push constant、顶点输入、local size），
// 不做完整 SPIR-V 语义验证；能够识别 glslc 常见输出即可。

#include "ow/gfx/shader.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "ow/log.hpp"

extern char** environ;

namespace ow::gfx {
namespace {

constexpr std::uint32_t kSpirvMagic = 0x07230203U;

// SPIR-V 指令码（只列反射用到的）
enum : std::uint16_t {
    kOpName = 5,
    kOpMemberName = 6,
    kOpEntryPoint = 15,
    kOpExecutionMode = 16,
    kOpTypeVoid = 19,
    kOpTypeBool = 20,
    kOpTypeInt = 21,
    kOpTypeFloat = 22,
    kOpTypeVector = 23,
    kOpTypeMatrix = 24,
    kOpTypeImage = 25,
    kOpTypeSampler = 26,
    kOpTypeSampledImage = 27,
    kOpTypeArray = 28,
    kOpTypeRuntimeArray = 29,
    kOpTypeStruct = 30,
    kOpTypePointer = 32,
    kOpConstant = 43,
    kOpSpecConstant = 50,
    kOpVariable = 59,
    kOpDecorate = 71,
    kOpMemberDecorate = 72,
};

enum : std::uint32_t {
    kDecorationBlock = 2,
    kDecorationBufferBlock = 3,
    kDecorationArrayStride = 6,
    kDecorationBuiltIn = 11,
    kDecorationLocation = 30,
    kDecorationBinding = 33,
    kDecorationDescriptorSet = 34,
    kDecorationOffset = 35,
};

enum : std::uint32_t {
    kStorageClassUniformConstant = 0,
    kStorageClassInput = 1,
    kStorageClassUniform = 2,
    kStorageClassPushConstant = 9,
    kStorageClassStorageBuffer = 12,
};

enum : std::uint32_t {
    kExecutionModelVertex = 0,
    kExecutionModelFragment = 4,
    kExecutionModelCompute = 5,
};

enum : std::uint32_t {
    kExecutionModeLocalSize = 17,
};

struct TypeInfo {
    enum class Kind : std::uint8_t {
        Unknown,
        Void,
        Bool,
        Int,
        Float,
        Vector,
        Matrix,
        Image,
        Sampler,
        SampledImage,
        Array,
        RuntimeArray,
        Struct,
        Pointer,
    };
    Kind kind_ = Kind::Unknown;
    std::uint32_t width_ = 32;
    bool signed_ = false;
    std::uint32_t component_type_ = 0;
    std::uint32_t count_ = 0;
    std::uint32_t element_type_ = 0;
    std::uint32_t length_id_ = 0;
    std::uint32_t storage_class_ = 0;
    std::uint32_t sampled_ = 0;  // OpTypeImage: 0 未知 / 1 采样 / 2 storage
    std::vector<std::uint32_t> member_types_;
};

struct VariableInfo {
    std::uint32_t pointer_type_ = 0;
    std::uint32_t storage_class_ = 0;
};

struct EntryPointInfo {
    ShaderStage stage_ = ShaderStage::Vertex;
    std::uint32_t id_ = 0;
    std::string name_;
};

std::uint64_t memberKey(std::uint32_t type_id, std::uint32_t member) {
    return (static_cast<std::uint64_t>(type_id) << 32U) | member;
}

// 读取 SPIR-V 字面量字符串（NUL 结尾，按 4 字节打包）
std::string readLiteral(const std::uint32_t* words, std::size_t word_count) {
    std::string result;
    for (std::size_t i = 0; i < word_count; ++i) {
        const std::uint32_t word = words[i];
        for (int byte = 0; byte < 4; ++byte) {
            const char ch = static_cast<char>((word >> (byte * 8)) & 0xFFU);
            if (ch == '\0') {
                return result;
            }
            result.push_back(ch);
        }
    }
    return result;
}

std::optional<ShaderStage> stageFromExecutionModel(std::uint32_t model) {
    switch (model) {
    case kExecutionModelVertex:
        return ShaderStage::Vertex;
    case kExecutionModelFragment:
        return ShaderStage::Fragment;
    case kExecutionModelCompute:
        return ShaderStage::Compute;
    default:
        return std::nullopt;
    }
}

class SpirvReflector {
public:
    ShaderReflection reflect(std::span<const std::byte> spirv,
                             std::optional<ShaderStage> requested_stage);

private:
    const TypeInfo* type(std::uint32_t id) const;
    std::uint32_t pointeeType(std::uint32_t pointer_type) const;
    std::uint32_t typeSize(std::uint32_t type_id, int depth = 0) const;
    void buildDescriptors(ShaderReflection& reflection) const;
    void buildPushConstants(ShaderReflection& reflection) const;
    void buildVertexInputs(ShaderReflection& reflection) const;

    std::unordered_map<std::uint32_t, TypeInfo> types_;
    std::unordered_map<std::uint32_t, VariableInfo> variables_;
    std::unordered_map<std::uint32_t, std::string> names_;
    std::unordered_map<std::uint64_t, std::string> member_names_;
    std::unordered_map<std::uint32_t, std::uint64_t> constants_;
    std::unordered_map<std::uint32_t, std::uint32_t> descriptor_sets_;
    std::unordered_map<std::uint32_t, std::uint32_t> bindings_;
    std::unordered_map<std::uint32_t, std::uint32_t> locations_;
    std::unordered_map<std::uint64_t, std::uint32_t> member_offsets_;
    std::unordered_map<std::uint32_t, std::uint32_t> array_strides_;
    std::unordered_set<std::uint32_t> builtins_;
    std::unordered_set<std::uint32_t> block_types_;
    std::unordered_set<std::uint32_t> buffer_block_types_;
    std::vector<EntryPointInfo> entry_points_;
    std::unordered_map<std::uint32_t, std::array<std::uint32_t, 3>> local_sizes_;
};

const TypeInfo* SpirvReflector::type(std::uint32_t id) const {
    const auto it = types_.find(id);
    return it != types_.end() ? &it->second : nullptr;
}

std::uint32_t SpirvReflector::pointeeType(std::uint32_t pointer_type) const {
    const TypeInfo* info = type(pointer_type);
    if (info == nullptr || info->kind_ != TypeInfo::Kind::Pointer) {
        return 0;
    }
    return info->element_type_;
}

std::uint32_t SpirvReflector::typeSize(std::uint32_t type_id, int depth) const {
    if (depth > 16) {
        return 0;
    }
    const TypeInfo* info = type(type_id);
    if (info == nullptr) {
        return 0;
    }
    const auto scalarSize = [](std::uint32_t width) {
        return std::max<std::uint32_t>(4, (width + 7U) / 8U);
    };
    switch (info->kind_) {
    case TypeInfo::Kind::Bool:
        return 4;
    case TypeInfo::Kind::Int:
    case TypeInfo::Kind::Float:
        return scalarSize(info->width_);
    case TypeInfo::Kind::Vector:
        return typeSize(info->component_type_, depth + 1) * info->count_;
    case TypeInfo::Kind::Matrix:
        return typeSize(info->component_type_, depth + 1) * info->count_;
    case TypeInfo::Kind::Array: {
        const auto length = constants_.find(info->length_id_);
        const std::uint32_t count =
            length != constants_.end() ? static_cast<std::uint32_t>(length->second) : 0;
        const auto stride = array_strides_.find(type_id);
        if (stride != array_strides_.end()) {
            return stride->second * count;
        }
        return typeSize(info->element_type_, depth + 1) * count;
    }
    case TypeInfo::Kind::RuntimeArray:
        return 0;
    case TypeInfo::Kind::Struct: {
        std::uint32_t end = 0;
        for (std::uint32_t i = 0; i < info->member_types_.size(); ++i) {
            const auto offset = member_offsets_.find(memberKey(type_id, i));
            const std::uint32_t member_size = typeSize(info->member_types_[i], depth + 1);
            const std::uint32_t member_offset =
                offset != member_offsets_.end() ? offset->second : end;
            end = std::max(end, member_offset + member_size);
        }
        return end;
    }
    case TypeInfo::Kind::Pointer:
        return 8;
    default:
        return 0;
    }
}

ShaderReflection SpirvReflector::reflect(std::span<const std::byte> spirv,
                                         std::optional<ShaderStage> requested_stage) {
    if (spirv.size() < 20 || spirv.size() % 4 != 0) {
        throw std::runtime_error("SPIR-V 数据长度非法");
    }
    const auto* words = reinterpret_cast<const std::uint32_t*>(spirv.data());
    const std::size_t word_count = spirv.size() / 4;
    if (words[0] != kSpirvMagic) {
        throw std::runtime_error("SPIR-V magic 错误");
    }

    for (std::size_t index = 5; index < word_count;) {
        const std::uint32_t instruction = words[index];
        const std::uint16_t opcode = static_cast<std::uint16_t>(instruction & 0xFFFFU);
        const std::uint16_t word_length = static_cast<std::uint16_t>(instruction >> 16U);
        if (word_length == 0 || index + word_length > word_count) {
            throw std::runtime_error("SPIR-V 指令长度越界");
        }
        const std::uint32_t* args = &words[index + 1];
        const std::size_t argc = word_length - 1;

        switch (opcode) {
        case kOpName:
            if (argc >= 2) {
                names_[args[0]] = readLiteral(args + 1, argc - 1);
            }
            break;
        case kOpMemberName:
            if (argc >= 3) {
                member_names_[memberKey(args[0], args[1])] =
                    readLiteral(args + 2, argc - 2);
            }
            break;
        case kOpEntryPoint:
            if (argc >= 3) {
                const auto stage = stageFromExecutionModel(args[0]);
                if (stage.has_value()) {
                    EntryPointInfo entry;
                    entry.stage_ = *stage;
                    entry.id_ = args[1];
                    entry.name_ = readLiteral(args + 2, argc - 2);
                    entry_points_.push_back(std::move(entry));
                }
            }
            break;
        case kOpExecutionMode:
            if (argc >= 5 && args[1] == kExecutionModeLocalSize) {
                local_sizes_[args[0]] = {args[2], args[3], args[4]};
            }
            break;
        case kOpTypeVoid: {
            TypeInfo info;
            info.kind_ = TypeInfo::Kind::Void;
            types_[args[0]] = info;
            break;
        }
        case kOpTypeBool: {
            TypeInfo info;
            info.kind_ = TypeInfo::Kind::Bool;
            types_[args[0]] = info;
            break;
        }
        case kOpTypeInt:
            if (argc >= 3) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Int;
                info.width_ = args[1];
                info.signed_ = args[2] != 0;
                types_[args[0]] = info;
            }
            break;
        case kOpTypeFloat:
            if (argc >= 2) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Float;
                info.width_ = args[1];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeVector:
            if (argc >= 3) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Vector;
                info.component_type_ = args[1];
                info.count_ = args[2];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeMatrix:
            if (argc >= 3) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Matrix;
                info.component_type_ = args[1];
                info.count_ = args[2];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeImage:
            // 操作数：result、采样类型、维度、深度、数组、多重采样、sampled、格式
            if (argc >= 8) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Image;
                info.component_type_ = args[1];
                info.sampled_ = args[6];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeSampler: {
            TypeInfo info;
            info.kind_ = TypeInfo::Kind::Sampler;
            types_[args[0]] = info;
            break;
        }
        case kOpTypeSampledImage:
            if (argc >= 2) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::SampledImage;
                info.component_type_ = args[1];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeArray:
            if (argc >= 3) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Array;
                info.element_type_ = args[1];
                info.length_id_ = args[2];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeRuntimeArray:
            if (argc >= 2) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::RuntimeArray;
                info.element_type_ = args[1];
                types_[args[0]] = info;
            }
            break;
        case kOpTypeStruct:
            if (argc >= 1) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Struct;
                info.member_types_.assign(args + 1, args + argc);
                types_[args[0]] = info;
            }
            break;
        case kOpTypePointer:
            if (argc >= 3) {
                TypeInfo info;
                info.kind_ = TypeInfo::Kind::Pointer;
                info.storage_class_ = args[1];
                info.element_type_ = args[2];
                types_[args[0]] = info;
            }
            break;
        case kOpConstant:
        case kOpSpecConstant:
            if (argc >= 3) {
                constants_[args[1]] = args[2];
            }
            break;
        case kOpVariable:
            if (argc >= 3) {
                variables_[args[1]] = {args[0], args[2]};
            }
            break;
        case kOpDecorate:
            if (argc >= 2) {
                const std::uint32_t target = args[0];
                switch (args[1]) {
                case kDecorationDescriptorSet:
                    if (argc >= 3) {
                        descriptor_sets_[target] = args[2];
                    }
                    break;
                case kDecorationBinding:
                    if (argc >= 3) {
                        bindings_[target] = args[2];
                    }
                    break;
                case kDecorationLocation:
                    if (argc >= 3) {
                        locations_[target] = args[2];
                    }
                    break;
                case kDecorationBuiltIn:
                    builtins_.insert(target);
                    break;
                case kDecorationBlock:
                    block_types_.insert(target);
                    break;
                case kDecorationBufferBlock:
                    buffer_block_types_.insert(target);
                    break;
                case kDecorationArrayStride:
                    if (argc >= 3) {
                        array_strides_[target] = args[2];
                    }
                    break;
                default:
                    break;
                }
            }
            break;
        case kOpMemberDecorate:
            if (argc >= 4 && args[2] == kDecorationOffset) {
                member_offsets_[memberKey(args[0], args[1])] = args[3];
            }
            break;
        default:
            break;
        }
        index += word_length;
    }

    if (entry_points_.empty()) {
        throw std::runtime_error("SPIR-V 中没有支持的入口点");
    }
    const EntryPointInfo* selected = nullptr;
    if (requested_stage.has_value()) {
        for (const EntryPointInfo& entry : entry_points_) {
            if (entry.stage_ == *requested_stage) {
                selected = &entry;
                break;
            }
        }
        if (selected == nullptr) {
            throw std::runtime_error("SPIR-V 入口点阶段与请求不符");
        }
    } else {
        selected = &entry_points_.front();
    }

    ShaderReflection reflection;
    reflection.stage_ = selected->stage_;
    reflection.entry_point_ = selected->name_;
    const auto local = local_sizes_.find(selected->id_);
    if (local != local_sizes_.end()) {
        reflection.local_size_ = local->second;
    }
    buildDescriptors(reflection);
    buildPushConstants(reflection);
    if (reflection.stage_ == ShaderStage::Vertex) {
        buildVertexInputs(reflection);
    }
    return reflection;
}

void SpirvReflector::buildDescriptors(ShaderReflection& reflection) const {
    for (const auto& [id, variable] : variables_) {
        const std::uint32_t storage = variable.storage_class_;
        if (storage != kStorageClassUniformConstant && storage != kStorageClassUniform &&
            storage != kStorageClassStorageBuffer) {
            continue;
        }
        const auto set_it = descriptor_sets_.find(id);
        const auto binding_it = bindings_.find(id);
        if (set_it == descriptor_sets_.end() || binding_it == bindings_.end()) {
            continue;
        }

        std::uint32_t type_id = pointeeType(variable.pointer_type_);
        std::uint32_t array_size = 1;
        for (int depth = 0; depth < 8; ++depth) {
            const TypeInfo* info = type(type_id);
            if (info == nullptr) {
                break;
            }
            if (info->kind_ == TypeInfo::Kind::Array) {
                const auto length = constants_.find(info->length_id_);
                const std::uint32_t count =
                    length != constants_.end() ? static_cast<std::uint32_t>(length->second) : 0;
                if (array_size != 0) {
                    array_size *= count;
                }
                type_id = info->element_type_;
                continue;
            }
            if (info->kind_ == TypeInfo::Kind::RuntimeArray) {
                array_size = 0;
                type_id = info->element_type_;
                continue;
            }
            break;
        }

        DescriptorBinding descriptor;
        descriptor.set_ = set_it->second;
        descriptor.binding_ = binding_it->second;
        descriptor.array_size_ = array_size;
        const TypeInfo* info = type(type_id);
        if (info == nullptr) {
            descriptor.type_ = DescriptorType::Unknown;
        } else {
            switch (info->kind_) {
            case TypeInfo::Kind::SampledImage:
                descriptor.type_ = DescriptorType::CombinedImageSampler;
                break;
            case TypeInfo::Kind::Image:
                descriptor.type_ = info->sampled_ == 2 ? DescriptorType::StorageImage
                                                      : DescriptorType::SampledImage;
                break;
            case TypeInfo::Kind::Sampler:
                descriptor.type_ = DescriptorType::Sampler;
                break;
            case TypeInfo::Kind::Struct:
                if (storage == kStorageClassStorageBuffer ||
                    buffer_block_types_.count(type_id) != 0) {
                    descriptor.type_ = DescriptorType::StorageBuffer;
                } else if (storage == kStorageClassUniform) {
                    descriptor.type_ = DescriptorType::UniformBuffer;
                }
                break;
            default:
                descriptor.type_ = DescriptorType::Unknown;
                break;
            }
        }
        const auto name = names_.find(id);
        descriptor.name_ = name != names_.end() ? name->second : std::string{};
        reflection.descriptors_.push_back(std::move(descriptor));
    }
    std::sort(reflection.descriptors_.begin(), reflection.descriptors_.end(),
              [](const DescriptorBinding& a, const DescriptorBinding& b) {
                  return a.set_ != b.set_ ? a.set_ < b.set_ : a.binding_ < b.binding_;
              });
}

void SpirvReflector::buildPushConstants(ShaderReflection& reflection) const {
    for (const auto& [id, variable] : variables_) {
        if (variable.storage_class_ != kStorageClassPushConstant) {
            continue;
        }
        const std::uint32_t struct_id = pointeeType(variable.pointer_type_);
        const TypeInfo* info = type(struct_id);
        if (info == nullptr || info->kind_ != TypeInfo::Kind::Struct) {
            continue;
        }
        std::uint32_t end = 0;
        for (std::uint32_t member = 0; member < info->member_types_.size(); ++member) {
            const auto offset = member_offsets_.find(memberKey(struct_id, member));
            const std::uint32_t member_offset =
                offset != member_offsets_.end() ? offset->second : end;
            const std::uint32_t member_size = typeSize(info->member_types_[member]);
            PushConstantMember result;
            result.offset_ = member_offset;
            result.size_ = member_size;
            const auto name = member_names_.find(memberKey(struct_id, member));
            if (name != member_names_.end()) {
                result.name_ = name->second;
            }
            reflection.push_constant_members_.push_back(std::move(result));
            end = std::max(end, member_offset + member_size);
        }
        reflection.push_constant_size_ = std::max(reflection.push_constant_size_, (end + 3U) & ~3U);
    }
}

void SpirvReflector::buildVertexInputs(ShaderReflection& reflection) const {
    for (const auto& [id, variable] : variables_) {
        if (variable.storage_class_ != kStorageClassInput || builtins_.count(id) != 0) {
            continue;
        }
        const auto location = locations_.find(id);
        if (location == locations_.end()) {
            continue;
        }
        const TypeInfo* info = type(pointeeType(variable.pointer_type_));
        if (info == nullptr) {
            continue;
        }
        VertexInput input;
        input.location_ = location->second;
        input.component_count_ = 1;
        input.integer_ = info->kind_ == TypeInfo::Kind::Int;
        if (info->kind_ == TypeInfo::Kind::Vector) {
            input.component_count_ = info->count_;
            const TypeInfo* component = type(info->component_type_);
            if (component != nullptr && component->kind_ == TypeInfo::Kind::Float) {
                input.component_width_ = component->width_;
            } else if (component != nullptr && component->kind_ == TypeInfo::Kind::Int) {
                input.component_width_ = component->width_;
                input.integer_ = true;
            }
        } else if (info->kind_ == TypeInfo::Kind::Float ||
                   info->kind_ == TypeInfo::Kind::Int) {
            input.component_width_ = info->width_;
            input.integer_ = info->kind_ == TypeInfo::Kind::Int;
        } else if (info->kind_ == TypeInfo::Kind::Matrix) {
            // 矩阵占多个连续 location，反射层只记录列数与宽度
            input.component_count_ = info->count_;
        }
        const auto name = names_.find(id);
        if (name != names_.end()) {
            input.name_ = name->second;
        }
        reflection.vertex_inputs_.push_back(std::move(input));
    }
    std::sort(reflection.vertex_inputs_.begin(), reflection.vertex_inputs_.end(),
              [](const VertexInput& a, const VertexInput& b) {
                  return a.location_ < b.location_;
              });
}

// ---------- 文件与进程工具 ----------

std::vector<std::byte> readFileBytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error("无法打开着色器文件：" + path.string());
    }
    const std::streamsize size = file.tellg();
    if (size < 0) {
        throw std::runtime_error("读取着色器文件失败：" + path.string());
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (size > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), size)) {
        throw std::runtime_error("读取着色器文件失败：" + path.string());
    }
    return bytes;
}

void writeFileBytes(const std::filesystem::path& path, std::span<const std::byte> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        throw std::runtime_error("无法写入文件：" + path.string());
    }
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
    if (!file) {
        throw std::runtime_error("写入文件失败：" + path.string());
    }
}

std::uint64_t fnv1a(std::span<const std::byte> bytes, std::uint64_t seed = 1469598103934665603ULL) {
    std::uint64_t hash = seed;
    for (const std::byte byte : bytes) {
        hash ^= static_cast<std::uint8_t>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::uint64_t fnv1a(std::string_view text, std::uint64_t seed = 1469598103934665603ULL) {
    return fnv1a(std::span(reinterpret_cast<const std::byte*>(text.data()), text.size()), seed);
}

std::string hex64(std::uint64_t value) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

std::string lowercase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

std::optional<ShaderStage> stageFromExtension(const std::string& extension) {
    if (extension == ".vert") {
        return ShaderStage::Vertex;
    }
    if (extension == ".frag") {
        return ShaderStage::Fragment;
    }
    if (extension == ".comp") {
        return ShaderStage::Compute;
    }
    return std::nullopt;
}

std::string stageExtension(ShaderStage stage) {
    switch (stage) {
    case ShaderStage::Vertex:
        return "vert";
    case ShaderStage::Fragment:
        return "frag";
    case ShaderStage::Compute:
        return "comp";
    }
    return "vert";
}

std::filesystem::path resolveExecutable(const std::string& name) {
    const std::filesystem::path direct(name);
    if (direct.has_parent_path()) {
        if (std::filesystem::exists(direct)) {
            return std::filesystem::absolute(direct);
        }
        throw std::runtime_error("找不到可执行文件：" + name);
    }
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        throw std::runtime_error("PATH 为空，无法查找 glslc");
    }
    std::string_view paths(path_env);
    std::size_t start = 0;
    while (start <= paths.size()) {
        const std::size_t colon = paths.find(':', start);
        const std::string_view entry =
            paths.substr(start, colon == std::string_view::npos ? std::string_view::npos
                                                                : colon - start);
        if (!entry.empty()) {
            const std::filesystem::path candidate =
                std::filesystem::path(entry) / name;
            if (std::filesystem::exists(candidate) && ::access(candidate.c_str(), X_OK) == 0) {
                return std::filesystem::absolute(candidate);
            }
        }
        if (colon == std::string_view::npos) {
            break;
        }
        start = colon + 1;
    }
    throw std::runtime_error("找不到 glslc，请安装 shaderc 或设置 ShaderLibraryOptions::glslc_path_");
}

std::filesystem::path defaultCacheDir() {
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg != nullptr && *xdg != '\0') {
        return std::filesystem::path(xdg) / "overwrite-engine" / "shaders";
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".cache" / "overwrite-engine" / "shaders";
    }
    return std::filesystem::temp_directory_path() / "overwrite-engine" / "shaders";
}

class TempDirectory {
public:
    TempDirectory() {
        const auto base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 64; ++attempt) {
            const auto candidate = base / ("ow-shader-" + std::to_string(::getpid()) + "-" +
                                           std::to_string(attempt));
            std::error_code ec;
            if (std::filesystem::create_directories(candidate, ec) && !ec) {
                path_ = candidate;
                return;
            }
        }
        throw std::runtime_error("无法创建着色器编译临时目录");
    }
    ~TempDirectory() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

// 运行 glslc；stdout/stderr 重定向到日志文件，失败时把日志带进异常
bool runProcess(const std::vector<std::string>& arguments,
                const std::filesystem::path& log_path, std::string& log) {
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (const std::string& argument : arguments) {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 1, log_path.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_addopen(&actions, 2, log_path.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0600);

    pid_t child = -1;
    const int spawn_result = posix_spawn(&child, arguments.front().c_str(), &actions, nullptr,
                                         argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawn_result != 0) {
        log = std::strerror(spawn_result);
        return false;
    }
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            log = std::strerror(errno);
            return false;
        }
    }
    try {
        const std::vector<std::byte> bytes = readFileBytes(log_path);
        if (!bytes.empty()) {
            log.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
    } catch (...) {
        log.clear();
    }
    if (log.size() > 8192) {
        log.resize(8192);
        log += "\n...(输出已截断)";
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace

// ---------- ShaderReflection ----------

const DescriptorBinding* ShaderReflection::findDescriptor(std::uint32_t set,
                                                          std::uint32_t binding) const noexcept {
    for (const DescriptorBinding& descriptor : descriptors_) {
        if (descriptor.set_ == set && descriptor.binding_ == binding) {
            return &descriptor;
        }
    }
    return nullptr;
}

bool ShaderReflection::usesDescriptorSet(std::uint32_t set) const noexcept {
    return std::any_of(descriptors_.begin(), descriptors_.end(),
                       [set](const DescriptorBinding& descriptor) {
                           return descriptor.set_ == set;
                       });
}

// ---------- ShaderModule ----------

ShaderModule::ShaderModule(ShaderStage stage, std::string source_path,
                           std::uint64_t source_hash, std::vector<std::byte> spirv,
                           ShaderReflection reflection)
    : stage_(stage), source_path_(std::move(source_path)), source_hash_(source_hash),
      spirv_(std::move(spirv)), reflection_(std::move(reflection)) {
    if (reflection_.stage_ != stage_) {
        throw std::runtime_error("ShaderModule 阶段与反射结果不一致");
    }
}

// ---------- ShaderLibrary::Impl ----------

class ShaderLibrary::Impl {
public:
    explicit Impl(ShaderLibraryOptions options) : options_(std::move(options)) {
        if (options_.cache_dir_.empty()) {
            options_.cache_dir_ = defaultCacheDir();
        }
        if (options_.enable_disk_cache_) {
            std::error_code ec;
            std::filesystem::create_directories(options_.cache_dir_, ec);
            if (ec) {
                OW_LOG_WARN("着色器磁盘缓存不可用（{}），仅使用内存缓存",
                            options_.cache_dir_.string());
                options_.enable_disk_cache_ = false;
            }
        }
        flags_key_ = buildFlagsKey();
    }

    std::shared_ptr<const ShaderModule> load(const std::filesystem::path& path,
                                             std::optional<ShaderStage> stage) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!std::filesystem::exists(path)) {
            throw std::runtime_error("着色器文件不存在：" + path.string());
        }
        const std::string extension = lowercase(path.extension().string());
        if (extension == ".spv") {
            return loadSpirvFile(path, stage);
        }
        const auto inferred = stageFromExtension(extension);
        if (stage.has_value() && inferred.has_value() && *inferred != *stage) {
            throw std::runtime_error("着色器扩展名与指定阶段不一致：" + path.string());
        }
        const std::optional<ShaderStage> actual_stage =
            stage.has_value() ? stage : inferred;
        if (!actual_stage.has_value()) {
            throw std::runtime_error("无法从扩展名推断着色器阶段，请显式传入 stage：" +
                                     path.string());
        }
        const std::vector<std::byte> bytes = readFileBytes(path);
        return compileSource(*actual_stage, bytes, path.string(), path);
    }

    std::shared_ptr<const ShaderModule> loadFromSource(ShaderStage stage, std::string_view source,
                                                       std::string_view name) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::byte> bytes(source.size());
        if (!source.empty()) {
            std::memcpy(bytes.data(), source.data(), source.size());
        }
        return compileSource(stage, bytes, std::string(name), std::nullopt);
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        modules_.clear();
        latest_keys_.clear();
        stats_.modules_ = 0;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return modules_.size();
    }

    [[nodiscard]] ShaderLibraryStats stats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        ShaderLibraryStats result = stats_;
        result.modules_ = modules_.size();
        return result;
    }

private:
    std::string buildFlagsKey() const {
        std::string key;
        for (const auto& include : options_.include_dirs_) {
            key += "I";
            key += include.string();
            key += "\n";
        }
        for (const std::string& define : options_.defines_) {
            key += "D";
            key += define;
            key += "\n";
        }
        for (const std::string& flag : options_.compiler_flags_) {
            key += "F";
            key += flag;
            key += "\n";
        }
        return key;
    }

    std::filesystem::path ensureGlslc() {
        if (!glslc_path_.empty()) {
            return glslc_path_;
        }
        glslc_path_ = resolveExecutable(options_.glslc_path_);
        std::error_code ec;
        glslc_identity_ = glslc_path_.string();
        const auto size = std::filesystem::file_size(glslc_path_, ec);
        if (!ec) {
            glslc_identity_ += ":" + std::to_string(size);
        }
        const auto modified = std::filesystem::last_write_time(glslc_path_, ec);
        if (!ec) {
            glslc_identity_ += ":" + std::to_string(modified.time_since_epoch().count());
        }
        return glslc_path_;
    }

    std::shared_ptr<const ShaderModule> loadSpirvFile(const std::filesystem::path& path,
                                                      std::optional<ShaderStage> stage) {
        const std::vector<std::byte> bytes = readFileBytes(path);
        const std::uint64_t hash = fnv1a(bytes);
        const std::string key = "spv:" + hex64(hash) + ":" +
                                std::to_string(static_cast<int>(stage.value_or(
                                    static_cast<ShaderStage>(255))));
        if (const auto cached = modules_.find(key); cached != modules_.end()) {
            ++stats_.memory_hits_;
            return cached->second;
        }
        SpirvReflector reflector;
        ShaderReflection reflection = reflector.reflect(bytes, stage);
        auto module = std::make_shared<ShaderModule>(
            reflection.stage_, path.string(), hash, bytes, std::move(reflection));
        insertModule(key, path.string() + ":spv", module);
        return module;
    }

    std::shared_ptr<const ShaderModule> compileSource(
        ShaderStage stage, const std::vector<std::byte>& source, const std::string& name,
        const std::optional<std::filesystem::path>& file_path) {
        const std::uint64_t hash = fnv1a(source);
        const std::string key = "glsl:" + hex64(hash) + ":" +
                                std::to_string(static_cast<int>(stage)) + ":" +
                                hex64(fnv1a(flags_key_));
        if (const auto cached = modules_.find(key); cached != modules_.end()) {
            ++stats_.memory_hits_;
            return cached->second;
        }

        const std::filesystem::path glslc = ensureGlslc();
        std::string disk_key;
        std::filesystem::path disk_path;
        if (options_.enable_disk_cache_) {
            disk_key = hex64(fnv1a(key + "|" + glslc_identity_));
            disk_path = options_.cache_dir_ / (disk_key + ".spv");
            if (!options_.force_recompile_) {
                if (std::filesystem::exists(disk_path)) {
                    try {
                        std::vector<std::byte> cached = readFileBytes(disk_path);
                        SpirvReflector reflector;
                        ShaderReflection reflection = reflector.reflect(cached, stage);
                        auto module = std::make_shared<ShaderModule>(
                            reflection.stage_, name, hash, std::move(cached),
                            std::move(reflection));
                        insertModule(key, sourceKey(name, file_path, stage), module);
                        ++stats_.disk_hits_;
                        return module;
                    } catch (const std::exception& error) {
                        OW_LOG_WARN("着色器磁盘缓存损坏，重新编译：{}（{}）",
                                    disk_path.string(), error.what());
                    }
                }
            }
        }

        TempDirectory temp;
        const std::filesystem::path source_path =
            temp.path() / ("source." + stageExtension(stage));
        const std::filesystem::path output_path = temp.path() / "shader.spv";
        const std::filesystem::path log_path = temp.path() / "glslc.log";
        {
            std::ofstream source_file(source_path, std::ios::binary | std::ios::trunc);
            if (!source_file) {
                throw std::runtime_error("无法写入着色器临时文件：" + source_path.string());
            }
            if (!source.empty()) {
                source_file.write(reinterpret_cast<const char*>(source.data()),
                                  static_cast<std::streamsize>(source.size()));
            }
            if (!source_file) {
                throw std::runtime_error("写入着色器临时文件失败：" + source_path.string());
            }
        }

        std::vector<std::string> arguments;
        arguments.push_back(glslc.string());
        arguments.push_back("-fshader-stage=" + stageExtension(stage));
        for (const auto& include : options_.include_dirs_) {
            arguments.push_back("-I" + include.string());
        }
        for (const std::string& define : options_.defines_) {
            arguments.push_back("-D" + define);
        }
        for (const std::string& flag : options_.compiler_flags_) {
            arguments.push_back(flag);
        }
        arguments.push_back(source_path.string());
        arguments.push_back("-o");
        arguments.push_back(output_path.string());

        std::string log;
        if (!runProcess(arguments, log_path, log)) {
            throw std::runtime_error("着色器编译失败：" + name + "\n" + log);
        }
        const std::vector<std::byte> spirv = readFileBytes(output_path);
        SpirvReflector reflector;
        ShaderReflection reflection = reflector.reflect(spirv, stage);
        auto module = std::make_shared<ShaderModule>(
            reflection.stage_, name, hash, spirv, std::move(reflection));
        ++stats_.compilations_;

        if (options_.enable_disk_cache_ && !disk_path.empty()) {
            const std::filesystem::path temporary =
                disk_path.string() + ".tmp." + std::to_string(::getpid());
            try {
                writeFileBytes(temporary, spirv);
                std::error_code ec;
                std::filesystem::rename(temporary, disk_path, ec);
                if (ec) {
                    std::filesystem::remove(temporary, ec);
                }
            } catch (const std::exception& error) {
                OW_LOG_WARN("着色器磁盘缓存写入失败：{}", error.what());
            }
        }

        insertModule(key, sourceKey(name, file_path, stage), module);
        return module;
    }

    static std::string sourceKey(const std::string& name,
                                 const std::optional<std::filesystem::path>& file_path,
                                 ShaderStage stage) {
        const std::string base = file_path.has_value()
                                     ? std::filesystem::absolute(*file_path).string()
                                     : name;
        return base + ":" + std::to_string(static_cast<int>(stage));
    }

    void insertModule(const std::string& key, const std::string& source_key,
                      const std::shared_ptr<const ShaderModule>& module) {
        const auto previous = latest_keys_.find(source_key);
        if (previous != latest_keys_.end() && previous->second != key) {
            modules_.erase(previous->second);
        }
        modules_[key] = module;
        latest_keys_[source_key] = key;
        stats_.modules_ = modules_.size();
    }

    ShaderLibraryOptions options_;
    std::string flags_key_;
    std::filesystem::path glslc_path_;
    std::string glslc_identity_;
    std::unordered_map<std::string, std::shared_ptr<const ShaderModule>> modules_;
    std::unordered_map<std::string, std::string> latest_keys_;
    mutable std::mutex mutex_;
    ShaderLibraryStats stats_;
};

// ---------- ShaderLibrary ----------

ShaderLibrary::ShaderLibrary(ShaderLibraryOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

ShaderLibrary::~ShaderLibrary() = default;

std::shared_ptr<const ShaderModule> ShaderLibrary::load(const std::filesystem::path& path,
                                                         std::optional<ShaderStage> stage) {
    return impl_->load(path, stage);
}

std::shared_ptr<const ShaderModule> ShaderLibrary::loadFromSource(ShaderStage stage,
                                                                  std::string_view source,
                                                                  std::string_view name) {
    return impl_->loadFromSource(stage, source, name);
}

void ShaderLibrary::clear() {
    impl_->clear();
}

std::size_t ShaderLibrary::size() const {
    return impl_->size();
}

ShaderLibraryStats ShaderLibrary::stats() const {
    return impl_->stats();
}

// ---------- 辅助函数 ----------

std::uint32_t combinedPushConstantSize(const ShaderModule& vertex,
                                       const ShaderModule& fragment) {
    return std::max(vertex.reflection().push_constant_size_,
                    fragment.reflection().push_constant_size_);
}

const char* shaderStageName(ShaderStage stage) noexcept {
    switch (stage) {
    case ShaderStage::Vertex:
        return "vertex";
    case ShaderStage::Fragment:
        return "fragment";
    case ShaderStage::Compute:
        return "compute";
    }
    return "unknown";
}

const char* descriptorTypeName(DescriptorType type) noexcept {
    switch (type) {
    case DescriptorType::UniformBuffer:
        return "uniform-buffer";
    case DescriptorType::StorageBuffer:
        return "storage-buffer";
    case DescriptorType::CombinedImageSampler:
        return "combined-image-sampler";
    case DescriptorType::SampledImage:
        return "sampled-image";
    case DescriptorType::StorageImage:
        return "storage-image";
    case DescriptorType::Sampler:
        return "sampler";
    case DescriptorType::Unknown:
        return "unknown";
    }
    return "unknown";
}

} // namespace ow::gfx
