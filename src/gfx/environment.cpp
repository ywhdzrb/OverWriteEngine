// 环境贴图实现：HDR 解码 + 等距柱状 irradiance 卷积。

#include "ow/gfx/environment.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
    desc.anisotropy_ = 8.0f;
    desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
    desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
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

// 环境贴图尺寸上限：8K HDR 的 float RGBA 单张约 682MB，超过 4K 直接 box 降采样
constexpr int kEnvironmentMaxDimension = 4096;

void downscaleRadiance(std::vector<float>& rgba, int& width, int& height) {
    if (std::max(width, height) <= kEnvironmentMaxDimension) {
        return;
    }
    const float scale = static_cast<float>(kEnvironmentMaxDimension) /
                        static_cast<float>(std::max(width, height));
    const int target_width = std::max(1, static_cast<int>(width * scale));
    const int target_height = std::max(1, static_cast<int>(height * scale));
    std::vector<float> output(static_cast<std::size_t>(target_width) *
                                  static_cast<std::size_t>(target_height) * 4U,
                              1.0f);
    for (int y = 0; y < target_height; ++y) {
        const int source_y0 = y * height / target_height;
        const int source_y1 = std::max(source_y0 + 1, (y + 1) * height / target_height);
        for (int x = 0; x < target_width; ++x) {
            const int source_x0 = x * width / target_width;
            const int source_x1 = std::max(source_x0 + 1, (x + 1) * width / target_width);
            double sum[4] = {0.0, 0.0, 0.0, 0.0};
            int count = 0;
            for (int sy = source_y0; sy < source_y1; ++sy) {
                for (int sx = source_x0; sx < source_x1; ++sx) {
                    const std::size_t index =
                        (static_cast<std::size_t>(sy) * width + sx) * 4U;
                    for (int channel = 0; channel < 4; ++channel) {
                        sum[channel] += rgba[index + channel];
                    }
                    ++count;
                }
            }
            const std::size_t target =
                (static_cast<std::size_t>(y) * target_width + x) * 4U;
            for (int channel = 0; channel < 4; ++channel) {
                output[target + channel] =
                    static_cast<float>(sum[channel] / std::max(count, 1));
            }
        }
    }
    rgba = std::move(output);
    width = target_width;
    height = target_height;
}

constexpr int kPrefilteredWidth = 256;
constexpr int kPrefilteredHeight = 128;
constexpr int kPrefilteredLevels = 6;
constexpr int kPrefilteredSamples = 32;

float radicalInverse(std::uint32_t bits) {
    bits = (bits << 16U) | (bits >> 16U);
    bits = ((bits & 0x55555555U) << 1U) | ((bits & 0xAAAAAAAAU) >> 1U);
    bits = ((bits & 0x33333333U) << 2U) | ((bits & 0xCCCCCCCCU) >> 2U);
    bits = ((bits & 0x0F0F0F0FU) << 4U) | ((bits & 0xF0F0F0F0U) >> 4U);
    bits = ((bits & 0x00FF00FFU) << 8U) | ((bits & 0xFF00FF00U) >> 8U);
    return static_cast<float>(bits) * 2.3283064365386963e-10f;
}

glm::vec2 hammersley(std::uint32_t index, std::uint32_t count) {
    return {static_cast<float>(index) / static_cast<float>(count), radicalInverse(index)};
}

glm::vec3 importanceSampleGgx(glm::vec2 xi, glm::vec3 normal, float roughness) {
    const float a = roughness * roughness;
    const float phi = 2.0f * PI * xi.x;
    const float cos_theta =
        std::sqrt((1.0f - xi.y) / (1.0f + (a * a - 1.0f) * xi.y));
    const float sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    const glm::vec3 half_vector{sin_theta * std::cos(phi), sin_theta * std::sin(phi),
                                cos_theta};
    const glm::vec3 up =
        std::abs(normal.y) < 0.999f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 tangent = glm::normalize(glm::cross(up, normal));
    const glm::vec3 bitangent = glm::cross(normal, tangent);
    return glm::normalize(tangent * half_vector.x + bitangent * half_vector.y +
                          normal * half_vector.z);
}

