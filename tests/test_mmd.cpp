// MMD 导入测试：手工构造最小 PMX/VMD 二进制，验证解析、坐标镜像、
// 骨架拓扑、蒙皮权重、形态键与动画采样。纯 CPU，无 GPU 依赖。

#include <mmd.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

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

bool near(float a, float b, float epsilon = 1e-4f) {
    return std::abs(a - b) <= epsilon;
}

// 小端二进制写入器
class ByteWriter {
public:
    void u8(std::uint8_t value) {
        bytes_.push_back(static_cast<std::byte>(value));
    }
    void u16(std::uint16_t value) {
        u8(static_cast<std::uint8_t>(value & 0xFF));
        u8(static_cast<std::uint8_t>(value >> 8));
    }
    void i16(std::int16_t value) { u16(static_cast<std::uint16_t>(value)); }
    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            u8(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
    }
    void i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
    void f32(float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, 4);
        u32(bits);
    }
    void vec2(float x, float y) {
        f32(x);
        f32(y);
    }
    void vec3(float x, float y, float z) {
        f32(x);
        f32(y);
        f32(z);
    }
    void vec4(float x, float y, float z, float w) {
        f32(x);
        f32(y);
        f32(z);
        f32(w);
    }
    void text(const std::string& value) { bytes_.insert(bytes_.end(), reinterpret_cast<const std::byte*>(value.data()), reinterpret_cast<const std::byte*>(value.data()) + value.size()); }
    void zeros(std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            u8(0);
        }
    }
    [[nodiscard]] std::vector<std::byte> take() { return std::move(bytes_); }

private:
    std::vector<std::byte> bytes_;
};

void writePmxString(ByteWriter& writer, const std::string& value) {
    writer.i32(static_cast<std::int32_t>(value.size()));
    writer.text(value);
}

// 最小 PMX 2.0：4 顶点两个三角形、1 材质、2 骨骼（root→child）、1 顶点形态键
std::vector<std::byte> makePmx() {
    ByteWriter writer;
    writer.text("PMX ");
    writer.f32(2.0f);
    writer.u8(8);  // 全局参数数量
    writer.u8(1);  // 文本编码 = UTF-8
    writer.u8(0);  // 附加 UV
    writer.u8(2);  // 顶点索引 16 位
    writer.u8(4);  // 纹理索引 32 位
    writer.u8(4);  // 材质索引 32 位
    writer.u8(2);  // 骨骼索引 16 位
    writer.u8(2);  // 形态键索引 16 位
    writer.u8(4);  // 刚体索引 32 位
    writePmxString(writer, "test");
    writePmxString(writer, "test_en");
    writePmxString(writer, "");
    writePmxString(writer, "");

    writer.i32(4);
    const float positions[4][3] = {{0.0f, 0.0f, 0.0f},
                                   {1.0f, 0.0f, 0.0f},
                                   {1.0f, 1.0f, 0.0f},
                                   {0.0f, 1.0f, 0.0f}};
    for (int i = 0; i < 4; ++i) {
        writer.vec3(positions[i][0], positions[i][1], positions[i][2]);
        writer.vec3(0.0f, 0.0f, 1.0f);
        writer.vec2(0.0f, 0.0f);
        if (i == 2) {
            writer.u8(1);  // BDEF2
            writer.u16(0);
            writer.u16(1);
            writer.f32(0.5f);
        } else {
            writer.u8(0);  // BDEF1
            writer.u16(0);
        }
        writer.f32(1.0f);  // 边缘缩放
    }

    writer.i32(6);
    const std::uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
    for (std::uint16_t index : indices) {
        writer.u16(index);
    }

    writer.i32(1);
    writePmxString(writer, "skin.png");

    writer.i32(1);
    writePmxString(writer, "skin");
    writePmxString(writer, "skin_en");
    writer.vec4(1.0f, 0.5f, 0.25f, 1.0f);  // diffuse
    writer.vec3(0.0f, 0.0f, 0.0f);        // specular
    writer.f32(0.0f);                     // specular strength
    writer.vec3(0.0f, 0.0f, 0.0f);        // ambient
    writer.u8(1);                         // 双面
    writer.vec4(0.0f, 0.0f, 0.0f, 1.0f);  // 边缘颜色
    writer.f32(1.0f);                     // 边缘尺寸
    writer.i32(0);                        // 纹理索引
    writer.i32(-1);                       // 球面纹理
    writer.u8(0);                         // 球面模式
    writer.u8(1);                         // 内置 toon
    writer.u8(0);                         // toon 编号（1 字节）
    writePmxString(writer, "");           // 备注
    writer.i32(6);                        // 面数量（索引数）

    writer.i32(2);
    // bone 0: root，flags bit0 = tail 是骨骼索引
    writePmxString(writer, "root");
    writePmxString(writer, "");
    writer.vec3(0.0f, 0.0f, 0.0f);
    writer.i16(-1);
    writer.i32(0);
    writer.u16(0x0003);  // tail 索引 + 可旋转
    writer.u16(1);       // tail 骨骼 = child
    // bone 1: child，父为 root，0x0100 付与（父索引 + 比例）
    writePmxString(writer, "child");
    writePmxString(writer, "");
    writer.vec3(0.0f, 2.0f, 0.0f);
    writer.i16(0);
    writer.i32(0);
    writer.u16(0x0102);  // 付与 + 可旋转
    writer.vec3(0.0f, 1.0f, 0.0f);
    writer.i16(0);       // 付与父
    writer.f32(1.0f);    // 付与比例

    writer.i32(1);
    writePmxString(writer, "smile");
    writePmxString(writer, "");
    writer.u8(4);  // 面板
    writer.u8(1);  // 顶点形态键
    writer.i32(1);
    writer.u16(2);                 // 顶点索引
    writer.vec3(0.0f, 2.0f, 0.0f); // 位置偏移（MMD 坐标）
    return writer.take();
}

