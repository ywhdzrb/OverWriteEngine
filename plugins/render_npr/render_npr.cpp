// NPR 插件实现：Toon 材质预设与光照基线。

#include "render_npr.hpp"

#include <ow/gfx/renderer.hpp>
#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>

namespace render_npr {

std::shared_ptr<ow::gfx::Material> makeMaterial(const Preset& preset,
                                                std::shared_ptr<ow::gfx::Texture> albedo) {
    auto material = std::make_shared<ow::gfx::Material>();
    material->shading_ = ow::gfx::ShadingModel::Toon;
    material->albedo_ = std::move(albedo);
    material->base_color_ = preset.base_color_;
    material->toon_steps_ = preset.toon_steps_;
    material->rim_ = preset.rim_;
    material->specular_ = preset.specular_;
    material->alpha_ = preset.alpha_;
    material->uv_scale_ = preset.uv_scale_;
    return material;
}

void configure(ow::gfx::Renderer& renderer) {
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.9f, 0.4f}));
    renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.1f);
    renderer.setAmbient({0.30f, 0.34f, 0.42f});
}

} // namespace render_npr

namespace {

struct NprModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[render_npr] NPR 材质预设就绪（色阶 + 边缘光）");
    }
};

} // namespace

OW_PLUGIN(render_npr, NprModule);
