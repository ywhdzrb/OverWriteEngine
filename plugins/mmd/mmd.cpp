// MMD 资产导入实现：PMX 二进制解析、VMD 动作解析与引擎数据转换。
// 格式参考：PMX 2.0/2.1（PMXEditor 规范）、VMD 2.0（MMD 动作格式）。

#include "mmd.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_map>

#if __has_include(<iconv.h>)
#include <iconv.h>
#define OW_MMD_HAS_ICONV 1
#endif

#include "ow/log.hpp"

namespace ow::mmd {

namespace {

// 二进制读取器：所有读取都做边界检查，越界统一抛 runtime_error
class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {}

    [[nodiscard]] std::size_t remaining() const noexcept {
        return bytes_.size() - offset_;
    }

    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }

    void require(std::size_t count) const {
        if (count > remaining()) {
            throw std::runtime_error("MMD 数据越界：偏移 " + std::to_string(offset_) +
                                     " 需要 " + std::to_string(count) + " 字节，剩余 " +
                                     std::to_string(remaining()));
        }
    }

    [[nodiscard]] std::span<const std::byte> bytes(std::size_t count) {
        require(count);
        const std::span<const std::byte> result = bytes_.subspan(offset_, count);
        offset_ += count;
        return result;
    }

    [[nodiscard]] std::uint8_t u8() { return static_cast<std::uint8_t>(bytes(1)[0]); }

    [[nodiscard]] std::uint16_t u16() {
        const std::span<const std::byte> raw = bytes(2);
        std::uint16_t value = 0;
        std::memcpy(&value, raw.data(), 2);
        return value;
    }

    [[nodiscard]] std::int16_t i16() { return static_cast<std::int16_t>(u16()); }

    [[nodiscard]] std::uint32_t u32() {
        const std::span<const std::byte> raw = bytes(4);
        std::uint32_t value = 0;
        std::memcpy(&value, raw.data(), 4);
        return value;
    }

    [[nodiscard]] std::int32_t i32() { return static_cast<std::int32_t>(u32()); }

    [[nodiscard]] float f32() {
        const std::span<const std::byte> raw = bytes(4);
        float value = 0.0f;
        std::memcpy(&value, raw.data(), 4);
        return value;
    }

    [[nodiscard]] glm::vec2 vec2() { return {f32(), f32()}; }
    [[nodiscard]] glm::vec3 vec3() { return {f32(), f32(), f32()}; }
    [[nodiscard]] glm::vec4 vec4() { return {f32(), f32(), f32(), f32()}; }

private:
    std::span<const std::byte> bytes_;
    std::size_t offset_ = 0;
};

// PMX 顶点索引为无符号，其余索引为有符号（-1 表示无）
std::uint32_t readVertexIndex(Reader& reader, std::uint8_t size) {
    switch (size) {
    case 1:
        return reader.u8();
    case 2:
        return reader.u16();
    case 4:
        return reader.u32();
    default:
        throw std::runtime_error("PMX 顶点索引宽度非法：" + std::to_string(size));
    }
}

std::int32_t readIndex(Reader& reader, std::uint8_t size) {
    switch (size) {
    case 1:
        return static_cast<std::int8_t>(reader.u8());
    case 2:
        return reader.i16();
    case 4:
        return reader.i32();
    default:
        throw std::runtime_error("PMX 索引宽度非法：" + std::to_string(size));
    }
}

// UTF-16LE → UTF-8（PMX 2.0 文本编码）；无效代理对替换为 U+FFFD
std::string utf16LeToUtf8(std::span<const std::byte> raw) {
    std::string out;
    out.reserve(raw.size());
    const auto read_unit = [&](std::size_t index) {
        std::uint16_t unit = 0;
        std::memcpy(&unit, raw.data() + index * 2, 2);
        return unit;
    };
    const auto append_codepoint = [&out](std::uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    };
    const std::size_t units = raw.size() / 2;
    for (std::size_t i = 0; i < units; ++i) {
        std::uint32_t cp = read_unit(i);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units) {
            const std::uint32_t low = read_unit(i + 1);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            } else {
                cp = 0xFFFD;
            }
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        append_codepoint(cp);
    }
    return out;
}

