// 环境贴图实现：HDR 解码 + 等距柱状 irradiance 卷积。

#include "ow/gfx/environment.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include <stb_image.h>

#include "ow/log.hpp"

namespace ow::gfx {
namespace {

constexpr float PI = 3.14159265358979323846f;

std::shared_ptr<Texture> createFloatTexture(rhi::Device& device, std::uint32_t width,
                                            std::uint32_t height,
                                            const std::vector<float>& rgba) {
    rhi::TextureDesc desc{};
    desc.size_ = {width, height};
    desc.format_ = rhi::TextureFormat::Rgba32Float;
    desc.pixels_ = std::as_bytes(std::span<const float>(rgba.data(), rgba.size()));
    desc.generateMipmaps_ = true;
    return std::make_shared<Texture>(device.createTexture(desc));
}

// 等距柱状双线性采样（u 环绕，v 夹紧）；数据行优先、v=0 顶部
glm::vec3 sampleEquirect(const std::vector<float>& rgba, int width, int height,
                         const glm::vec3& direction) {
    const float u = std::atan2(direction.z, direction.x) * (0.5f / PI) + 0.5f;
    const float v = std::acos(std::clamp(direction.y, -1.0f, 1.0f)) / PI;
    const float wrapped_u = u - std::floor(u);
    const float clamped_v = std::clamp(v, 0.0f, 1.0f);
    const float fx = wrapped_u * static_cast<float>(width) - 0.5f;
    const float fy = clamped_v * static_cast<float>(height) - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const auto fetch = [&](int x, int y) {
        const int wrapped_x = ((x % width) + width) % width;
        const int clamped_y = std::clamp(y, 0, height - 1);
        const std::size_t index =
            (static_cast<std::size_t>(clamped_y) * static_cast<std::size_t>(width) +
             static_cast<std::size_t>(wrapped_x)) *
            4U;
        return glm::vec3(rgba[index], rgba[index + 1], rgba[index + 2]);
    };
    const glm::vec3 c00 = fetch(x0, y0);
    const glm::vec3 c10 = fetch(x0 + 1, y0);
    const glm::vec3 c01 = fetch(x0, y0 + 1);
    const glm::vec3 c11 = fetch(x0 + 1, y0 + 1);
    return glm::mix(glm::mix(c00, c10, tx), glm::mix(c01, c11, tx), ty);
}

// 余弦加权半球积分：结果 ≈ (1/π)∫L cosθ dω（shader 中 albedo * irradiance）
std::shared_ptr<Texture> buildIrradiance(rhi::Device& device, const std::vector<float>& radiance,
                                         int width, int height) {
    constexpr int IRRADIANCE_WIDTH = 64;
    constexpr int IRRADIANCE_HEIGHT = 32;
    constexpr int SAMPLES = 8;  // 8x8 cosine-weighted samples / texel
    std::vector<float> irradiance(static_cast<std::size_t>(IRRADIANCE_WIDTH) *
                                      static_cast<std::size_t>(IRRADIANCE_HEIGHT) * 4U,
                                  1.0f);
    for (int y = 0; y < IRRADIANCE_HEIGHT; ++y) {
        const float theta = (static_cast<float>(y) + 0.5f) /
                            static_cast<float>(IRRADIANCE_HEIGHT) * PI;
        for (int x = 0; x < IRRADIANCE_WIDTH; ++x) {
            const float phi = ((static_cast<float>(x) + 0.5f) /
                               static_cast<float>(IRRADIANCE_WIDTH) * 2.0f - 1.0f) * PI;
            const glm::vec3 normal{std::sin(theta) * std::cos(phi), std::cos(theta),
                                   std::sin(theta) * std::sin(phi)};
            const glm::vec3 up = std::abs(normal.y) < 0.999f ? glm::vec3{0, 1, 0}
                                                             : glm::vec3{0, 0, 1};
            const glm::vec3 tangent = glm::normalize(glm::cross(up, normal));
            const glm::vec3 bitangent = glm::cross(normal, tangent);

            glm::vec3 sum{0.0f};
            for (int sy = 0; sy < SAMPLES; ++sy) {
                for (int sx = 0; sx < SAMPLES; ++sx) {
                    const float u1 = (static_cast<float>(sx) + 0.5f) / SAMPLES;
                    const float u2 = (static_cast<float>(sy) + 0.5f) / SAMPLES;
                    const float radius = std::sqrt(u1);
                    const float sample_phi = 2.0f * PI * u2;
                    const glm::vec3 local{radius * std::cos(sample_phi),
                                          std::sqrt(std::max(1.0f - u1, 0.0f)),
                                          radius * std::sin(sample_phi)};
                    const glm::vec3 direction =
                        glm::normalize(tangent * local.x + normal * local.y + bitangent * local.z);
                    sum += sampleEquirect(radiance, width, height, direction);
                }
            }
            const glm::vec3 average = sum / static_cast<float>(SAMPLES * SAMPLES);
            const std::size_t index =
                (static_cast<std::size_t>(y) * IRRADIANCE_WIDTH + static_cast<std::size_t>(x)) *
                4U;
            irradiance[index] = average.r;
            irradiance[index + 1] = average.g;
            irradiance[index + 2] = average.b;
        }
    }
    return createFloatTexture(device, IRRADIANCE_WIDTH, IRRADIANCE_HEIGHT, irradiance);
}

std::shared_ptr<Environment> buildFromRadiance(rhi::Device& device, std::vector<float> radiance,
                                               int width, int height) {
    auto radiance_texture = createFloatTexture(
        device, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), radiance);
    auto irradiance_texture = buildIrradiance(device, radiance, width, height);
    return std::make_shared<Environment>(std::move(radiance_texture),
                                         std::move(irradiance_texture));
}

} // namespace

