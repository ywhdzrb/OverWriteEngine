// ow_lodgen：模型减面工具（离线批量生成 LOD 网格）。
// 输入：OBJ / glTF / GLB / FBX；输出：每级 LOD 的 GLB/OBJ + 清单 JSON。
// 用途：高模植被（数百万顶点）不必在 Blender 里手工减面，直接由引擎的
//       QEM 简化器生成 LOD，运行时用同一材质挂到 MeshComponent::lod_meshes_。
// 说明：输出只承载几何（位置/法线/UV），材质仍复用源网格的材质；
//       GLB 为默认格式，百万级顶点比 OBJ 体积小且加载快。

#include <ow/gfx/mesh_lod.hpp>
#include <ow/gfx/mesh_loader.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Options {
    std::string input_;
    std::string out_dir_;
    std::string format_ = "glb";
    int levels_ = 3;
    float ratio_ = 0.5f;
    std::vector<float> ratios_;
    float error_ = 0.01f;
    float normal_weight_ = 0.5f;
    float uv_weight_ = 1.0f;
    bool lock_border_ = true;
    bool alpha_cards_ = false;
    bool force_ = false;
    std::vector<float> distances_;
};

void printUsage() {
    std::printf(
        "用法：ow_lodgen <model.obj|gltf|glb|fbx> [选项]\n"
        "  --format F        输出格式 glb/obj（默认 glb）\n"
        "  --levels N        生成级数（默认 3）\n"
        "  --ratio R         第一级三角形比例（默认 0.5，后续逐级平方）\n"
        "  --ratios LIST     显式指定各级比例（逗号分隔、严格递减，覆盖 --ratio/--levels）\n"
        "  --error E         简化误差上限（相对包围盒，默认 0.01）\n"
        "  --normal-weight W 法线属性权重（默认 0.5）\n"
        "  --uv-weight W     UV 属性权重（默认 1.0）\n"
        "  --no-lock-border  允许收缩开放网格边界（叶片等默认锁定）\n"
        "  --alpha-cards     叶片卡片模式：按面积整块丢弃小叶片，再 QEM 减面\n"
        "  --out-dir DIR     输出目录（默认与输入同目录）\n"
        "  --distances LIST  逗号分隔的切换距离（默认按级数生成 50,100,200...）\n"
        "  --force           覆盖已存在的输出文件\n");
}

bool parseFloatList(std::string_view text, std::vector<float>& out) {
    out.clear();
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t comma = text.find(',', start);
        const std::string_view item =
            text.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                               : comma - start);
        if (!item.empty()) {
            try {
                out.push_back(std::stof(std::string(item)));
            } catch (...) {
                return false;
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return !out.empty();
}

bool parseOptions(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        const auto next = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "选项 %s 缺少参数\n", name);
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") {
            printUsage();
            std::exit(0);
        } else if (arg == "--format") {
            const char* value = next("--format");
            if (value == nullptr) {
                return false;
            }
            options.format_ = value;
            if (options.format_ != "glb" && options.format_ != "obj") {
                std::fprintf(stderr, "--format 只支持 glb 或 obj\n");
                return false;
            }
        } else if (arg == "--levels") {
            const char* value = next("--levels");
            if (value == nullptr) {
                return false;
            }
            options.levels_ = std::max(0, std::atoi(value));
        } else if (arg == "--ratio") {
            const char* value = next("--ratio");
            if (value == nullptr) {
                return false;
            }
            options.ratio_ = std::stof(value);
        } else if (arg == "--ratios") {
            const char* value = next("--ratios");
            if (value == nullptr || !parseFloatList(value, options.ratios_)) {
                std::fprintf(stderr, "--ratios 需要逗号分隔的正数\n");
                return false;
            }
            for (std::size_t i = 0; i < options.ratios_.size(); ++i) {
                if (options.ratios_[i] <= 0.0f || options.ratios_[i] > 0.95f ||
                    (i > 0 && options.ratios_[i] >= options.ratios_[i - 1])) {
                    std::fprintf(stderr, "--ratios 必须严格递减且位于 (0, 0.95]\n");
                    return false;
                }
            }
        } else if (arg == "--error") {
            const char* value = next("--error");
            if (value == nullptr) {
                return false;
            }
            options.error_ = std::stof(value);
        } else if (arg == "--normal-weight") {
            const char* value = next("--normal-weight");
            if (value == nullptr) {
                return false;
            }
            options.normal_weight_ = std::stof(value);
        } else if (arg == "--uv-weight") {
            const char* value = next("--uv-weight");
            if (value == nullptr) {
                return false;
            }
            options.uv_weight_ = std::stof(value);
        } else if (arg == "--no-lock-border") {
            options.lock_border_ = false;
        } else if (arg == "--alpha-cards") {
            options.alpha_cards_ = true;
        } else if (arg == "--out-dir") {
            const char* value = next("--out-dir");
            if (value == nullptr) {
                return false;
            }
            options.out_dir_ = value;
        } else if (arg == "--distances") {
            const char* value = next("--distances");
            if (value == nullptr || !parseFloatList(value, options.distances_)) {
                std::fprintf(stderr, "--distances 需要逗号分隔的正数\n");
                return false;
            }
        } else if (arg == "--force") {
            options.force_ = true;
        } else if (!arg.empty() && arg[0] != '-') {
            if (!options.input_.empty()) {
                std::fprintf(stderr, "只能指定一个输入模型\n");
                return false;
            }
            options.input_ = argv[i];
        } else {
            std::fprintf(stderr, "未知选项：%.*s\n", static_cast<int>(arg.size()), arg.data());
            return false;
        }
    }
    return !options.input_.empty();
}