// Shift-JIS → UTF-8（VMD 用）；无 iconv 时原样返回可打印 ASCII 部分
std::string shiftJisToUtf8(std::span<const std::byte> raw) {
    std::size_t length = 0;
    while (length < raw.size() && raw[length] != std::byte{0}) {
        ++length;
    }
#if defined(OW_MMD_HAS_ICONV)
    iconv_t handle = iconv_open("UTF-8", "SHIFT-JIS");
    if (handle != reinterpret_cast<iconv_t>(-1)) {
        std::string out(length * 3 + 4, '\0');
        char* input = const_cast<char*>(reinterpret_cast<const char*>(raw.data()));
        std::size_t input_left = length;
        char* output = out.data();
        std::size_t output_left = out.size();
        // 截断的多字节序列用 //IGNORE 无法在 open 时指定，失败后按已转换部分返回
        iconv(handle, &input, &input_left, &output, &output_left);
        iconv_close(handle);
        out.resize(out.size() - output_left);
        // 去掉可能的替换失败尾字节（iconv 保留原样或部分输出）
        return out;
    }
#endif
    std::string fallback;
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char byte = static_cast<unsigned char>(raw[i]);
        fallback.push_back(byte < 0x80 ? static_cast<char>(byte) : '?');
    }
    return fallback;
}

std::string readPmxString(Reader& reader, std::uint8_t encoding) {
    const std::int32_t length = reader.i32();
    if (length < 0) {
        throw std::runtime_error("PMX 字符串长度为负");
    }
    const std::span<const std::byte> raw =
        reader.bytes(static_cast<std::size_t>(length));
    return encoding == 0 ? utf16LeToUtf8(raw)
                         : std::string(reinterpret_cast<const char*>(raw.data()), raw.size());
}

// VMD 名称字段：15 字节 Shift-JIS，NUL 填充
std::string readVmdName(Reader& reader) {
    return shiftJisToUtf8(reader.bytes(15));
}

// 读取整个文件（失败抛 runtime_error）
std::vector<std::byte> readFileBytes(std::string_view path) {
    std::ifstream file(std::string(path), std::ios::binary);
    if (!file) {
        throw std::runtime_error("无法打开 MMD 文件：" + std::string(path));
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> bytes(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        if (!file) {
            throw std::runtime_error("读取 MMD 文件失败：" + std::string(path));
        }
    }
    return bytes;
}

// MMD 左手系 → 引擎右手系：位置/法线 z 取反并缩放
glm::vec3 toEngineVector(const glm::vec3& value, float scale) {
    return {value.x * scale, value.y * scale, -value.z * scale};
}

// 四元数镜像：轴 (x,y,z) → (x,y,-z)，角度不变 → z 分量取反
glm::quat toEngineRotation(const glm::quat& value) {
    return {value.w, value.x, value.y, -value.z};
}

// 单骨骼一侧的形态键偏移轨道（用于 MorphClip 采样）
struct MorphTrack {
    std::vector<std::uint32_t> frames_;
    std::vector<float> weights_;
};

float sampleMorphTrack(const MorphTrack& track, std::uint32_t frame) {
    if (track.frames_.empty()) {
        return 0.0f;
    }
    if (frame <= track.frames_.front()) {
        return track.weights_.front();
    }
    if (frame >= track.frames_.back()) {
        return track.weights_.back();
    }
    const auto upper = std::upper_bound(track.frames_.begin(), track.frames_.end(), frame);
    const std::size_t index = static_cast<std::size_t>(upper - track.frames_.begin());
    const float span = static_cast<float>(track.frames_[index] - track.frames_[index - 1]);
    const float t = span > 0.0f
                        ? static_cast<float>(frame - track.frames_[index - 1]) / span
                        : 1.0f;
    return track.weights_[index - 1] + (track.weights_[index] - track.weights_[index - 1]) * t;
}

} // namespace

