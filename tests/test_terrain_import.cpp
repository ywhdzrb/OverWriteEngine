// 地形高度图导入与运行时笔刷编辑测试：EXR 浮点导入、缩放/偏移/反转/翻转、
// 分辨率重采样、非法参数、setHeight/applyBrush、法线与分块网格重建。
// 纯 CPU，不创建窗口。

#define TINYEXR_USE_MINIZ 0
#include <tinyexr.h>

#include <ow/gfx/terrain.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float value, float expected, float tolerance = 1e-3f) {
    return std::abs(value - expected) <= tolerance;
}

// 临时文件 RAII：析构时删除，避免失败路径残留
class TempFileGuard {
public:
    explicit TempFileGuard(std::filesystem::path path) : path_(std::move(path)) {}
    ~TempFileGuard() {
        if (!path_.empty()) {
            std::error_code error;
            std::filesystem::remove(path_, error);
        }
    }
    TempFileGuard(const TempFileGuard&) = delete;
    TempFileGuard& operator=(const TempFileGuard&) = delete;
    [[nodiscard]] const std::filesystem::path& path() const noexcept {
        return path_;
    }

private:
    std::filesystem::path path_;
};

std::string uniqueName(const char* name) {
    static const std::string prefix =
        std::to_string(static_cast<long long>(::getpid())) + "_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return "ow_heightmap_" + prefix + "_" + name;
}

// 生成 RGBA EXR：R = (x + width*y) / (width*height-1)，其余通道固定
std::filesystem::path writeHeightmapExr(std::uint32_t width, std::uint32_t height,
                                        const char* name) {
    std::vector<float> pixels(static_cast<std::size_t>(width) * height * 4U, 0.0f);
    const float denominator =
        static_cast<float>(width * height > 1U ? width * height - 1U : 1U);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4U;
            pixels[index] = static_cast<float>(x + width * y) / denominator;
            pixels[index + 3] = 1.0f;
        }
    }
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / uniqueName(name);
    const char* error = nullptr;
    const int result =
        SaveEXR(pixels.data(), static_cast<int>(width), static_cast<int>(height), 4, 1,
                path.string().c_str(), &error);
    if (result != TINYEXR_SUCCESS) {
        std::fprintf(stderr, "[FAIL] 写入高度图 EXR：%s\n",
                     error != nullptr ? error : "未知错误");
        if (error != nullptr) {
            FreeEXRErrorMessage(error);
        }
        return {};
    }
    return path;
}

// 4x4 8-bit 灰度 PNG（R = (x+4y)*255/15）
std::filesystem::path writeHeightmapPng(const char* name) {
    static constexpr unsigned char kPng[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
        0x08, 0x00, 0x00, 0x00, 0x00, 0x8c, 0x9a, 0xc1, 0xa2, 0x00, 0x00, 0x00,
        0x1d, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60, 0x10, 0x54, 0x32,
        0x66, 0x70, 0x09, 0x4d, 0x2b, 0x67, 0xe8, 0x98, 0xb9, 0x6a, 0x37, 0xc3,
        0x99, 0xbb, 0xef, 0xfe, 0x03, 0x00, 0x33, 0xe0, 0x07, 0xf9, 0xa8, 0x36,
        0x7f, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42,
        0x60, 0x82};
    const std::filesystem::path path = std::filesystem::temp_directory_path() / uniqueName(name);
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(kPng), sizeof(kPng));
    return stream.good() ? path : std::filesystem::path{};
}

float maxMeshHeight(const std::vector<ow::gfx::TerrainChunkLods>& chunks) {
    float maximum = -std::numeric_limits<float>::infinity();
    for (const auto& chunk : chunks) {
        for (const auto& lod : chunk.lods_) {
            for (const auto& vertex : lod.vertices_) {
                maximum = std::max(maximum, vertex.position_.y);
            }
        }
    }
    return maximum;
}

} // namespace