std::vector<float> makeRatios(float first, int levels) {
    std::vector<float> ratios;
    float ratio = first;
    for (int i = 0; i < levels; ++i) {
        ratio = std::clamp(ratio, 0.01f, 0.95f);
        ratios.push_back(ratio);
        ratio *= first;
        if (ratio <= 0.01f) {
            break;
        }
    }
    return ratios;
}

// 写 OBJ：位置/法线/UV 与源网格一一对应，面索引从 1 开始。
// OBJ 不支持顶点色，LOD 几何不承载颜色（渲染仍用源材质/贴图）。
bool writeObj(const std::filesystem::path& path, const ow::gfx::MeshData& mesh,
              std::string_view name) {
    std::ofstream out(path);
    if (!out) {
        return false;
    }
    out << "# generated by ow_lodgen\n";
    out << "o " << name << "\n";
    out << std::fixed << std::setprecision(6);
    for (const ow::gfx::Vertex& vertex : mesh.vertices_) {
        out << "v " << vertex.position_.x << ' ' << vertex.position_.y << ' '
            << vertex.position_.z << '\n';
    }
    for (const ow::gfx::Vertex& vertex : mesh.vertices_) {
        out << "vt " << vertex.uv_.x << ' ' << vertex.uv_.y << '\n';
    }
    for (const ow::gfx::Vertex& vertex : mesh.vertices_) {
        out << "vn " << vertex.normal_.x << ' ' << vertex.normal_.y << ' '
            << vertex.normal_.z << '\n';
    }
    for (std::size_t i = 0; i + 2 < mesh.indices_.size(); i += 3) {
        const std::uint32_t a = mesh.indices_[i] + 1;
        const std::uint32_t b = mesh.indices_[i + 1] + 1;
        const std::uint32_t c = mesh.indices_[i + 2] + 1;
        out << "f " << a << '/' << a << '/' << a << ' ' << b << '/' << b << '/' << b << ' '
            << c << '/' << c << '/' << c << '\n';
    }
    return static_cast<bool>(out);
}