PmxModel parsePmx(std::span<const std::byte> bytes) {
    Reader reader(bytes);
    const std::span<const std::byte> magic = reader.bytes(4);
    if (std::memcmp(magic.data(), "PMX ", 4) != 0) {
        throw std::runtime_error("不是 PMX 文件（魔数不符）");
    }
    const float version = reader.f32();
    if (version < 1.99f || version > 2.2f) {
        throw std::runtime_error("不支持的 PMX 版本：" + std::to_string(version));
    }
    const std::uint8_t globals_count = reader.u8();
    if (globals_count < 8) {
        throw std::runtime_error("PMX 全局参数数量不足");
    }
    std::array<std::uint8_t, 8> globals{};
    for (std::uint8_t i = 0; i < globals_count; ++i) {
        const std::uint8_t value = reader.u8();
        if (i < globals.size()) {
            globals[i] = value;
        }
    }
    const std::uint8_t text_encoding = globals[0];
    const std::uint8_t additional_uv = globals[1];
    const std::uint8_t vertex_index_size = globals[2];
    const std::uint8_t texture_index_size = globals[3];
    const std::uint8_t material_index_size = globals[4];
    const std::uint8_t bone_index_size = globals[5];
    const std::uint8_t morph_index_size = globals[6];
    (void)material_index_size;
    (void)morph_index_size;

    PmxModel model;
    // 头部四个字符串：模型名（本地/英文）、注释（本地/英文）
    readPmxString(reader, text_encoding);
    readPmxString(reader, text_encoding);
    readPmxString(reader, text_encoding);
    readPmxString(reader, text_encoding);

    const std::int32_t vertex_count = reader.i32();
    if (vertex_count < 0) {
        throw std::runtime_error("PMX 顶点数量为负");
    }
    model.vertices_.reserve(static_cast<std::size_t>(vertex_count));
    for (std::int32_t i = 0; i < vertex_count; ++i) {
        PmxVertex vertex;
        vertex.position_ = reader.vec3();
        vertex.normal_ = reader.vec3();
        vertex.uv_ = reader.vec2();
        for (std::uint8_t uv = 0; uv < additional_uv; ++uv) {
            reader.vec4();  // 附加 UV 不导入
        }
        const std::uint8_t weight_type = reader.u8();
        switch (weight_type) {
        case 0: {  // BDEF1
            vertex.skin_.bones_[0] = readVertexIndex(reader, bone_index_size);
            break;
        }
        case 1: {  // BDEF2
            vertex.skin_.bones_[0] = readVertexIndex(reader, bone_index_size);
            vertex.skin_.bones_[1] = readVertexIndex(reader, bone_index_size);
            const float weight = reader.f32();
            vertex.skin_.weights_[0] = weight;
            vertex.skin_.weights_[1] = 1.0f - weight;
            break;
        }
        case 2:    // BDEF4
        case 4: {  // QDEF（与 BDEF4 同布局）
            for (int k = 0; k < 4; ++k) {
                vertex.skin_.bones_[k] = readVertexIndex(reader, bone_index_size);
            }
            for (int k = 0; k < 4; ++k) {
                vertex.skin_.weights_[k] = reader.f32();
            }
            break;
        }
        case 3: {  // SDEF：按 BDEF2 处理，球体参数跳过
            vertex.skin_.bones_[0] = readVertexIndex(reader, bone_index_size);
            vertex.skin_.bones_[1] = readVertexIndex(reader, bone_index_size);
            const float weight = reader.f32();
            vertex.skin_.weights_[0] = weight;
            vertex.skin_.weights_[1] = 1.0f - weight;
            reader.vec3();  // C
            reader.vec3();  // R0
            reader.vec3();  // R1
            break;
        }
        default:
            throw std::runtime_error("PMX 未知蒙皮权重类型：" +
                                     std::to_string(weight_type));
        }
        reader.f32();  // 边缘缩放，不导入
        // 权重归一化：全零权重在引擎里会塌到原点，改为单骨骼绑定
        const float weight_sum = vertex.skin_.weights_[0] + vertex.skin_.weights_[1] +
                                 vertex.skin_.weights_[2] + vertex.skin_.weights_[3];
        if (weight_sum <= 1e-6f) {
            vertex.skin_.weights_[0] = 1.0f;
            vertex.skin_.weights_[1] = 0.0f;
            vertex.skin_.weights_[2] = 0.0f;
            vertex.skin_.weights_[3] = 0.0f;
        }
        model.vertices_.push_back(vertex);
    }

    const std::int32_t index_count = reader.i32();
    if (index_count < 0 || index_count % 3 != 0) {
        throw std::runtime_error("PMX 索引数量非法：" + std::to_string(index_count));
    }
    model.indices_.reserve(static_cast<std::size_t>(index_count));
    for (std::int32_t i = 0; i < index_count; ++i) {
        const std::uint32_t index = readVertexIndex(reader, vertex_index_size);
        if (index >= model.vertices_.size()) {
            throw std::runtime_error("PMX 顶点索引越界：" + std::to_string(index));
        }
        model.indices_.push_back(index);
    }

    const std::int32_t texture_count = reader.i32();
    if (texture_count < 0) {
        throw std::runtime_error("PMX 纹理数量为负");
    }
    model.texture_paths_.reserve(static_cast<std::size_t>(texture_count));
    for (std::int32_t i = 0; i < texture_count; ++i) {
        model.texture_paths_.push_back(readPmxString(reader, text_encoding));
    }

    const std::int32_t material_count = reader.i32();
    if (material_count < 0) {
        throw std::runtime_error("PMX 材质数量为负");
    }
    model.materials_.reserve(static_cast<std::size_t>(material_count));
    for (std::int32_t i = 0; i < material_count; ++i) {
        PmxMaterial material;
        material.name_ = readPmxString(reader, text_encoding);
        readPmxString(reader, text_encoding);  // 英文名
        material.diffuse_ = reader.vec4();
        material.specular_ = reader.vec3();
        material.specular_strength_ = reader.f32();
        material.ambient_ = reader.vec3();
        const std::uint8_t draw_flags = reader.u8();
        material.double_sided_ = (draw_flags & 0x01U) != 0;
        material.edge_color_ = reader.vec4();
        material.edge_size_ = reader.f32();
        const std::int32_t texture_index = readIndex(reader, texture_index_size);
        material.texture_index_ =
            texture_index >= 0 ? static_cast<std::uint32_t>(texture_index) : 0xFFFFFFFFu;
        const std::int32_t sphere_index = readIndex(reader, texture_index_size);
        material.sphere_texture_index_ =
            sphere_index >= 0 ? static_cast<std::uint32_t>(sphere_index) : 0xFFFFFFFFu;
        material.sphere_mode_ = reader.u8();
        const std::uint8_t toon_reference = reader.u8();
        if (toon_reference == 0) {
            readIndex(reader, texture_index_size);  // 纹理 toon，不导入
        } else {
            reader.u8();  // 内置 toon 编号（1 字节，不是 float）
        }
        readPmxString(reader, text_encoding);  // 备注
        material.surface_count_ = reader.i32();
        if (material.surface_count_ < 0) {
            throw std::runtime_error("PMX 材质面数量为负");
        }
        model.materials_.push_back(std::move(material));
    }

    const std::int32_t bone_count = reader.i32();
    if (bone_count < 0) {
        throw std::runtime_error("PMX 骨骼数量为负");
    }
    model.bones_.reserve(static_cast<std::size_t>(bone_count));
    for (std::int32_t i = 0; i < bone_count; ++i) {
        PmxBone bone;
        bone.name_ = readPmxString(reader, text_encoding);
        readPmxString(reader, text_encoding);  // 英文名
        bone.position_ = reader.vec3();
        bone.parent_ = readIndex(reader, bone_index_size);
        reader.i32();                            // 变形层级
        const std::uint16_t flags = reader.u16();
        // flags bit0：尾端是骨骼索引；否则是尾端位置 vec3
        if ((flags & 0x0001U) != 0) {
            readIndex(reader, bone_index_size);
        } else {
            reader.vec3();
        }
        // 官方 PMX 位定义：0x0080 付与、0x0100 付与旋转、0x0200 付与移动
        // （各一组父索引 + 比例；mmd_tool 等导出器在 2.0 文件里也用 0x0100）、
        // 0x0400 固定轴、0x0800 局部轴（X/Z 各 vec3）、0x2000 外部父键。
        if ((flags & 0x0080U) != 0) {
            readIndex(reader, bone_index_size);
            reader.f32();
        }
        if ((flags & 0x0100U) != 0) {
            readIndex(reader, bone_index_size);
            reader.f32();
        }
        if ((flags & 0x0200U) != 0) {
            readIndex(reader, bone_index_size);
            reader.f32();
        }
        if ((flags & 0x0400U) != 0) {
            reader.vec3();                       // 固定轴
        }
        if ((flags & 0x0800U) != 0) {
            reader.vec3();                       // 局部 X 轴
            reader.vec3();                       // 局部 Z 轴
        }
        if ((flags & 0x2000U) != 0) {
            reader.i32();                        // 外部父键
        }
        if ((flags & 0x0020U) != 0) {            // IK 数据
            readIndex(reader, bone_index_size);  // 目标骨骼
            reader.i32();                        // 迭代次数
            reader.f32();                        // 角度限制
            const std::int32_t link_count = reader.i32();
            if (link_count < 0) {
                throw std::runtime_error("PMX IK 链数量为负");
            }
            for (std::int32_t link = 0; link < link_count; ++link) {
                readIndex(reader, bone_index_size);
                const std::uint8_t has_limit = reader.u8();
                if (has_limit != 0) {
                    reader.vec3();
                    reader.vec3();
                }
            }
        }
        model.bones_.push_back(std::move(bone));
    }

    const std::int32_t morph_count = reader.i32();
    if (morph_count < 0) {
        throw std::runtime_error("PMX 形态键数量为负");
    }
    for (std::int32_t i = 0; i < morph_count; ++i) {
        PmxVertexMorph morph;
        morph.name_ = readPmxString(reader, text_encoding);
        readPmxString(reader, text_encoding);  // 英文名
        reader.u8();                          // 面板
        const std::uint8_t type = reader.u8();
        const std::int32_t offset_count = reader.i32();
        if (offset_count < 0) {
            throw std::runtime_error("PMX 形态键偏移数量为负");
        }
        // 只导入顶点形态键；其余类型按规范长度跳过
        switch (type) {
        case 1: {  // 顶点
            morph.offsets_.reserve(static_cast<std::size_t>(offset_count));
            for (std::int32_t offset = 0; offset < offset_count; ++offset) {
                const std::uint32_t vertex = readVertexIndex(reader, vertex_index_size);
                if (vertex >= model.vertices_.size()) {
                    throw std::runtime_error("PMX 形态键顶点索引越界");
                }
                morph.offsets_.emplace_back(vertex, reader.vec3());
            }
            model.vertex_morphs_.push_back(std::move(morph));
            break;
        }
        case 0:  // 组
        case 9:  // 翻转
            reader.bytes(static_cast<std::size_t>(offset_count) *
                         (morph_index_size + 4U));
            break;
        case 2:  // 骨骼
            reader.bytes(static_cast<std::size_t>(offset_count) *
                         (bone_index_size + 12U + 16U));
            break;
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:  // UV
            reader.bytes(static_cast<std::size_t>(offset_count) *
                         (vertex_index_size + 16U));
            break;
        case 8:  // 材质
            reader.bytes(static_cast<std::size_t>(offset_count) *
                         (material_index_size + 1U + 16U + 12U + 4U + 12U + 16U + 4U +
                          16U + 16U + 16U));
            break;
        case 10:  // 冲击
            reader.bytes(static_cast<std::size_t>(offset_count) * (4U + 1U + 12U + 12U));
            break;
        default:
            // 未知类型无法确定长度：停止解析，保留已读数据（显示帧/刚体等不需要）
            return model;
        }
    }
    // 显示帧/刚体/关节不导入
    return model;
}