std::shared_ptr<Environment> Environment::load(rhi::Device& device, std::string_view hdr_path) {
    int width = 0;
    int height = 0;
    int channels = 0;
    float* pixels = stbi_loadf(std::string(hdr_path).c_str(), &width, &height, &channels, 3);
    if (pixels == nullptr) {
        throw std::runtime_error(
            std::format("HDR 加载失败：{}（{}）", hdr_path, stbi_failure_reason()));
    }
    std::vector<float> rgba(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U,
                            1.0f);
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
         ++i) {
        rgba[i * 4 + 0] = pixels[i * 3 + 0];
        rgba[i * 4 + 1] = pixels[i * 3 + 1];
        rgba[i * 4 + 2] = pixels[i * 3 + 2];
    }
    stbi_image_free(pixels);
    OW_LOG_INFO("HDR 环境已加载：{}（{}x{}）", hdr_path, width, height);
    return buildFromRadiance(device, std::move(rgba), width, height);
}

std::shared_ptr<Environment> Environment::createDefault(rhi::Device& device) {
    constexpr int WIDTH = 64;
    constexpr int HEIGHT = 32;
    std::vector<float> radiance(static_cast<std::size_t>(WIDTH) * HEIGHT * 4U, 1.0f);
    const glm::vec3 sun_direction = glm::normalize(glm::vec3{-0.35f, 0.9f, 0.35f});
    for (int y = 0; y < HEIGHT; ++y) {
        const float theta = (static_cast<float>(y) + 0.5f) / HEIGHT * PI;
        for (int x = 0; x < WIDTH; ++x) {
            const float phi = ((static_cast<float>(x) + 0.5f) / WIDTH * 2.0f - 1.0f) * PI;
            const glm::vec3 direction{std::sin(theta) * std::cos(phi), std::cos(theta),
                                      std::sin(theta) * std::sin(phi)};
            glm::vec3 color{0.06f, 0.08f, 0.12f};
            if (direction.y >= 0.0f) {
                const float horizon = std::pow(1.0f - direction.y, 2.0f);
                color = glm::mix(glm::vec3{0.35f, 0.5f, 0.75f},
                                 glm::vec3{0.9f, 0.75f, 0.55f}, horizon * 0.6f);
            } else {
                color = glm::mix(glm::vec3{0.09f, 0.10f, 0.12f},
                                 glm::vec3{0.2f, 0.18f, 0.15f}, -direction.y);
            }
            const float sun = std::pow(std::max(glm::dot(direction, sun_direction), 0.0f), 256.0f);
            color += glm::vec3{8.0f, 7.0f, 5.5f} * sun;
            const std::size_t index =
                (static_cast<std::size_t>(y) * WIDTH + static_cast<std::size_t>(x)) * 4U;
            radiance[index] = color.r;
            radiance[index + 1] = color.g;
            radiance[index + 2] = color.b;
        }
    }
    return buildFromRadiance(device, std::move(radiance), WIDTH, HEIGHT);
}

} // namespace ow::gfx
