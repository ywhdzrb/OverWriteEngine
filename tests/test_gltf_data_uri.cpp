// glTF data URI 测试：内嵌 base64 贴图与 buffer 的 .gltf 必须完整加载。
// 纯 CPU 测试，不创建窗口。

#include <ow/gfx/mesh_loader.hpp>

#include <cstddef>
#include <cstdio>
#include <exception>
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
    } else {
        std::printf("[OK] %s\n", what);
    }
}

int pixel(const ow::gfx::ModelImage& image, int x, int y, int channel) {
    const std::size_t index =
        (static_cast<std::size_t>(y) * image.width_ + x) * 4 + channel;
    return std::to_integer<int>(image.pixels_[index]);
}

} // namespace

int main() {
    try {
        const std::vector<ow::gfx::SubMeshData> parts =
            ow::gfx::loadModelParts(OW_ASSET_DIR "/data_uri_plane.gltf");
        check(parts.size() == 1, "加载 1 个子网格");
        if (parts.size() != 1) {
            return 1;
        }
        check(parts.front().geometry_.vertices_.size() == 4, "data URI buffer 顶点数");
        check(parts.front().geometry_.indices_.size() == 6, "data URI buffer 索引数");

        const ow::gfx::ModelMaterial& material = parts.front().material_;
        check(material.albedo_image_ != nullptr, "data URI baseColor 贴图已加载");
        if (material.albedo_image_ == nullptr) {
            return 1;
        }
        const ow::gfx::ModelImage& image = *material.albedo_image_;
        check(image.width_ == 2 && image.height_ == 2, "贴图尺寸 2x2");
        check(pixel(image, 0, 0, 0) == 255 && pixel(image, 0, 0, 1) == 0 &&
                  pixel(image, 0, 0, 2) == 0,
              "左上像素为红色");
        check(pixel(image, 1, 0, 1) == 255 && pixel(image, 1, 0, 0) == 0,
              "右上像素为绿色");
        check(pixel(image, 0, 1, 2) == 255 && pixel(image, 0, 1, 0) == 0,
              "左下像素为蓝色");
        check(pixel(image, 1, 1, 0) == 255 && pixel(image, 1, 1, 1) == 255 &&
                  pixel(image, 1, 1, 2) == 255,
              "右下像素为白色");

        if (g_failures == 0) {
            std::printf("[OK] data URI 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[FAIL] glTF data URI 加载异常：%s\n", error.what());
        return 1;
    }
}