PmxModel loadPmxFile(std::string_view path) {
    const std::vector<std::byte> bytes = readFileBytes(path);
    return parsePmx(bytes);
}

VmdMotion parseVmd(std::span<const std::byte> bytes) {
    Reader reader(bytes);
    const std::span<const std::byte> header = reader.bytes(30);
    static constexpr char kMagic[] = "Vocaloid Motion Data 0002";
    if (std::memcmp(header.data(), kMagic, sizeof(kMagic) - 1) != 0) {
        throw std::runtime_error("不是 VMD 2.0 文件（头部不符）");
    }
    reader.bytes(20);  // 模型名

    VmdMotion motion;
    const std::uint32_t bone_count = reader.u32();
    if (bone_count > 10'000'000U) {
        throw std::runtime_error("VMD 骨骼关键帧数量异常");
    }
    motion.bone_keys_.reserve(bone_count);
    for (std::uint32_t i = 0; i < bone_count; ++i) {
        VmdBoneKey key;
        key.bone_name_ = readVmdName(reader);
        key.frame_ = reader.u32();
        key.position_ = reader.vec3();
        const glm::vec4 rotation = reader.vec4();  // x, y, z, w
        key.rotation_ = glm::quat(rotation.w, rotation.x, rotation.y, rotation.z);
        reader.bytes(64);  // 贝塞尔插值曲线
        motion.bone_keys_.push_back(std::move(key));
    }

    const std::uint32_t morph_count = reader.u32();
    if (morph_count > 10'000'000U) {
        throw std::runtime_error("VMD 形态键关键帧数量异常");
    }
    motion.morph_keys_.reserve(morph_count);
    for (std::uint32_t i = 0; i < morph_count; ++i) {
        VmdMorphKey key;
        key.morph_name_ = readVmdName(reader);
        key.frame_ = reader.u32();
        key.weight_ = reader.f32();
        motion.morph_keys_.push_back(std::move(key));
    }
    // 相机/灯光/阴影/IK 帧不导入
    return motion;
}

