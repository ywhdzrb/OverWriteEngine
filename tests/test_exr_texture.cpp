// EXR 解码测试：生成 [-1,1] 切线空间法线 EXR，验证 half 解码、
// 法线 [0,1] 编码与 half<->float 往返。纯 CPU，不创建窗口。

#define TINYEXR_USE_MINIZ 0
#include <tinyexr.h>

#include <ow/gfx/image_decode.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool approx(float value, float expected, float tolerance) {
    return std::abs(value - expected) <= tolerance;
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream),
                       std::istreambuf_iterator<char>());
}

} // namespace

int main() {
    constexpr int kWidth = 4;
    constexpr int kHeight = 4;
    std::vector<float> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4U);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const float angle = static_cast<float>(x + y * kWidth) * 0.7f;
            const float nx = std::cos(angle);
            const float ny = std::sin(angle);
            const float nz = 0.8f;
            const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
            const std::size_t index =
                (static_cast<std::size_t>(y) * kWidth + x) * 4U;
            pixels[index] = nx / length;
            pixels[index + 1] = ny / length;
            pixels[index + 2] = nz / length;
            pixels[index + 3] = 1.0f;
        }
    }

    const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "ow_exr_normal_test.exr";
    const char* error = nullptr;
    const int save_result =
        SaveEXR(pixels.data(), kWidth, kHeight, 4, 1, path.string().c_str(), &error);
    if (save_result != TINYEXR_SUCCESS) {
        std::fprintf(stderr, "[FAIL] 写入测试 EXR：%s\n",
                     error != nullptr ? error : "未知错误");
        if (error != nullptr) {
            FreeEXRErrorMessage(error);
        }
        return 1;
    }

    const auto raw = ow::gfx::loadImageFile(path.string(), false);
    check(raw != nullptr, "EXR 解码返回图像");
    if (raw != nullptr) {
        check(raw->format_ == ow::gfx::ModelImageFormat::Rgba16Float, "EXR 格式为 Rgba16Float");
        check(raw->width_ == kWidth && raw->height_ == kHeight, "EXR 尺寸正确");
        const auto pixel = ow::gfx::imagePixelFloat(*raw, 1, 0);
        check(approx(pixel[0], pixels[4], 0.01f), "EXR 负法线保留原始值");
        check(approx(pixel[3], 1.0f, 0.01f), "EXR alpha 保留");
    }

    const auto encoded = ow::gfx::loadImageFile(path.string(), true);
    check(encoded != nullptr, "EXR 法线解码返回图像");
    if (encoded != nullptr && raw != nullptr) {
        const auto raw_pixel = ow::gfx::imagePixelFloat(*raw, 1, 0);
        const auto encoded_pixel = ow::gfx::imagePixelFloat(*encoded, 1, 0);
        check(approx(encoded_pixel[0], raw_pixel[0] * 0.5f + 0.5f, 0.01f),
              "法线 X 映射到 [0,1]");
        check(approx(encoded_pixel[1], raw_pixel[1] * 0.5f + 0.5f, 0.01f),
              "法线 Y 映射到 [0,1]");
        check(approx(encoded_pixel[2], raw_pixel[2] * 0.5f + 0.5f, 0.01f),
              "法线 Z 映射到 [0,1]");
        const auto byte_pixel = ow::gfx::imagePixel8(*encoded, 1, 0);
        // uint8 天然在 0..255：校验量化值是否贴近期望，而不是恒真范围
        const int expected_byte = static_cast<int>(
            std::clamp(raw_pixel[0] * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
        check(std::abs(static_cast<int>(byte_pixel[0]) - expected_byte) <= 1,
              "量化到 8-bit 数值正确");
    }

    check(approx(ow::gfx::halfToFloat(ow::gfx::floatToHalf(0.5f)), 0.5f, 1e-3f),
          "half 往返 0.5");
    check(approx(ow::gfx::halfToFloat(ow::gfx::floatToHalf(-1.0f)), -1.0f, 1e-3f),
          "half 往返 -1");

    // 端到端：glTF 材质把 normal 指向 EXR，验证模型加载路径与法线编码
    const std::filesystem::path scene_dir =
        std::filesystem::temp_directory_path() / "ow_exr_scene";
    std::error_code fs_error;
    std::filesystem::remove_all(scene_dir, fs_error);
    std::filesystem::create_directories(scene_dir, fs_error);
    const std::filesystem::path asset_dir = OW_ASSET_DIR;
    std::string gltf = readText(asset_dir / "material_maps_plane.gltf");
    const std::string normal_uri = "\"uri\": \"material_normal.png\"";
    check(gltf.find(normal_uri) != std::string::npos, "glTF 含法线贴图 URI");
    if (gltf.find(normal_uri) != std::string::npos) {
        gltf.replace(gltf.find(normal_uri), normal_uri.size(), "\"uri\": \"normal.exr\"");
    }
    {
        std::ofstream output(scene_dir / "plane.gltf", std::ios::binary);
        output << gltf;
    }
    for (const char* name :
         {"material_maps_plane.bin", "material_albedo.png", "material_orm.png",
          "material_occlusion.png", "material_emissive.png"}) {
        std::filesystem::copy_file(asset_dir / name, scene_dir / name,
                                   std::filesystem::copy_options::overwrite_existing);
    }
    std::filesystem::copy_file(path, scene_dir / "normal.exr",
                               std::filesystem::copy_options::overwrite_existing);
    const auto parts = ow::gfx::loadModelParts((scene_dir / "plane.gltf").string());
    check(!parts.empty(), "glTF 加载出子网格");
    if (!parts.empty()) {
        const auto& normal = parts.front().material_.normal_image_;
        check(normal != nullptr, "glTF EXR 法线已加载");
        if (normal != nullptr) {
            check(normal->format_ == ow::gfx::ModelImageFormat::Rgba16Float,
                  "glTF EXR 法线为 Rgba16Float");
            const auto pixel = ow::gfx::imagePixelFloat(*normal, 1, 0);
            check(pixel[0] >= 0.0f && pixel[0] <= 1.0f,
                  "glTF EXR 法线已编码到 [0,1]");
        }
    }
    std::filesystem::remove_all(scene_dir, fs_error);
    std::filesystem::remove(path, fs_error);

    if (g_failures == 0) {
        std::printf("[OK] EXR 法线：Rgba16Float、[-1,1]→[0,1]、half 往返、glTF 加载\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项\n", g_failures);
    return 1;
}