glm::vec3 prefilterDirection(const std::vector<float>& radiance, int width, int height,
                             glm::vec3 direction, float roughness) {
    if (roughness < 1e-3f) {
        return sampleEquirect(radiance, width, height, direction);
    }
    const glm::vec3 normal = direction;
    const glm::vec3 view = normal;
    glm::vec3 sum{0.0f};
    float weight = 0.0f;
    for (std::uint32_t sample = 0; sample < kPrefilteredSamples; ++sample) {
        const glm::vec3 half_vector =
            importanceSampleGgx(hammersley(sample, kPrefilteredSamples), normal, roughness);
        const glm::vec3 light =
            glm::normalize(2.0f * glm::dot(view, half_vector) * half_vector - view);
        const float ndotl = std::max(glm::dot(normal, light), 0.0f);
        if (ndotl > 0.0f) {
            sum += sampleEquirect(radiance, width, height, light) * ndotl;
            weight += ndotl;
        }
    }
    return weight > 0.0f ? sum / weight : sampleEquirect(radiance, width, height, direction);
}

// 6 级粗糙度预过滤，竖向打包成一张 256x(128*6) 的图集。
// 着色器按 roughness 选相邻两级并线性混合，采样器 v 用 clamp 防止跨级。
std::shared_ptr<Texture> buildPrefiltered(rhi::Device& device,
                                          const std::vector<float>& radiance, int width,
                                          int height) {
    const int atlas_height = kPrefilteredHeight * kPrefilteredLevels;
    std::vector<float> atlas(static_cast<std::size_t>(kPrefilteredWidth) *
                                 static_cast<std::size_t>(atlas_height) * 4U,
                             1.0f);
    for (int level = 0; level < kPrefilteredLevels; ++level) {
        const float roughness =
            static_cast<float>(level) / static_cast<float>(kPrefilteredLevels - 1);
        for (int y = 0; y < kPrefilteredHeight; ++y) {
            const float theta =
                (static_cast<float>(y) + 0.5f) / static_cast<float>(kPrefilteredHeight) * PI;
            for (int x = 0; x < kPrefilteredWidth; ++x) {
                const float phi =
                    ((static_cast<float>(x) + 0.5f) /
                         static_cast<float>(kPrefilteredWidth) * 2.0f -
                     1.0f) *
                    PI;
                const glm::vec3 direction{std::sin(theta) * std::cos(phi), std::cos(theta),
                                          std::sin(theta) * std::sin(phi)};
                const glm::vec3 color =
                    prefilterDirection(radiance, width, height, direction, roughness);
                const std::size_t index =
                    (static_cast<std::size_t>(level * kPrefilteredHeight + y) *
                         static_cast<std::size_t>(kPrefilteredWidth) +
                     static_cast<std::size_t>(x)) *
                    4U;
                atlas[index] = color.r;
                atlas[index + 1] = color.g;
                atlas[index + 2] = color.b;
            }
        }
    }
    rhi::TextureDesc desc{};
    desc.size_ = {kPrefilteredWidth, static_cast<std::uint32_t>(atlas_height)};
    desc.format_ = rhi::TextureFormat::Rgba32Float;
    desc.pixels_ = std::as_bytes(std::span<const float>(atlas.data(), atlas.size()));
    desc.generateMipmaps_ = false;
    desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
    desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
    desc.anisotropy_ = 4.0f;
    return std::make_shared<Texture>(device.createTexture(desc));
}

struct EnvironmentStats {
    glm::vec3 sun_direction_{0.0f, 1.0f, 0.0f};
    glm::vec3 sun_color_{1.0f};
    float sun_intensity_ = 0.0f;
    float average_luminance_ = 0.18f;
};

