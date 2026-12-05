// RHI cube 纹理自检：6 层上传/视图/读回、cube 面渲染目标创建。
// 运行方式：ctest --test-dir build -R test_cube --output-on-failure

#include <ow/gfx/platform.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

struct Rgba {
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
    std::uint8_t a;
};

const Rgba kFaceColors[6] = {
    {255, 0, 0, 255},   {0, 255, 0, 255},   {0, 0, 255, 255},
    {255, 255, 0, 255}, {0, 255, 255, 255}, {255, 0, 255, 255},
};

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 cube 纹理测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW cube 纹理测试", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        constexpr std::uint32_t kSize = 16;
        constexpr std::size_t kLayerBytes = kSize * kSize * 4;
        std::vector<std::byte> pixels(static_cast<std::size_t>(6) * kLayerBytes);
        for (std::uint32_t face = 0; face < 6; ++face) {
            for (std::size_t texel = 0; texel < kSize * kSize; ++texel) {
                const std::size_t offset = face * kLayerBytes + texel * 4;
                pixels[offset + 0] = static_cast<std::byte>(kFaceColors[face].r);
                pixels[offset + 1] = static_cast<std::byte>(kFaceColors[face].g);
                pixels[offset + 2] = static_cast<std::byte>(kFaceColors[face].b);
                pixels[offset + 3] = static_cast<std::byte>(kFaceColors[face].a);
            }
        }
        ow::rhi::TextureDesc cube_desc{};
        cube_desc.size_ = {kSize, kSize};
        cube_desc.format_ = ow::rhi::TextureFormat::Rgba8Srgb;
        cube_desc.pixels_ = pixels;
        cube_desc.generateMipmaps_ = false;
        cube_desc.cube_ = true;
        const auto cube = device->createTexture(cube_desc);
        check(cube != nullptr, "cube 纹理创建");

        std::vector<std::byte> readback;
        device->readTexture(*cube, readback);
        check(readback.size() == pixels.size(), "cube 读回大小 = 6 层");
        int matched_faces = 0;
        for (std::uint32_t face = 0; face < 6; ++face) {
            // 每层首像素（sRGB 上传/读回同格式，字节应一致或近似）
            const std::size_t offset = face * kLayerBytes;
            const int r = static_cast<int>(readback[offset + 0]);
            const int g = static_cast<int>(readback[offset + 1]);
            const int b = static_cast<int>(readback[offset + 2]);
            const int expected_r = kFaceColors[face].r;
            const int expected_g = kFaceColors[face].g;
            const int expected_b = kFaceColors[face].b;
            if (std::abs(r - expected_r) < 16 && std::abs(g - expected_g) < 16 &&
                std::abs(b - expected_b) < 16) {
                ++matched_faces;
            } else {
                std::fprintf(stderr, "[FAIL] 面 %u 颜色 (%d,%d,%d) 期望 (%d,%d,%d)\n", face,
                             r, g, b, expected_r, expected_g, expected_b);
            }
        }
        check(matched_faces == 6, "cube 六层颜色往返一致");

        // cube 面渲染目标：每面创建成功（层视图）
        int created = 0;
        for (std::uint32_t face = 0; face < 6; ++face) {
            const auto face_target = device->createCubeRenderTargetFace(*cube, face);
            if (face_target != nullptr) {
                ++created;
                if (face_target->size().width_ != kSize ||
                    face_target->size().height_ != kSize) {
                    check(false, "cube 面目标尺寸与纹理一致");
                }
            }
        }
        check(created == 6, "cube 六面渲染目标创建");
        bool rejected = false;
        try {
            (void)device->createCubeRenderTargetFace(*cube, 6);
        } catch (const std::exception&) {
            rejected = true;
        }
        check(rejected, "非法面索引被拒绝");

        if (g_failures == 0) {
            std::printf("[OK] cube 纹理：6 层上传/读回一致，6 面渲染目标创建\n");
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
