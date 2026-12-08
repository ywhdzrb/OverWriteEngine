// 独立最小阴影诊断：单平面 + 单立方体，直接使用 RHI 单级全图阴影管线。
// 目的：定位"默认太阳方向下阴影失效"的根因。
// 流程：阴影 pass 渲染到深度图 → 读回深度图 → CPU 用同一矩阵重投影世界点
//       计算 uv/深度 → 对比正常行号与翻转行号的深度值，判断渲染与采样的 Y 方向。
// 无显示环境时跳过。
// 运行方式：ctest --test-dir build -R test_shadow_min --output-on-failure

#include <ow/gfx/camera.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/shadow_cascade.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <fstream>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

// 与 shader 的 FrameUniforms 一致（416B）
struct ShadowFrameUniforms {
    glm::mat4 view_projection_{1.0f};
    glm::vec4 camera_position_{0.0f};
    glm::vec4 sun_direction_{0.0f};
    glm::vec4 sun_color_{1.0f};
    glm::vec4 ambient_color_{0.2f};
    std::array<glm::mat4, 4> light_view_projections_{};
    glm::vec4 shadow_params_{1.0f, 0.0015f, 1.0f / 1024.0f, 1.0f};
    glm::vec4 cascade_splits_{1e9f, 1e9f, 1e9f, 1e9f};
};
static_assert(sizeof(ShadowFrameUniforms) == 416, "帧 UBO 布局必须与 shader 一致");

struct ShadowPush {
    glm::mat4 light_view_projection_;
    glm::mat4 model_;
};
static_assert(sizeof(ShadowPush) == 128);

struct MainPush {
    glm::mat4 model_;
    glm::vec4 base_color_{1.0f};
    glm::vec4 params0_{0.0f};
    glm::vec4 params1_{0.0f};
    glm::vec4 params2_{0.0f};
};
static_assert(sizeof(MainPush) == 128);