// 写 GLB：单个 mesh/primitive，只含位置/法线/UV 与 32 位索引。
// 二进制块按 GLB 规范 4 字节对齐；百万级顶点比 OBJ 文本小一半以上。
bool writeGlb(const std::filesystem::path& path, const ow::gfx::MeshData& mesh) {
    if (mesh.vertices_.empty() || mesh.indices_.empty()) {
        return false;
    }
    const auto vertex_count = static_cast<std::uint32_t>(mesh.vertices_.size());
    const auto index_count = static_cast<std::uint32_t>(mesh.indices_.size());
    const auto align4 = [](std::uint32_t value) { return (value + 3U) & ~3U; };

    const std::uint32_t position_offset = 0;
    const std::uint32_t normal_offset = align4(position_offset + vertex_count * 12U);
    const std::uint32_t uv_offset = align4(normal_offset + vertex_count * 12U);
    const std::uint32_t index_offset = align4(uv_offset + vertex_count * 8U);
    const std::uint32_t bin_size = index_offset + index_count * 4U;

    std::vector<std::byte> bin(bin_size);
    for (std::uint32_t i = 0; i < vertex_count; ++i) {
        const ow::gfx::Vertex& vertex = mesh.vertices_[i];
        std::memcpy(bin.data() + position_offset + i * 12U, &vertex.position_.x, 12U);
        std::memcpy(bin.data() + normal_offset + i * 12U, &vertex.normal_.x, 12U);
        std::memcpy(bin.data() + uv_offset + i * 8U, &vertex.uv_.x, 8U);
    }
    std::memcpy(bin.data() + index_offset, mesh.indices_.data(),
                static_cast<std::size_t>(index_count) * 4U);

    glm::vec3 minimum = mesh.vertices_.front().position_;
    glm::vec3 maximum = minimum;
    for (const ow::gfx::Vertex& vertex : mesh.vertices_) {
        minimum = glm::min(minimum, vertex.position_);
        maximum = glm::max(maximum, vertex.position_);
    }

    std::ostringstream json;
    json << std::setprecision(9);
    json << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)"
         << R"("nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":)"
         << R"({"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3,"mode":4}]}],)"
         << R"("accessors":[)"
         << R"({"bufferView":0,"componentType":5126,"count":)" << vertex_count
         << R"(,"type":"VEC3","min":[)" << minimum.x << ',' << minimum.y << ',' << minimum.z
         << R"(],"max":[)" << maximum.x << ',' << maximum.y << ',' << maximum.z << "]},";
    json << R"({"bufferView":1,"componentType":5126,"count":)" << vertex_count
         << R"(,"type":"VEC3"},)"
         << R"({"bufferView":2,"componentType":5126,"count":)" << vertex_count
         << R"(,"type":"VEC2"},)"
         << R"({"bufferView":3,"componentType":5125,"count":)" << index_count
         << R"(,"type":"SCALAR"}],)"
         << R"("bufferViews":[)"
         << R"({"buffer":0,"byteOffset":0,"byteLength":)" << vertex_count * 12U
         << R"(,"target":34962},)"
         << R"({"buffer":0,"byteOffset":)" << normal_offset << R"(,"byteLength":)"
         << vertex_count * 12U << R"(,"target":34962},)"
         << R"({"buffer":0,"byteOffset":)" << uv_offset << R"(,"byteLength":)"
         << vertex_count * 8U << R"(,"target":34962},)"
         << R"({"buffer":0,"byteOffset":)" << index_offset << R"(,"byteLength":)"
         << index_count * 4U << R"(,"target":34963}],)"
         << R"("buffers":[{"byteLength":)" << bin_size << "}]}";
    std::string json_data = json.str();
    while (json_data.size() % 4 != 0) {
        json_data.push_back(' ');
    }
    while (bin.size() % 4 != 0) {
        bin.push_back(std::byte{0});
    }

    const auto total_size = static_cast<std::uint32_t>(12U + 8U + json_data.size() + 8U +
                                                      bin.size());
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        return false;
    }
    const std::uint32_t magic = 0x46546C67U;  // "glTF"
    const std::uint32_t version = 2U;
    const auto json_size = static_cast<std::uint32_t>(json_data.size());
    const auto bin_chunk_size = static_cast<std::uint32_t>(bin.size());
    const std::uint32_t json_type = 0x4E4F534AU;  // "JSON"
    const std::uint32_t bin_type = 0x004E4942U;    // "BIN\0"
    out.write(reinterpret_cast<const char*>(&magic), 4);
    out.write(reinterpret_cast<const char*>(&version), 4);
    out.write(reinterpret_cast<const char*>(&total_size), 4);
    out.write(reinterpret_cast<const char*>(&json_size), 4);
    out.write(reinterpret_cast<const char*>(&json_type), 4);
    out.write(json_data.data(), static_cast<std::streamsize>(json_data.size()));
    out.write(reinterpret_cast<const char*>(&bin_chunk_size), 4);
    out.write(reinterpret_cast<const char*>(&bin_type), 4);
    out.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
    return static_cast<bool>(out);
}