int main() {
    using namespace ow::gfx;

    const TempFileGuard square_guard(
        writeHeightmapExr(4, 4, "ow_heightmap_square.exr"));
    const TempFileGuard wide_guard(writeHeightmapExr(4, 2, "ow_heightmap_wide.exr"));
    const TempFileGuard png_guard(writeHeightmapPng("ow_heightmap_square.png"));
    const std::filesystem::path& square = square_guard.path();
    const std::filesystem::path& wide = wide_guard.path();
    const std::filesystem::path& png = png_guard.path();
    check(!square.empty() && !wide.empty() && !png.empty(), "生成测试高度图");
    if (square.empty() || wide.empty() || png.empty()) {
        return 1;
    }

    // 1. 基本导入：4x4、size=3（采样间距 1）、scale=2、offset=-1
    {
        HeightmapImportOptions options;
        options.world_size_ = 3.0f;
        options.height_scale_ = 2.0f;
        options.height_offset_ = -1.0f;
        const Terrain terrain = loadTerrainHeightmap(square.string(), options);
        check(terrain.resolution() == 4 && near(terrain.size(), 3.0f), "导入尺寸");
        check(terrain.revision() == 0, "导入后 revision 为 0");
        check(near(terrain.heightAt(-1.5f, -1.5f), -1.0f), "左上角高度");
        check(near(terrain.heightAt(1.5f, 1.5f), 1.0f), "右下角高度");
        check(near(terrain.heightAt(0.0f, 0.0f), 0.0f), "双线性中心高度");
    }

    // 1b. 8-bit PNG 路径
    {
        HeightmapImportOptions options;
        options.world_size_ = 3.0f;
        const Terrain terrain = loadTerrainHeightmap(png.string(), options);
        check(terrain.resolution() == 4, "PNG 导入分辨率");
        check(near(terrain.heightAt(-1.5f, -1.5f), 0.0f), "PNG 左上角");
        check(near(terrain.heightAt(1.5f, 1.5f), 1.0f), "PNG 右下角");
        check(near(terrain.heightAt(0.0f, 0.0f), 0.5f, 0.01f), "PNG 中心");
    }

    // 2. 反转与缩放
    {
        HeightmapImportOptions options;
        options.world_size_ = 3.0f;
        options.invert_ = true;
        const Terrain terrain = loadTerrainHeightmap(square.string(), options);
        check(near(terrain.heightAt(-1.5f, -1.5f), 1.0f), "反转左上角");
        check(near(terrain.heightAt(1.5f, 1.5f), 0.0f), "反转右下角");
    }

    // 3. 上下翻转：默认第 0 行在 z=-size/2
    {
        HeightmapImportOptions options;
        options.world_size_ = 3.0f;
        options.height_scale_ = 2.0f;
        options.height_offset_ = -1.0f;
        options.flip_z_ = true;
        const Terrain terrain = loadTerrainHeightmap(square.string(), options);
        // 原第 3 行、第 0 列：r = 12/15，高度 = 12/15*2-1 = 0.6
        check(near(terrain.heightAt(-1.5f, -1.5f), 0.6f), "flip_z 左上角");
    }

    // 4. 指定分辨率与非正方形拉伸
    {
        HeightmapImportOptions options;
        options.world_size_ = 3.0f;
        options.resolution_ = 2;
        const Terrain terrain = loadTerrainHeightmap(square.string(), options);
        check(terrain.resolution() == 2, "指定输出分辨率");
        check(near(terrain.heightAt(-1.5f, -1.5f), 0.0f), "降采样左上角");
        check(near(terrain.heightAt(1.5f, 1.5f), 1.0f), "降采样右下角");
    }
    {
        HeightmapImportOptions options;
        options.world_size_ = 3.0f;
        const Terrain terrain = loadTerrainHeightmap(wide.string(), options);
        check(terrain.resolution() == 2, "非正方形自动取 min(宽,高)");
        // 4x2 拉伸到 2x2：右下角取源图第 3 列、第 1 行 = 7/7 = 1
        check(near(terrain.heightAt(1.5f, 1.5f), 1.0f), "非正方形右下角");
        check(near(terrain.heightAt(-1.5f, -1.5f), 0.0f), "非正方形左上角");
    }

    // 5. 非法输入
    {
        bool threw = false;
        try {
            HeightmapImportOptions options;
            options.world_size_ = 0.0f;
            (void)loadTerrainHeightmap(square.string(), options);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "非法 world_size 抛异常");

        threw = false;
        try {
            const std::filesystem::path missing =
                std::filesystem::temp_directory_path() / uniqueName("missing_heightmap.png");
            (void)loadTerrainHeightmap(missing.string());
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "缺失文件抛异常");
    }

    // 6. setHeight / applyBrush / revision
    {
        Terrain terrain(5, 10.0f, std::vector<float>(25, 0.0f));
        check(terrain.revision() == 0, "初始 revision");
        terrain.setHeight(2, 2, 5.0f);
        check(near(terrain.heightAt(0.0f, 0.0f), 5.0f) && terrain.revision() == 1,
              "setHeight 修改并递增 revision");
        terrain.setHeight(2, 2, 5.0f);
        check(terrain.revision() == 1, "同值 setHeight 不递增");
        terrain.setHeight(2, 2, std::numeric_limits<float>::quiet_NaN());
        check(terrain.revision() == 1 && near(terrain.heightAt(0.0f, 0.0f), 5.0f),
              "NaN 高度被拒绝");
        terrain.setHeight(99, 0, 1.0f);
        check(terrain.revision() == 1, "越界 setHeight 忽略");

        // 半径 4、delta 2：中心 +2，圆外不变，边缘平滑
        terrain.applyBrush(0.0f, 0.0f, 4.0f, 2.0f);
        check(near(terrain.heightAt(0.0f, 0.0f), 7.0f, 0.01f), "笔刷中心抬升");
        check(near(terrain.heightAt(5.0f, 5.0f), 0.0f), "笔刷半径外不变");
        const float edge = terrain.heightAt(2.5f, 0.0f);
        check(edge > 0.0f && edge < 2.0f, "笔刷边缘平滑衰减");
        check(terrain.revision() >= 2, "笔刷递增 revision");
        check(terrain.normalAt(1.0f, 0.0f).y < 0.999f, "笔刷后法线倾斜");

        const std::uint32_t revision = terrain.revision();
        terrain.applyBrush(100.0f, 100.0f, 1.0f, 5.0f);
        check(terrain.revision() == revision, "范围外笔刷不递增 revision");
        // 超大半径必须覆盖全图，不能触发 float→int 越界或静默跳过
        const std::uint32_t before_huge = terrain.revision();
        terrain.applyBrush(0.0f, 0.0f, 1.0e30f, 1.0f);
        check(terrain.revision() == before_huge + 1, "超大半径递增 revision");
        check(near(terrain.heightAt(5.0f, 5.0f), 1.0f, 0.01f), "超大半径覆盖全图");
        check(near(terrain.heightAt(-5.0f, -5.0f), 1.0f, 0.01f), "超大半径角落");
        const std::uint32_t huge_revision = terrain.revision();
        // 远处小半径不能因夹取误刷边缘
        terrain.applyBrush(1.0e9f, 1.0e9f, 1.0f, 5.0f);
        check(terrain.revision() == huge_revision, "远处小半径笔刷不刷边缘");
        terrain.applyBrush(0.0f, 0.0f, 4.0f, -8.0f);
        check(near(terrain.heightAt(0.0f, 0.0f), 0.0f, 0.01f), "负 delta 下压");

        // 极小地形 + 溢出半径：走 isinf(fr) 分支，权重仍应覆盖全图
        Terrain pathological(5, 0.001f, std::vector<float>(25, 0.0f));
        pathological.applyBrush(0.0f, 0.0f, 1.0e37f, 1.0f);
        check(near(pathological.heightAt(0.0005f, 0.0005f), 1.0f, 0.01f) &&
                  near(pathological.heightAt(0.0f, 0.0f), 1.0f, 0.01f),
              "溢出半径分支覆盖全图");

        // 分块网格按修改后的高度重建
        const std::uint32_t steps[] = {1};
        Terrain flat(5, 10.0f, std::vector<float>(25, 0.0f));
        const float flat_max = maxMeshHeight(flat.buildChunks(1, 4, steps));
        flat.applyBrush(0.0f, 0.0f, 3.0f, 2.0f);
        const float bumped_max = maxMeshHeight(flat.buildChunks(1, 4, steps));
        check(near(flat_max, 0.0f) && bumped_max > 1.0f, "笔刷后分块网格重建");
    }

    if (g_failures == 0) {
        std::printf("[OK] 地形导入与笔刷：EXR/重采样/翻转/编辑/重建\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