VmdMotion loadVmdFile(std::string_view path) {
    const std::vector<std::byte> bytes = readFileBytes(path);
    return parseVmd(bytes);
}

gfx::SkeletalModel buildSkeletalModel(const PmxModel& model,
                                      const BuildOptions& options) {
    const float scale = options.scale_;
    const std::size_t bone_count = model.bones_.size();
    if (bone_count == 0) {
        throw std::runtime_error("PMX 模型没有骨骼，无法构建蒙皮模型");
    }
    if (model.indices_.size() % 3 != 0) {
        throw std::runtime_error("PMX 索引数量不是 3 的倍数");
    }
    std::size_t material_index_count = 0;
    for (const PmxMaterial& material : model.materials_) {
        material_index_count += static_cast<std::size_t>(material.surface_count_);
    }
    if (material_index_count != model.indices_.size()) {
        throw std::runtime_error("PMX 材质面数量之和与索引数量不一致");
    }

    // 骨骼拓扑排序：MMD 的 parent 可能乱序；按根 BFS 保证 parent < index
    std::vector<std::vector<std::uint32_t>> children(bone_count);
    std::vector<std::uint32_t> order;
    order.reserve(bone_count);
    std::vector<std::uint32_t> queue;
    for (std::size_t i = 0; i < bone_count; ++i) {
        const std::int32_t parent = model.bones_[i].parent_;
        if (parent < 0 || static_cast<std::size_t>(parent) >= bone_count ||
            static_cast<std::size_t>(parent) == i) {
            queue.push_back(static_cast<std::uint32_t>(i));
        } else {
            children[static_cast<std::size_t>(parent)].push_back(
                static_cast<std::uint32_t>(i));
        }
    }
    std::vector<std::int32_t> new_index(bone_count, -1);
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::uint32_t bone = queue[head];
        if (new_index[bone] >= 0) {
            continue;
        }
        new_index[bone] = static_cast<std::int32_t>(order.size());
        order.push_back(bone);
        for (const std::uint32_t child : children[bone]) {
            queue.push_back(child);
        }
    }
    // 环/孤岛：按原序追加并断开父链，避免拓扑非法
    for (std::size_t i = 0; i < bone_count; ++i) {
        if (new_index[i] < 0) {
            new_index[i] = static_cast<std::int32_t>(order.size());
            order.push_back(static_cast<std::uint32_t>(i));
        }
    }

    // 世界绑定位置与局部 rest（MMD 骨骼位置是世界空间绑定位置）
    std::vector<glm::vec3> world_positions(bone_count);
    std::vector<anim::Bone> bones;
    bones.reserve(bone_count);
    for (std::size_t new_id = 0; new_id < order.size(); ++new_id) {
        const std::uint32_t old_id = order[new_id];
        world_positions[new_id] = toEngineVector(model.bones_[old_id].position_, scale);
        anim::Bone bone;
        bone.name_ = model.bones_[old_id].name_;
        const std::int32_t parent_old = model.bones_[old_id].parent_;
        const std::int32_t parent_new =
            parent_old >= 0 && static_cast<std::size_t>(parent_old) < bone_count
                ? new_index[static_cast<std::size_t>(parent_old)]
                : -1;
        // 追加的孤岛骨骼断开父链
        bone.parent_ = parent_new >= 0 && parent_new < static_cast<std::int32_t>(new_id)
                           ? parent_new
                           : -1;
        const glm::vec3 parent_world =
            bone.parent_ >= 0 ? world_positions[static_cast<std::size_t>(bone.parent_)]
                              : glm::vec3(0.0f);
        bone.rest_translation_ = world_positions[new_id] - parent_world;
        bone.rest_rotation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        bone.rest_scale_ = glm::vec3(1.0f);
        bone.inverse_bind_ = glm::inverse(glm::translate(glm::mat4(1.0f),
                                                         world_positions[new_id]));
        bones.push_back(std::move(bone));
    }

    gfx::SkeletalModel result;
    result.skeleton_ = anim::Skeleton(std::move(bones));
    if (!result.skeleton_.valid()) {
        throw std::runtime_error("MMD 骨架拓扑非法");
    }
    gfx::SkeletalSkin skin;
    skin.skeleton_ = result.skeleton_;
    result.skins_.push_back(std::move(skin));

    // 按材质拆分 parts：材质 surface_count 描述连续索引段
    std::size_t index_offset = 0;
    result.parts_.reserve(model.materials_.size());
    for (const PmxMaterial& material : model.materials_) {
        gfx::SkinnedPart part;
        const auto count = static_cast<std::size_t>(material.surface_count_);
        std::unordered_map<std::uint32_t, std::uint32_t> local_index;
        part.indices_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint32_t global = model.indices_[index_offset + i];
            const auto existing = local_index.find(global);
            if (existing != local_index.end()) {
                part.indices_.push_back(existing->second);
                continue;
            }
            const PmxVertex& source = model.vertices_[global];
            gfx::SkinnedVertex vertex;
            vertex.position_ = toEngineVector(source.position_, scale);
            vertex.normal_ = glm::normalize(toEngineVector(source.normal_, scale));
            vertex.uv_ = source.uv_;
            vertex.color_ = glm::vec3(1.0f);
            for (int k = 0; k < 4; ++k) {
                const std::uint32_t old_bone = source.skin_.bones_[k];
                vertex.joints_[k] = old_bone < bone_count
                                        ? static_cast<std::uint32_t>(
                                              new_index[static_cast<std::size_t>(old_bone)])
                                        : 0U;
                vertex.weights_[k] = source.skin_.weights_[k];
            }
            const auto local = static_cast<std::uint32_t>(part.vertices_.size());
            local_index.emplace(global, local);
            part.indices_.push_back(local);
            part.vertices_.push_back(vertex);
        }
        index_offset += count;

        part.material_.name_ = material.name_;
        part.material_.base_color_ = material.diffuse_;
        part.material_.double_sided_ = material.double_sided_;
        part.material_.alpha_blend_ = material.diffuse_.a < 0.999f;
        part.material_.alpha_cutoff_ = 0.0f;
        part.material_.metallic_ = 0.0f;
        // MMD 材质以漫反射为主；粗糙度取中值避免过度镜面
        part.material_.roughness_ = 0.6f;

        // 每个 part 保留全部形态键（零偏移占位），顺序与 model.vertex_morphs_
        // 一致，保证同一个 MorphClip 对所有 part 有效
        part.morphs_.reserve(model.vertex_morphs_.size());
        for (const PmxVertexMorph& morph : model.vertex_morphs_) {
            gfx::MorphTarget target;
            target.name_ = morph.name_;
            target.position_deltas_.assign(part.vertices_.size(), glm::vec3(0.0f));
            for (const auto& [vertex_index, delta] : morph.offsets_) {
                const auto found = local_index.find(vertex_index);
                if (found != local_index.end()) {
                    target.position_deltas_[found->second] =
                        toEngineVector(delta, scale);
                }
            }
            part.morphs_.push_back(std::move(target));
        }
        result.parts_.push_back(std::move(part));
    }
    return result;
}

