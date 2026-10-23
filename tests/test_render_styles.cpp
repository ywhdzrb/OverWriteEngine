// 渲染风格插件自检：材质预设字段与着色模型选择（纯 CPU，不依赖 GPU）。
// 运行方式：ctest --test-dir build --output-on-failure

#include "render_npr.hpp"
#include "render_pbr.hpp"

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

} // namespace

int main() {
    {
        const auto material = render_pbr::makeMaterial(
            {.base_color_ = {0.8f, 0.9f, 1.0f}, .metallic_ = 1.0f, .roughness_ = 0.15f,
             .ao_ = 0.8f, .alpha_ = 0.5f, .uv_scale_ = {2.0f, 3.0f}});
        check(material->shading_ == ow::gfx::ShadingModel::Pbr, "PBR 预设选择 PBR 着色模型");
        check(material->metallic_ == 1.0f, "PBR metallic 写入");
        check(material->roughness_ == 0.15f, "PBR roughness 写入");
        check(material->ao_ == 0.8f, "PBR ao 写入");
        check(material->alpha_ == 0.5f, "PBR 透明度写入");
        check(material->uv_scale_ == glm::vec2(2.0f, 3.0f), "PBR UV 平铺写入");
        check(material->transparent(), "alpha < 1 判定为透明");
    }

    {
        const auto material = render_npr::makeMaterial(
            {.base_color_ = {0.9f, 0.4f, 0.2f}, .toon_steps_ = 4.0f, .rim_ = 0.7f,
             .specular_ = 0.6f});
        check(material->shading_ == ow::gfx::ShadingModel::Toon, "NPR 预设选择 Toon 着色模型");
        check(material->toon_steps_ == 4.0f, "Toon 色阶数写入");
        check(material->rim_ == 0.7f, "Toon 边缘光写入");
        check(material->specular_ == 0.6f, "Toon 高光强度写入");
        check(!material->transparent(), "默认不透明");
    }

    if (g_failures == 0) {
        std::printf("[OK] 渲染风格插件全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