// 扫描 HDR：按立体角加权求平均亮度；取最亮 15% 阈值的像素估计太阳方向/颜色。
// 返回的太阳颜色按最大分量归一化，强度单独给出，便于 setSunColor(color, intensity)。
EnvironmentStats analyzeRadiance(const std::vector<float>& rgba, int width, int height) {
    EnvironmentStats stats;
    double weighted_luminance = 0.0;
    double weight_sum = 0.0;
    float max_luminance = 0.0f;
    glm::vec3 max_color{1.0f};
    glm::vec3 max_direction{0.0f, 1.0f, 0.0f};
    for (int y = 0; y < height; ++y) {
        const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * PI;
        const float sin_theta = std::sin(theta);
        for (int x = 0; x < width; ++x) {
            const float phi =
                ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) * 2.0f - 1.0f) * PI;
            const glm::vec3 direction{std::sin(theta) * std::cos(phi), std::cos(theta),
                                      std::sin(theta) * std::sin(phi)};
            const std::size_t index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)) *
                4U;
            const glm::vec3 color{rgba[index], rgba[index + 1], rgba[index + 2]};
            const float luminance = glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
            weighted_luminance += static_cast<double>(luminance) * sin_theta;
            weight_sum += sin_theta;
            if (luminance > max_luminance) {
                max_luminance = luminance;
                max_color = color;
                max_direction = direction;
            }
        }
    }
    stats.average_luminance_ = weight_sum > 0.0
                                   ? static_cast<float>(weighted_luminance / weight_sum)
                                   : 0.18f;
    if (max_luminance <= 1.0f || max_luminance < stats.average_luminance_ * 3.0f) {
        return stats;  // 没有明显主光源（阴天/室内），交给调用方手动设置
    }

    // 在太阳/主光附近取加权平均，避免单个噪点决定方向
    const float threshold = max_luminance * 0.85f;
    glm::vec3 direction_sum{0.0f};
    glm::vec3 color_sum{0.0f};
    double color_weight = 0.0;
    for (int y = 0; y < height; ++y) {
        const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * PI;
        for (int x = 0; x < width; ++x) {
            const float phi =
                ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) * 2.0f - 1.0f) * PI;
            const glm::vec3 direction{std::sin(theta) * std::cos(phi), std::cos(theta),
                                      std::sin(theta) * std::sin(phi)};
            if (direction.y < -0.02f) {
                continue;
            }
            const std::size_t index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)) *
                4U;
            const glm::vec3 color{rgba[index], rgba[index + 1], rgba[index + 2]};
            const float luminance = glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
            if (luminance < threshold) {
                continue;
            }
            direction_sum += direction * luminance;
            color_sum += color * luminance;
            color_weight += luminance;
        }
    }
    if (color_weight > 0.0 && glm::length(direction_sum) > 1e-5f) {
        stats.sun_direction_ = glm::normalize(direction_sum);
        const glm::vec3 average_color = color_sum / static_cast<float>(color_weight);
        const float peak = std::max({average_color.r, average_color.g, average_color.b});
        stats.sun_color_ = peak > 1e-6f ? average_color / peak : glm::vec3(1.0f);
    } else {
        stats.sun_direction_ = max_direction;
        const float peak = std::max({max_color.r, max_color.g, max_color.b});
        stats.sun_color_ = peak > 1e-6f ? max_color / peak : glm::vec3(1.0f);
    }
    stats.sun_intensity_ = max_luminance;
    return stats;
}

std::shared_ptr<Environment> buildFromRadiance(rhi::Device& device, std::vector<float> radiance,
                                               int width, int height) {
    downscaleRadiance(radiance, width, height);
    const EnvironmentStats stats = analyzeRadiance(radiance, width, height);
    auto radiance_texture = createFloatTexture(
        device, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), radiance);
    auto irradiance_texture = buildIrradiance(device, radiance, width, height);
    auto prefiltered_texture = buildPrefiltered(device, radiance, width, height);
    return std::make_shared<Environment>(std::move(radiance_texture),
                                         std::move(irradiance_texture),
                                         std::move(prefiltered_texture),
                                         stats.sun_direction_, stats.sun_color_,
                                         stats.sun_intensity_, stats.average_luminance_);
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

float Environment::recommendedExposure() const noexcept {
    // 中间灰 0.18；结果单位是曝光档数
    return std::log2(0.18f / std::max(average_luminance_, 1e-4f));
}

} // namespace ow::gfx
