// PBR 插件实现：材质预设与光照基线。

#include "render_pbr.hpp"

#include <ow/gfx/renderer.hpp>
#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>

namespace render_pbr {

std::shared_ptr<ow::gfx::Material> makeMaterial(const Preset& preset,
                                                std::shared_ptr<ow::gfx::Texture> albedo) {
    auto material = std::make_shared<ow::gfx::Material>();
    material->shading_ = ow::gfx::ShadingModel::Pbr;
    material->albedo_ = std::move(albedo);
    material->base_color_ = preset.base_color_;
    material->metallic_ = preset.metallic_;
    material->roughness_ = preset.roughness_;
    material->ao_ = preset.ao_;
    material->alpha_ = preset.alpha_;
    material->uv_scale_ = preset.uv_scale_;
    return material;
}

void configure(ow::gfx::Renderer& renderer) {
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.9f, 0.4f}));
    renderer.setSunColor({1.0f, 0.96f, 0.9f}, 2.4f);
    renderer.setAmbient({0.13f, 0.15f, 0.19f});
}

} // namespace render_pbr

namespace {

struct PbrModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[render_pbr] PBR 材质预设就绪（GGX + metallic/roughness）");
    }
};

} // namespace

OW_PLUGIN(render_pbr, PbrModule);