// 最小 VMD 2.0：child 骨骼两个关键帧 + smile 形态键两帧
std::vector<std::byte> makeVmd() {
    ByteWriter writer;
    writer.text("Vocaloid Motion Data 0002");
    writer.zeros(5);   // 头部补到 30 字节
    writer.zeros(20);  // 模型名
    writer.u32(2);
    const auto boneKey = [&writer](const char* name, std::uint32_t frame, float z,
                                   float qy, float qw) {
        char name_buffer[15] = {};
        std::strncpy(name_buffer, name, 14);
        writer.text(std::string(name_buffer, sizeof(name_buffer)));
        writer.u32(frame);
        writer.vec3(0.0f, 0.0f, z);
        writer.vec4(0.0f, qy, 0.0f, qw);  // x, y, z, w
        writer.zeros(64);
    };
    boneKey("child", 0, 0.0f, 0.0f, 1.0f);
    boneKey("child", 30, 1.0f, 0.7071068f, 0.7071068f);
    writer.u32(2);
    const auto morphKey = [&writer](const char* name, std::uint32_t frame, float weight) {
        char name_buffer[15] = {};
        std::strncpy(name_buffer, name, 14);
        writer.text(std::string(name_buffer, sizeof(name_buffer)));
        writer.u32(frame);
        writer.f32(weight);
    };
    morphKey("smile", 0, 0.0f);
    morphKey("smile", 30, 1.0f);
    return writer.take();
}

} // namespace