std::optional<anim::AnimationClip> buildAnimationClip(const VmdMotion& motion,
                                                      const anim::Skeleton& skeleton,
                                                      std::string name, bool loop,
                                                      float scale) {
    if (skeleton.boneCount() == 0 || motion.bone_keys_.empty()) {
        return std::nullopt;
    }
    // 按骨骼名归组（重名取首个，与 Skeleton::findBone 一致）
    std::vector<std::vector<const VmdBoneKey*>> keys(skeleton.boneCount());
    bool any_key = false;
    for (const VmdBoneKey& key : motion.bone_keys_) {
        const int index = skeleton.findBone(key.bone_name_);
        if (index >= 0) {
            keys[static_cast<std::size_t>(index)].push_back(&key);
            any_key = true;
        }
    }
    if (!any_key) {
        return std::nullopt;
    }

    std::uint32_t max_frame = 0;
    std::vector<anim::BoneChannels> channels(skeleton.boneCount());
    for (std::size_t bone = 0; bone < skeleton.boneCount(); ++bone) {
        std::vector<const VmdBoneKey*>& bone_keys = keys[bone];
        anim::BoneChannels& channel = channels[bone];
        const anim::Bone& bone_info = skeleton.bone(bone);
        if (bone_keys.empty()) {
            // 无关键帧：单帧 rest 常量，避免采样塌到原点
            channel.translation_ = anim::VectorChannel{
                {0.0f}, {bone_info.rest_translation_}};
            channel.rotation_ = anim::QuaternionChannel{
                {0.0f}, {bone_info.rest_rotation_}};
            continue;
        }
        std::sort(bone_keys.begin(), bone_keys.end(),
                  [](const VmdBoneKey* left, const VmdBoneKey* right) {
                      return left->frame_ < right->frame_;
                  });
        // 同一帧重复关键帧：保留最后一个（VMD 导出的常见冗余）
        std::vector<const VmdBoneKey*> unique_keys;
        for (const VmdBoneKey* key : bone_keys) {
            if (!unique_keys.empty() && unique_keys.back()->frame_ == key->frame_) {
                unique_keys.back() = key;
            } else {
                unique_keys.push_back(key);
            }
        }
        anim::VectorChannel translation;
        anim::QuaternionChannel rotation;
        translation.times_.reserve(unique_keys.size());
        translation.values_.reserve(unique_keys.size());
        rotation.times_.reserve(unique_keys.size());
        rotation.values_.reserve(unique_keys.size());
        for (const VmdBoneKey* key : unique_keys) {
            const float time = static_cast<float>(key->frame_) / kVmdFps;
            translation.times_.push_back(time);
            translation.values_.push_back(
                bone_info.rest_translation_ + toEngineVector(key->position_, scale));
            rotation.times_.push_back(time);
            rotation.values_.push_back(toEngineRotation(key->rotation_));
            max_frame = std::max(max_frame, key->frame_);
        }
        channel.translation_ = std::move(translation);
        channel.rotation_ = std::move(rotation);
    }
    const float duration = std::max(1.0f / kVmdFps,
                                    static_cast<float>(max_frame) / kVmdFps);
    return anim::AnimationClip(std::move(name), duration, std::move(channels), loop);
}

