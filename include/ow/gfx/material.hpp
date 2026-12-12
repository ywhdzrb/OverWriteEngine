// 材质：渲染器每次绘制使用的表面参数（基色/贴图/高光/透明度）。
// 所有权：shared_ptr——同一材质可被多个实体复用；贴图为共享纹理。
// 设计约束：
//   - 只承载渲染需要的参数，不含游戏语义（不是"材质实例"系统，暂不支持参数动画）
//   - alpha < 1 时渲染器走透明 pass（深度写关闭、按距离排序、双面光栅化）
// 线程安全：创建后只读；修改参数请替换为新材质（渲染器不缓存材质状态）。

#pragma once

#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

#include "ow/gfx/texture.hpp"

namespace ow::gfx {

// 着色模型：材质决定实体走哪条管线
enum class ShadingModel : std::uint8_t {
    Lambert,  // 引擎默认：Blinn-Phong（现有示例的观感）
    Pbr,      // 写实：GGX 微表面 + 金属度/粗糙度
    Toon,     // 风格化：色阶 + 边缘光
};

struct Material {
    std::shared_ptr<Texture> albedo_;             // 可空：仅用基色与顶点色
    std::shared_ptr<Texture> normal_;             // 切线空间法线贴图（可空）
    std::shared_ptr<Texture> metallic_roughness_; // glTF ORM：G=roughness，B=metallic，R=AO（可空）
    std::shared_ptr<Texture> occlusion_;          // 可选单独 AO 贴图（R 通道；为空时用 ORM 的 R）
    glm::vec3 base_color_{1.0f, 1.0f, 1.0f};      // 乘在贴图与顶点色之上
    // 自发辐射亮度（HDR 线性）：供场景 SDF/GI 的自发光体积使用。
    // 与 emissive_ 贴图相互独立；直接光照目前仍用 emissive_ 贴图。
    glm::vec3 emission_{0.0f};
    float alpha_ = 1.0f;                          // 1 = 不透明
    float specular_ = 0.35f;                      // Lambert 高光强度 / Toon 高光强度
    float shininess_ = 48.0f;                     // Lambert 高光指数
    glm::vec2 uv_scale_{1.0f, 1.0f};              // 贴图平铺倍数（地面等大面积物体用）
    // 透明物体是否双面渲染：玻璃球/薄壳用 true；水面用 false（避免内部面叠加出斑块）
    bool double_sided_ = true;
    // alpha test 阈值（0 = 关闭；glTF MASK 材质使用）：着色器对低于阈值的像素 discard
    float alpha_cutoff_ = 0.0f;
    // 环境反射强度（1 = 完整 IBL 镜面；水面可降到 0.2 避免反射出岸边几何）
    float reflectivity_ = 1.0f;

    ShadingModel shading_ = ShadingModel::Lambert;

    // PBR（metallic workflow）
    float metallic_ = 0.0f;
    float roughness_ = 0.5f;
    float ao_ = 1.0f;

    // 顶点风摆强度（0 = 静止；树/草用，Lambert/PBR/Toon 均在顶点阶段生效）
    float wind_strength_ = 0.0f;

    // 地形 splat：三层地表混合（Lambert）。splat_map 的 R/G 为 layer1/layer2 权重，
    // 基础 albedo 作为底层。纹理为空时回退默认白纹理。
    bool terrain_splat_ = false;
    std::shared_ptr<Texture> layer1_;
    std::shared_ptr<Texture> layer2_;
    std::shared_ptr<Texture> splat_map_;

    // 自发光贴图（可空）：直接加到光照结果上（不受阴影/光照影响），
    // 用于窗户/熔岩/霓虹等。黑纹理 = 无自发光。
    std::shared_ptr<Texture> emissive_;
    // 自发光颜色因子（线性 HDR，乘在 emissive_ 贴图上）；Material::emission_
    // 仍是给 SDF/GI 用的代表色，两者独立。
    glm::vec3 emissive_factor_{1.0f};

    // NPR（Toon）
    float rim_ = 0.6f;        // 边缘光强度
    float toon_steps_ = 3.0f;  // 光照色阶数量
    // 几何描边宽度（屏幕高度比例，与相机距离无关；1080p 下 0.004 ≈ 4px）。
    // MMD 的 edge size 可映射到这里。
    float outline_width_ = 0.004f;

    [[nodiscard]] bool transparent() const noexcept {
        return alpha_ < 0.999f;
    }
};

} // namespace ow::gfx