int main() {
    using namespace ow;

    // 解析 PMX
    const std::vector<std::byte> pmx_bytes = makePmx();
    const mmd::PmxModel model = mmd::parsePmx(pmx_bytes);
    check(model.vertices_.size() == 4, "PMX 解析 4 个顶点");
    check(model.indices_.size() == 6, "PMX 解析 6 个索引");
    check(model.texture_paths_.size() == 1 && model.texture_paths_[0] == "skin.png",
          "PMX 纹理路径");
    check(model.materials_.size() == 1 && model.materials_[0].surface_count_ == 6,
          "PMX 材质面数量");
    check(model.materials_[0].double_sided_, "PMX 双面标志");
    check(model.materials_[0].texture_index_ == 0, "PMX 材质纹理索引");
    check(model.bones_.size() == 2 && model.bones_[1].parent_ == 0, "PMX 骨骼父子关系");
    check(model.vertex_morphs_.size() == 1 &&
              model.vertex_morphs_[0].offsets_.size() == 1,
          "PMX 顶点形态键");

    // 解析 VMD
    const std::vector<std::byte> vmd_bytes = makeVmd();
    const mmd::VmdMotion motion = mmd::parseVmd(vmd_bytes);
    check(motion.bone_keys_.size() == 2, "VMD 解析 2 个骨骼关键帧");
    check(motion.bone_keys_[0].bone_name_ == "child", "VMD 骨骼名称（Shift-JIS 转码）");
    check(motion.morph_keys_.size() == 2 && motion.morph_keys_[1].weight_ == 1.0f,
          "VMD 形态键关键帧");

    // 转换为引擎骨骼模型
    const gfx::SkeletalModel skeletal = mmd::buildSkeletalModel(model);
    check(skeletal.parts_.size() == 1, "按材质拆出 1 个 part");
    const gfx::SkinnedPart& part = skeletal.parts_[0];
    check(part.vertices_.size() == 4 && part.indices_.size() == 6,
          "part 顶点与索引数量");
    check(skeletal.skeleton_.valid(), "骨架拓扑合法（parent < index）");
    check(skeletal.skeleton_.bone(0).name_ == "root", "骨架根骨骼名称");
    check(near(skeletal.skeleton_.bone(1).rest_translation_.y, 0.16f),
          "child rest 局部平移（2 * 0.08）");
    check(near(part.vertices_[0].position_.z, 0.0f), "顶点位置镜像（z 取反）");
    // 顶点 2 权重 0.5/0.5，骨骼映射到重排后的索引
    check(part.vertices_[2].joints_[0] == 0 && part.vertices_[2].joints_[1] == 1,
          "顶点骨骼索引映射");
    check(near(part.vertices_[2].weights_[0], 0.5f) &&
              near(part.vertices_[2].weights_[1], 0.5f),
          "顶点蒙皮权重");
    check(part.morphs_.size() == 1 && part.morphs_[0].position_deltas_.size() == 4,
          "part 形态键数量与顶点覆盖");
    check(near(part.morphs_[0].position_deltas_[2].y, 0.16f),
          "形态键偏移镜像与缩放");
    check(part.material_.name_ == "skin" && near(part.material_.base_color_.g, 0.5f),
          "材质漫反射颜色");
    check(part.material_.alpha_blend_ == false, "不透明材质不启用混合");

    // 骨骼动画（非循环：末帧采样可精确断言 frame 30）
    const auto clip =
        mmd::buildAnimationClip(motion, skeletal.skeleton_, "vmd", false);
    check(clip.has_value(), "构建骨骼动画剪辑");
    if (clip.has_value()) {
        check(clip->channelCount() == 2, "剪辑通道数与骨骼数一致");
        check(near(clip->duration(), 1.0f), "剪辑时长 30 帧 / 30fps");
        anim::Pose pose;
        clip->sample(0.5f, pose);
        // root 无关键帧：rest 常量
        check(near(pose.translation(0).y, 0.0f), "无关键帧骨骼保持 rest");
        // child：rest (0,0.16,0) + 插值位移 (0,0,-0.04)
        check(near(pose.translation(1).y, 0.16f) &&
                  near(pose.translation(1).z, -0.04f),
              "骨骼位移镜像插值（z 取反）");
        // 帧 30 的四元数 (y=0.7071, w=0.7071) 镜像后 z 取反仍为绕 Y 90°
        clip->sample(1.0f, pose);
        check(near(pose.rotation(1).w, 0.7071068f) && near(pose.rotation(1).y, 0.7071068f),
              "骨骼旋转采样");
    }

    // 形态键动画
    const auto morph_clip = mmd::buildMorphClip(motion, model);
    check(morph_clip.has_value(), "构建形态键动画剪辑");
    if (morph_clip.has_value()) {
        check(morph_clip->targetCount() == 1, "形态键目标数量");
        std::vector<float> weights(1, 0.0f);
        morph_clip->sample(0.5f, weights);
        check(near(weights[0], 0.5f), "形态键权重线性采样");
    }

    // 错误处理
    bool truncated_threw = false;
    try {
        mmd::parsePmx(std::span<const std::byte>(pmx_bytes).first(10));
    } catch (const std::runtime_error&) {
        truncated_threw = true;
    }
    check(truncated_threw, "截断的 PMX 抛异常");
    bool bad_magic_threw = false;
    try {
        mmd::parseVmd(pmx_bytes);
    } catch (const std::runtime_error&) {
        bad_magic_threw = true;
    }
    check(bad_magic_threw, "错误的 VMD 头部抛异常");

    if (g_failures == 0) {
        std::printf("[OK] MMD 导入全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