std::optional<anim::MorphClip> buildMorphClip(const VmdMotion& motion,
                                              const PmxModel& model,
                                              std::string name, bool loop) {
    if (model.vertex_morphs_.empty() || motion.morph_keys_.empty()) {
        return std::nullopt;
    }
    const std::size_t target_count = model.vertex_morphs_.size();
    // 形态键名 → target 索引（重名取首个）
    std::unordered_map<std::string, std::size_t> target_of_name;
    for (std::size_t i = 0; i < target_count; ++i) {
        target_of_name.emplace(model.vertex_morphs_[i].name_, i);
    }
    std::vector<MorphTrack> tracks(target_count);
    std::vector<std::uint32_t> frames;
    for (const VmdMorphKey& key : motion.morph_keys_) {
        const auto found = target_of_name.find(key.morph_name_);
        if (found == target_of_name.end()) {
            continue;
        }
        MorphTrack& track = tracks[found->second];
        track.frames_.push_back(key.frame_);
        track.weights_.push_back(key.weight_);
        frames.push_back(key.frame_);
    }
    if (frames.empty()) {
        return std::nullopt;
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    for (MorphTrack& track : tracks) {
        // 单轨道帧严格递增（同帧重复保留最后一个）
        std::vector<std::uint32_t> sorted_frames = track.frames_;
        std::vector<float> sorted_weights = track.weights_;
        std::vector<std::pair<std::uint32_t, float>> pairs;
        pairs.reserve(sorted_frames.size());
        for (std::size_t i = 0; i < sorted_frames.size(); ++i) {
            pairs.emplace_back(sorted_frames[i], sorted_weights[i]);
        }
        std::stable_sort(pairs.begin(), pairs.end(),
                         [](const auto& left, const auto& right) {
                             return left.first < right.first;
                         });
        track.frames_.clear();
        track.weights_.clear();
        for (const auto& [frame, weight] : pairs) {
            if (!track.frames_.empty() && track.frames_.back() == frame) {
                track.weights_.back() = weight;
            } else {
                track.frames_.push_back(frame);
                track.weights_.push_back(weight);
            }
        }
    }

    std::vector<float> times;
    std::vector<std::vector<float>> weights;
    times.reserve(frames.size());
    weights.reserve(frames.size());
    for (const std::uint32_t frame : frames) {
        times.push_back(static_cast<float>(frame) / kVmdFps);
        std::vector<float> row(target_count, 0.0f);
        for (std::size_t target = 0; target < target_count; ++target) {
            row[target] = sampleMorphTrack(tracks[target], frame);
        }
        weights.push_back(std::move(row));
    }
    const float duration = std::max(1.0f / kVmdFps,
                                    static_cast<float>(frames.back()) / kVmdFps);
    return anim::MorphClip(std::move(name), duration, loop,
                           static_cast<std::uint32_t>(target_count), std::move(times),
                           std::move(weights), anim::MorphInterpolation::Linear);
}

} // namespace ow::mmd