std::string escapeJson(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        if (ch == '\\' || ch == '"') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parseOptions(argc, argv, options)) {
        printUsage();
        return 1;
    }

    const std::filesystem::path input(options.input_);
    if (!std::filesystem::exists(input)) {
        std::fprintf(stderr, "输入文件不存在：%s\n", options.input_.c_str());
        return 1;
    }
    std::filesystem::path out_dir =
        options.out_dir_.empty() ? input.parent_path()
                                 : std::filesystem::path(options.out_dir_);
    if (out_dir.empty()) {
        out_dir = ".";
    }
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        std::fprintf(stderr, "无法创建输出目录 %s：%s\n", out_dir.string().c_str(),
                     ec.message().c_str());
        return 1;
    }

    const std::string stem = input.stem().string();
    const std::vector<float> ratios =
        options.ratios_.empty() ? makeRatios(options.ratio_, options.levels_)
                                : options.ratios_;
    std::vector<float> distances = options.distances_;
    if (distances.empty()) {
        float distance = 50.0f;
        for (std::size_t i = 0; i < ratios.size(); ++i) {
            distances.push_back(distance);
            distance *= 2.0f;
        }
    }

    ow::gfx::MeshLodOptions lod_options;
    lod_options.ratios_ = ratios;
    lod_options.target_error_ = options.error_;
    lod_options.normal_weight_ = options.normal_weight_;
    lod_options.uv_weight_ = options.uv_weight_;
    lod_options.lock_border_ = options.lock_border_;

    std::printf("读取模型：%s\n", options.input_.c_str());
    std::vector<ow::gfx::SubMeshData> parts;
    try {
        parts = ow::gfx::loadModelParts(options.input_);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "加载失败：%s\n", error.what());
        return 1;
    }
    if (parts.empty()) {
        std::fprintf(stderr, "模型没有子网格\n");
        return 1;
    }

    const bool multi_part = parts.size() > 1;
    std::ostringstream manifest;
    manifest << "{\n  \"source\": \"" << escapeJson(options.input_) << "\",\n  \"parts\": [\n";

    std::size_t total_source_triangles = 0;
    std::size_t total_lod_triangles = 0;
    bool first_manifest_part = true;

    for (std::size_t part_index = 0; part_index < parts.size(); ++part_index) {
        const ow::gfx::SubMeshData& part = parts[part_index];
        const std::size_t source_triangles = part.geometry_.indices_.size() / 3;
        total_source_triangles += source_triangles;
        std::printf("  子网格 %zu：%zu 顶点 / %zu 三角形%s%s\n", part_index,
                    part.geometry_.vertices_.size(), source_triangles,
                    part.material_.name_.empty() ? "" : "，材质 ",
                    part.material_.name_.c_str());

        ow::gfx::MeshLodOptions part_lod_options = lod_options;
        part_lod_options.alpha_card_mode_ =
            options.alpha_cards_ || part.material_.alpha_cutoff_ > 0.0f;
        const auto start = std::chrono::steady_clock::now();
        const ow::gfx::MeshLodChain chain =
            ow::gfx::generateMeshLods(part.geometry_, part_lod_options);
        const auto elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start);
        if (chain.levels_.empty()) {
            std::printf("    跳过：网格过小或减面未产生有效结果\n");
            continue;
        }

        if (!first_manifest_part) {
            manifest << ",\n";
        }
        first_manifest_part = false;
        manifest << "    {\n      \"index\": " << part_index << ",\n      \"material\": \""
                 << escapeJson(part.material_.name_) << "\",\n      \"lods\": [\n";

        for (std::size_t level_index = 0; level_index < chain.levels_.size(); ++level_index) {
            const ow::gfx::MeshLodLevel& level = chain.levels_[level_index];
            const std::string file_name =
                multi_part ? std::format("{}_part{}_lod{}.{}", stem, part_index, level_index + 1,
                                         options.format_)
                           : std::format("{}_lod{}.{}", stem, level_index + 1, options.format_);
            const std::filesystem::path output_path = out_dir / file_name;
            if (!options.force_ && std::filesystem::exists(output_path)) {
                std::fprintf(stderr, "输出已存在（加 --force 覆盖）：%s\n",
                             output_path.string().c_str());
                return 1;
            }
            const bool written = options.format_ == "glb"
                                     ? writeGlb(output_path, level.geometry_)
                                     : writeObj(output_path, level.geometry_, stem);
            if (!written) {
                std::fprintf(stderr, "写入失败：%s\n", output_path.string().c_str());
                return 1;
            }
            const std::size_t lod_triangles = level.geometry_.indices_.size() / 3;
            total_lod_triangles += lod_triangles;
            const float max_distance = level_index < distances.size() ? distances[level_index]
                                                                    : 1.0e9f;
            std::printf("    LOD%zu：%zu 顶点 / %zu 三角形（比例 %.3f，误差 %.4f）→ %s，距离 %.0f\n",
                        level_index + 1, level.geometry_.vertices_.size(), lod_triangles,
                        level.ratio_, level.error_, file_name.c_str(),
                        static_cast<double>(max_distance));
            manifest << "      {\"level\": " << level_index + 1 << ", \"file\": \""
                     << escapeJson(file_name) << "\", \"triangles\": " << lod_triangles
                     << ", \"ratio\": " << level.ratio_ << ", \"error\": " << level.error_
                     << ", \"max_distance\": " << max_distance << "}"
                     << (level_index + 1 < chain.levels_.size() ? "," : "") << "\n";
        }
        manifest << "      ]\n    }\n";
        std::printf("    减面耗时 %.2f 秒\n", elapsed.count());
    }

    manifest << "  ]\n}\n";
    const std::filesystem::path manifest_path =
        out_dir / std::format("{}_lods.json", stem);
    std::ofstream manifest_file(manifest_path);
    if (!manifest_file) {
        std::fprintf(stderr, "无法写入清单：%s\n", manifest_path.string().c_str());
        return 1;
    }
    manifest_file << manifest.str();

    std::printf("完成：源 %zu 三角形，LOD 合计 %zu 三角形\n清单：%s\n", total_source_triangles,
                total_lod_triangles, manifest_path.string().c_str());
    std::printf("运行时把清单里的文件和 max_distance 填进 MeshComponent::lod_asset_names_ / "
                "lod_max_distances_ 即可。\n");
    return 0;
}