std::vector<std::byte> readBinaryFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error("无法打开着色器：" + path);
    }
    const auto size = static_cast<std::size_t>(file.tellg());
    file.seekg(0);
    std::vector<std::byte> data(size);
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过最小阴影诊断\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW 最小阴影诊断", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        constexpr std::uint32_t kSize = 1024;
        const auto cube = ow::gfx::Mesh::createCube(*device);
        const auto plane = ow::gfx::Mesh::createPlane(*device, 12.0f);

        ow::rhi::RenderTargetDesc shadow_desc{};
        shadow_desc.size_ = {kSize, kSize};
        shadow_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto shadow_target = device->createRenderTarget(shadow_desc);

        ow::rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {kSize, kSize};
        color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Unorm;
        const auto color_target = device->createRenderTarget(color_desc);

        ow::rhi::RenderTargetDesc main_depth_desc{};
        main_depth_desc.size_ = {kSize, kSize};
        main_depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto main_depth = device->createRenderTarget(main_depth_desc);

        // 帧 UBO（416B 动态）
        ShadowFrameUniforms uniforms{};
        ow::rhi::BufferDesc frame_desc{};
        frame_desc.usage_ = ow::rhi::BufferUsage::Uniform;
        frame_desc.data_ = std::as_bytes(std::span(&uniforms, 1));
        frame_desc.dynamic_ = true;
        const auto frame_ubo = device->createBuffer(frame_desc);

        // 管线
        const std::vector<std::byte> shadow_vert =
            readBinaryFile(std::string(OW_SHADER_DIR) + "/shadow.vert.spv");
        const std::vector<std::byte> shadow_frag =
            readBinaryFile(std::string(OW_SHADER_DIR) + "/shadow.frag.spv");
        const std::vector<std::byte> main_vert =
            readBinaryFile(std::string(OW_SHADER_DIR) + "/object.vert.spv");
        const std::vector<std::byte> debug_frag =
            readBinaryFile(std::string(OW_SHADER_DIR) + "/shadow_debug.frag.spv");

        const ow::rhi::VertexAttribute shadow_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(ow::gfx::Vertex, position_)),
             .componentCount_ = 3},
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(ow::gfx::Vertex, uv_)),
             .componentCount_ = 2},
        };
        ow::rhi::PipelineDesc shadow_pipeline_desc{};
        shadow_pipeline_desc.vertexShader_ = shadow_vert;
        shadow_pipeline_desc.fragmentShader_ = shadow_frag;
        shadow_pipeline_desc.vertexLayout_ = {.stride_ = sizeof(ow::gfx::Vertex),
                                              .attributes_ = shadow_attributes};
        shadow_pipeline_desc.depthTest_ = true;
        shadow_pipeline_desc.depthWrite_ = true;
        shadow_pipeline_desc.cullBack_ = false;
        shadow_pipeline_desc.pushConstantSize_ = sizeof(ShadowPush);
        shadow_pipeline_desc.texture_ = true;  // shadow.frag 做 alpha test
        shadow_pipeline_desc.color_attachment_ = false;
        shadow_pipeline_desc.sample_count_ = 1;
        const auto shadow_pipeline = device->createPipeline(shadow_pipeline_desc);
        // 测试场景没有 alpha 材质：绑定白纹理，alpha test 永不裁剪
        const auto shadow_white =
            ow::gfx::Texture::createSolid(*device, glm::vec4(1.0f), false);
        const auto shadow_cutoff =
            ow::gfx::Texture::createSolid(*device, glm::vec4(0.5f), false);

        const ow::rhi::VertexAttribute main_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(ow::gfx::Vertex, position_)),
             .componentCount_ = 3},
            {.location_ = 1,
             .offset_ = static_cast<std::uint32_t>(offsetof(ow::gfx::Vertex, normal_)),
             .componentCount_ = 3},
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(ow::gfx::Vertex, uv_)),
             .componentCount_ = 2},
            {.location_ = 3,
             .offset_ = static_cast<std::uint32_t>(offsetof(ow::gfx::Vertex, color_)),
             .componentCount_ = 3},
        };
        ow::rhi::PipelineDesc main_pipeline_desc{};
        main_pipeline_desc.vertexShader_ = main_vert;
        main_pipeline_desc.fragmentShader_ = debug_frag;
        main_pipeline_desc.vertexLayout_ = {.stride_ = sizeof(ow::gfx::Vertex),
                                            .attributes_ = main_attributes};
        main_pipeline_desc.depthTest_ = true;
        main_pipeline_desc.depthWrite_ = true;
        main_pipeline_desc.cullBack_ = false;
        main_pipeline_desc.pushConstantSize_ = sizeof(MainPush);
        main_pipeline_desc.uniformBuffer_ = true;
        main_pipeline_desc.texture_ = true;
        main_pipeline_desc.color_format_ = ow::rhi::RenderTargetFormat::Bgra8Unorm;
        const auto main_pipeline = device->createPipeline(main_pipeline_desc);

        // 场景
        const glm::mat4 plane_model(1.0f);
        const glm::mat4 cube_model =
            glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::vec3 eye(4.0f, 5.0f, 6.0f);
        const glm::vec3 target(0.0f, 0.5f, 0.0f);
        const glm::vec3 forward = glm::normalize(target - eye);
        const glm::mat4 view = glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f));
        glm::mat4 projection = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 100.0f);
        projection[1][1] *= -1.0f;  // 与引擎相机一致（OpenGL NDC → Vulkan Y 向下）
        const glm::mat4 view_projection = projection * view;

        int failures = 0;
        const glm::vec3 directions[] = {glm::normalize(glm::vec3(-0.35f, 0.85f, 0.4f)),
                                        glm::normalize(glm::vec3(-0.45f, 0.9f, 0.3f))};
        for (const glm::vec3& sun_direction : directions) {
            const ow::gfx::FrustumCorners corners = ow::gfx::computeFrustumCorners(
                eye, forward, glm::vec3(0.0f, 1.0f, 0.0f), glm::radians(45.0f), 1.0f, 0.1f,
                100.0f);
            const glm::mat4 light_vp = ow::gfx::makeLightOrthoSnapped(corners, sun_direction, kSize);

            uniforms.view_projection_ = view_projection;
            uniforms.camera_position_ = glm::vec4(eye, 1.0f);
            uniforms.sun_direction_ = glm::vec4(sun_direction, 1.0f);
            uniforms.light_view_projections_[0] = light_vp;
            frame_ubo->update(std::as_bytes(std::span(&uniforms, 1)));

            device->beginFrame();
            ow::rhi::RenderPassDesc shadow_pass{};
            shadow_pass.depth_target_ = shadow_target.get();
            shadow_pass.clear_depth_ = true;
            device->commandList().beginPass(shadow_pass);
            device->commandList().bindPipeline(*shadow_pipeline);
            device->commandList().bindUniformBuffer(*frame_ubo);
            device->commandList().bindTexture(shadow_white->rhiTexture(),
                                              ow::rhi::TextureSlot::Albedo);
            device->commandList().bindTexture(shadow_cutoff->rhiTexture(),
                                              ow::rhi::TextureSlot::Normal);
            for (const auto& [mesh, model] : {std::pair<ow::gfx::Mesh*, glm::mat4>{plane.get(), plane_model},
                                              std::pair<ow::gfx::Mesh*, glm::mat4>{cube.get(), cube_model}}) {
                const ShadowPush push{light_vp, model};
                device->commandList().pushConstants(&push, sizeof(push));
                device->commandList().bindVertexBuffer(mesh->vertexBuffer());
                device->commandList().bindIndexBuffer(mesh->indexBuffer());
                device->commandList().drawIndexed(mesh->indexCount());
            }
            device->commandList().endPass();

            ow::rhi::RenderTarget* color_targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc main_pass{};
            main_pass.color_targets_ = color_targets;
            main_pass.depth_target_ = main_depth.get();
            main_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                      .alpha_ = 1.0f};
            device->commandList().beginPass(main_pass);
            device->commandList().bindPipeline(*main_pipeline);
            device->commandList().bindUniformBuffer(*frame_ubo);
            device->commandList().bindTexture(*shadow_target, ow::rhi::TextureSlot::Shadow);
            for (const auto& [mesh, model] : {std::pair<ow::gfx::Mesh*, glm::mat4>{plane.get(), plane_model},
                                              std::pair<ow::gfx::Mesh*, glm::mat4>{cube.get(), cube_model}}) {
                const MainPush push{model, glm::vec4(1.0f)};
                device->commandList().pushConstants(&push, sizeof(push));
                device->commandList().bindVertexBuffer(mesh->vertexBuffer());
                device->commandList().bindIndexBuffer(mesh->indexBuffer());
                device->commandList().drawIndexed(mesh->indexCount());
            }
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();

            std::vector<std::byte> color_pixels;
            std::vector<std::byte> depth_pixels;
            device->readTexture(*color_target, color_pixels);
            device->readTexture(*shadow_target, depth_pixels);

            // CPU 重投影地面点 (0,0,0)
            const glm::vec4 clip = light_vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            const glm::vec2 uv = glm::vec2(ndc.x * 0.5f + 0.5f, ndc.y * 0.5f + 0.5f);
            const int px = std::clamp(static_cast<int>(uv.x * kSize), 0,
                                      static_cast<int>(kSize) - 1);
            const int py = std::clamp(static_cast<int>(uv.y * kSize), 0,
                                      static_cast<int>(kSize) - 1);
            const auto sample_depth = [&](int x, int y) {
                float depth = 1.0f;
                const std::size_t index = (static_cast<std::size_t>(y) * kSize + x) * 4;
                std::memcpy(&depth, &depth_pixels[index], sizeof(float));
                return depth;
            };
            const float depth_normal = sample_depth(px, py);
            const float depth_flipped = sample_depth(px, static_cast<int>(kSize) - 1 - py);

            // 主 pass 中心像素（片元着色器输出：R=采样深度, G=片元光源深度, B=uv 有效）
            const std::size_t center = ((kSize / 2) * kSize + kSize / 2) * 4;
            const int sampled_shadow = static_cast<int>(color_pixels[center]);
            const int fragment_depth = static_cast<int>(color_pixels[center + 1]);
            const int uv_valid = static_cast<int>(color_pixels[center + 2]);

            std::printf(
                "[DBG] dir=(%.2f,%.2f,%.2f) cpu_uv=(%.3f,%.3f) cpu_z=%.3f "
                "depth_normal=%.3f depth_flipped=%.3f | fragment: sampled=%d z=%d valid=%d\n",
                sun_direction.x, sun_direction.y, sun_direction.z, uv.x, uv.y, ndc.z,
                depth_normal, depth_flipped, sampled_shadow, fragment_depth, uv_valid);

            // 断言：CPU 计算的地面点深度应能在深度图中找到（正常或翻转行号之一）
            const bool found_normal = std::abs(depth_normal - ndc.z) < 0.02f;
            const bool found_flipped = std::abs(depth_flipped - ndc.z) < 0.02f;
            if (!found_normal && !found_flipped) {
                std::fprintf(stderr, "[FAIL] 深度图未找到地面点（normal=%.3f flipped=%.3f z=%.3f）\n",
                             depth_normal, depth_flipped, ndc.z);
                ++failures;
            }
            if (found_flipped && !found_normal) {
                std::printf("[DBG] 检测到 Y 翻转：深度图行号与采样 v 方向相反\n");
            }

            // 图集模式：映射到右下象限（与 Renderer CSM 的象限 1 相同）
            {
                glm::mat4 atlas(1.0f);
                atlas[0][0] = 0.5f;
                atlas[1][1] = 0.5f;
                atlas[3][0] = 0.5f;
                atlas[3][1] = -0.5f;
                const glm::mat4 atlas_vp = atlas * light_vp;
                uniforms.light_view_projections_[0] = atlas_vp;
                frame_ubo->update(std::as_bytes(std::span(&uniforms, 1)));

                device->beginFrame();
                ow::rhi::RenderPassDesc shadow_pass{};
                shadow_pass.depth_target_ = shadow_target.get();
                shadow_pass.clear_depth_ = true;
                device->commandList().beginPass(shadow_pass);
                device->commandList().bindPipeline(*shadow_pipeline);
                device->commandList().bindUniformBuffer(*frame_ubo);
                // shadow.frag 静态采样 set1/set2（alpha test），CSM 分支同样要绑
                device->commandList().bindTexture(shadow_white->rhiTexture(),
                                                  ow::rhi::TextureSlot::Albedo);
                device->commandList().bindTexture(shadow_cutoff->rhiTexture(),
                                                  ow::rhi::TextureSlot::Normal);
                for (const auto& [mesh, model] :
                     {std::pair<ow::gfx::Mesh*, glm::mat4>{plane.get(), plane_model},
                      std::pair<ow::gfx::Mesh*, glm::mat4>{cube.get(), cube_model}}) {
                    const ShadowPush push{atlas_vp, model};
                    device->commandList().pushConstants(&push, sizeof(push));
                    device->commandList().bindVertexBuffer(mesh->vertexBuffer());
                    device->commandList().bindIndexBuffer(mesh->indexBuffer());
                    device->commandList().drawIndexed(mesh->indexCount());
                }
                device->commandList().endPass();
                ow::rhi::RenderTarget* color_targets[] = {color_target.get()};
                ow::rhi::RenderPassDesc main_pass{};
                main_pass.color_targets_ = color_targets;
                main_pass.depth_target_ = main_depth.get();
                main_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                          .alpha_ = 1.0f};
                device->commandList().beginPass(main_pass);
                device->commandList().bindPipeline(*main_pipeline);
                device->commandList().bindUniformBuffer(*frame_ubo);
                device->commandList().bindTexture(*shadow_target, ow::rhi::TextureSlot::Shadow);
                for (const auto& [mesh, model] :
                     {std::pair<ow::gfx::Mesh*, glm::mat4>{plane.get(), plane_model},
                      std::pair<ow::gfx::Mesh*, glm::mat4>{cube.get(), cube_model}}) {
                    const MainPush push{model, glm::vec4(1.0f)};
                    device->commandList().pushConstants(&push, sizeof(push));
                    device->commandList().bindVertexBuffer(mesh->vertexBuffer());
                    device->commandList().bindIndexBuffer(mesh->indexBuffer());
                    device->commandList().drawIndexed(mesh->indexCount());
                }
                device->commandList().endPass();
                device->endFrame();
                device->waitIdle();

                device->readTexture(*color_target, color_pixels);
                device->readTexture(*shadow_target, depth_pixels);
                const glm::vec4 clip = atlas_vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                const glm::vec2 uv = glm::vec2(ndc.x * 0.5f + 0.5f, ndc.y * 0.5f + 0.5f);
                const int px = std::clamp(static_cast<int>(uv.x * kSize), 0,
                                          static_cast<int>(kSize) - 1);
                const int py = std::clamp(static_cast<int>(uv.y * kSize), 0,
                                          static_cast<int>(kSize) - 1);
                const auto sample_depth = [&](int x, int y) {
                    float depth = 1.0f;
                    const std::size_t index = (static_cast<std::size_t>(y) * kSize + x) * 4;
                    std::memcpy(&depth, &depth_pixels[index], sizeof(float));
                    return depth;
                };
                const float depth_atlas = sample_depth(px, py);
                const float depth_atlas_flipped =
                    sample_depth(px, static_cast<int>(kSize) - 1 - py);
                const std::size_t center = ((kSize / 2) * kSize + kSize / 2) * 4;
                const int sampled_shadow = static_cast<int>(color_pixels[center]);
                const int fragment_depth = static_cast<int>(color_pixels[center + 1]);
                std::printf(
                    "[DBG] ATLAS dir=(%.2f,%.2f,%.2f) uv=(%.3f,%.3f) z=%.3f depth=%.3f "
                    "depth_flipped=%.3f sampled=%d frag_z=%d\n",
                    sun_direction.x, sun_direction.y, sun_direction.z, uv.x, uv.y, ndc.z,
                    depth_atlas, depth_atlas_flipped, sampled_shadow, fragment_depth);
                if (std::abs(depth_atlas - ndc.z) > 0.02f) {
                    std::fprintf(stderr, "[FAIL] 图集模式深度图未找到地面点\n");
                    ++failures;
                }
            }
        }

        if (failures == 0) {
            std::printf("[OK] shadow_min 诊断完成\n");
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
