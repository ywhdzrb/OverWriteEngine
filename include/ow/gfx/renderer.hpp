// 渲染器：实体渲染管线与绘制编排（基于 RHI 接口，无图形 API 细节）。
// 职责：
//   - 不透明 pass：深度写开、背面剔除，逐实体绘制
//   - 透明 pass：深度写关、alpha 混合、按相机距离从远到近排序（双面）
//   - 帧级 uniform：视图投影 + 相机位置 + 方向光/环境光（按帧槽双缓冲）
//   - 每实体推送常量：模型矩阵 + 基色/透明度 + 高光参数
// 依赖：着色器为构建期编译的 SPIR-V（object.vert.spv / object.frag.spv），
//       由构建系统放入 shader_dir（见 CMake 的 OW_SHADER_DIR）。
// 约束：必须晚于渲染设备创建、早于其销毁；颜色目标格式由后端管线决定。
// 扩展预留：多光源、阴影、后处理在此对象上叠加。

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/frustum.hpp"
#include "ow/gfx/render_batch.hpp"
#include "ow/gfx/skinned_mesh.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::scene {
class Scene;
} // namespace ow::scene

namespace ow::gfx {

struct MeshComponent;  // 大场景 collect 缓存持有组件指针（仅前向声明）
class ParticleSystem;


class Camera;
class Texture;

// 单帧绘制统计（调试面板与冒烟检查用）
struct RendererStats {
    std::uint32_t draw_calls_ = 0;
    std::uint32_t opaque_ = 0;
    std::uint32_t transparent_ = 0;
    std::uint32_t culled_ = 0;  // 主相机视锥剔除的实体数
    // 虚拟几何（cluster 化网格）统计：本帧可见/总 cluster 数
    std::uint32_t cluster_visible_ = 0;
    std::uint32_t cluster_total_ = 0;
    // 本帧参与逐三角形排序的透明三角形总数（大网格不再受固定索引上限截断）
    std::uint32_t transparent_sorted_triangles_ = 0;
};

class Renderer {
public:
    // scene_format：场景颜色目标的格式（HDR 场景传 Rgba16Float；留空跟随交换链）。
    // 所有场景管线（含天空）按该格式创建，调用方的离屏目标必须使用同一格式。
    explicit Renderer(rhi::Device& device, std::string_view shader_dir,
                      std::optional<rhi::RenderTargetFormat> scene_format = std::nullopt);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    Renderer& operator=(Renderer&&) = delete;

    // 在 beginFrame 与 endFrame 之间调用（在帧录制的渲染区段内）
    [[nodiscard]] RendererStats render(rhi::CommandList& commands, rhi::Extent2D extent,
                                       const scene::Scene& scene, const Camera& camera);

    // 渲染屏幕空间速度缓冲（Rgba16Float，RG = 当前帧 UV - 上一帧 UV，A = 覆盖掩码），
    // 供 TAA 运动矢量。在场景 pass 之前调用（内部 beginPass/endPass，不嵌套，每帧一次）；
    // 绘制可见的不透明 MeshComponent（实例化对象逐实体；只画 mesh_/基础 LOD 网格）
    // 与 SkinnedMeshComponent（当前骨架近似，关节缓冲高槽位 32..63）；
    // 透明物体不写入，TAA 对其回退到相机重投影。
    // previous_depth：上一帧场景深度（同一尺寸），提供时开启深度测试，
    // 被遮挡物体的速度不会覆盖可见物体；不提供时行为与旧版一致（无深度测试）。
    void renderVelocity(rhi::CommandList& commands, rhi::RenderTarget& target,
                        const scene::Scene& scene, const Camera& camera,
                        rhi::RenderTarget* previous_depth = nullptr);

    // 时间（秒）：写入帧 UBO 的 sun_color.w，供顶点风摆等时间驱动效果使用
    void setTime(float seconds) noexcept;
    // 距离雾：density 每米消光系数，height_falloff 高度衰减（1/m），start 起始距离。
    // density <= 0 关闭（默认）。雾色在线性空间。
    void setFog(const glm::vec3& color, float density, float height_falloff, float start) noexcept;
    [[nodiscard]] float time() const noexcept;

    // 本帧粒子：调用方每帧 update 后设置；texture 可空（白色），alpha 混合。
    // 指针只在本次 render 内使用，render 结束自动清空。
    void setParticles(const ParticleSystem& system, Texture* texture = nullptr);
    // 上一帧场景深度（软粒子淡出）：粒子片元接近几何时按距离淡入。
    // 空 = 关闭深度淡出；深度纹理必须在当前帧只读（上一帧的深度附件）。
    void setParticleDepthTexture(rhi::Texture* texture) noexcept {
        particle_depth_texture_ = texture;
    }

    // 本帧屏幕空间反射纹理（RGB + alpha 命中掩码）；指针只在本次 render 内使用。
    void setSsrTexture(rhi::Texture* texture);

    // CSM 覆盖距离（世界单位）：级联 splits 与相机 far 解耦，far 之外不投影。
    // 默认 80；降低提高近处阴影分辨率，提高扩大覆盖范围。
    void setShadowDistance(float distance);
    [[nodiscard]] float shadowDistance() const noexcept;
    // 单级联阴影分辨率（默认 2048，图集 2x2 共 4096）。提高到 4096 可把
    // 80m 覆盖下的纹素从约 4cm 降到约 2cm；显存占用变为 4 倍。需在渲染循环外调用。
    void setShadowResolution(std::uint32_t cascade_resolution);
    [[nodiscard]] std::uint32_t shadowResolution() const noexcept {
        return shadow_cascade_resolution_;
    }
    // 最近一帧的级联末端距离（x/y/z/w，世界单位；调试/测试用）
    [[nodiscard]] glm::vec4 cascadeSplits() const noexcept;

    // 方向光：sun_direction 为"从场景指向太阳"的单位方向（内部归一化）
    void setSunDirection(const glm::vec3& direction) noexcept;
    void setSunColor(const glm::vec3& color, float intensity) noexcept;
    void setAmbient(const glm::vec3& color) noexcept;

    [[nodiscard]] const glm::vec3& sunDirection() const noexcept;
    [[nodiscard]] const glm::vec3& sunColor() const noexcept;
    [[nodiscard]] float sunIntensity() const noexcept;
    [[nodiscard]] const glm::vec3& ambient() const noexcept;

    // 点光/聚光：position 世界坐标，radius 影响半径，color 线性颜色，
    // intensity 为峰值亮度。最多 8 个；超出部分忽略。cast_shadow_ 用场景 SDF 做软阴影。
    struct PointLight {
        glm::vec3 position_{0.0f};
        float radius_ = 10.0f;
        glm::vec3 color_{1.0f};
        float intensity_ = 1.0f;
        // spot_angle_degrees_ > 0 时作为聚光灯：direction_ 为光锥朝向（从灯指向场景），
        // 内锥取外锥的 70%；0 = 普通点光
        glm::vec3 direction_{0.0f, -1.0f, 0.0f};
        float spot_angle_degrees_ = 0.0f;
        // 用场景 SDF 做局部光软阴影（近似；alpha 卡片不在 SDF 里）
        bool cast_shadow_ = false;
    };
    void setPointLights(std::span<const PointLight> lights);
    void clearPointLights() noexcept;
    [[nodiscard]] std::span<const PointLight> pointLights() const noexcept;

    // 环境贴图（IBL）：radiance 为等距柱状 HDR，irradiance 为 CPU 卷积的漫反射环境。
    // 传空指针恢复默认灰色环境；Environment 的纹理由调用方持有。
    void setEnvironment(std::shared_ptr<Texture> radiance, std::shared_ptr<Texture> irradiance,
                        std::shared_ptr<Texture> prefiltered = nullptr);

    // 环境反射探针：半径内最近的探针覆盖全局环境（equirect 辐射/辐照度）。
    // 简化实现：探针直接引用环境贴图，不捕获 cubemap（RHI 无 cube 纹理）；
    // 选择粒度为绘制项/实例化组（按世界位置）。
    struct EnvironmentProbe {
        glm::vec3 position_{0.0f};
        float radius_ = 1000.0f;
        std::shared_ptr<Texture> radiance_;
        std::shared_ptr<Texture> irradiance_;  // 可空：回退用 radiance
        // true = captureEnvironmentProbe 生成的 cube（set7 samplerCube 采样）；
        // false = equirect 环境贴图（覆盖 set4/5，旧路径）
        bool cube_ = false;
    };
    void addEnvironmentProbe(EnvironmentProbe probe);
    void clearEnvironmentProbes();
    [[nodiscard]] std::size_t environmentProbeCount() const noexcept;

    // 逐探针环境捕获：把场景渲染到 cube 的 6 个面（90° FOV），生成完整 mip 链后
    // 返回 cube 纹理（set7 samplerCube 采样）。face_size 为单面边长。
    // 捕获期间会 beginFrame/endFrame/waitIdle 6 次（调用方不得处于帧录制中）；
    // color_target 参数保留用于兼容旧调用方，当前实现不使用（直接渲染到 cube 面）。
    std::shared_ptr<Texture> captureEnvironmentProbe(
        const scene::Scene& capture_scene, const glm::vec3& position,
        rhi::RenderTarget& color_target, rhi::RenderTarget& depth_target,
        std::uint32_t face_size);

    // 最近一帧的渲染统计（HUD/调试用）
    [[nodiscard]] const RendererStats& lastStats() const noexcept {
        return last_stats_;
    }

    // 阴影深度图（调试/自动化测试读回用；可能为空）
    [[nodiscard]] rhi::RenderTarget* shadowTarget() const noexcept {
        return shadow_target_.get();
    }

    // 最近一帧的级联光源矩阵（含图集映射；调试/热重载验证用）
    [[nodiscard]] const std::array<glm::mat4, 4>& cascadeMatrices() const noexcept {
        return cascade_matrices_;
    }

    // 重新加载着色器并重建全部管线（主线程；内部先等待 GPU 空闲）。
    // 任一管线创建失败时恢复旧管线并抛异常，保证渲染不中断。
    void reloadShaders(std::string_view shader_dir);

    // 实例化开关（默认开启）：关闭后逐物体绘制，用于 draw call 对比与调试
    void setInstancingEnabled(bool enabled) noexcept;
    [[nodiscard]] bool instancingEnabled() const noexcept;

    // 透明单元排序服务（可选）：应用层可挂 GPU 排序实现替换引擎 CPU 排序。
    // sort 在 render 录制期间调用，distances 是每个透明绘制单元到相机的距离；
    // 实现把远到近的单元下标写入 order 并返回 true；返回 false 或顺序不是
    // 合法排列（重复/越界）时回退 CPU 稳定排序。实现可提交独立计算命令
    // （Device::submitCompute 不呈现），但不得开启 pass 或使用图形绑定。
    class TransparentSorter {
    public:
        virtual ~TransparentSorter() = default;
        [[nodiscard]] virtual bool sort(std::span<const float> distances,
                                        std::span<std::uint32_t> order) = 0;
    };
    void setTransparentSorter(TransparentSorter* sorter) noexcept {
        transparent_sorter_ = sorter;
    }

    // 虚拟几何剔除路径：false = CPU 逐簇剔除（默认），true = GPU compute 剔除
    void setGpuClusterCulling(bool enabled) noexcept { gpu_cluster_culling_ = enabled; }
    // cluster LOD：相机距离超过该值时切换到簇的简化索引（lod_index_count>0 时）；
    // 0 = 关闭。仅 CPU 逐簇路径生效（GPU compute 剔除路径仍用原簇索引）。
    void setClusterLodDistance(float distance) noexcept {
        cluster_lod_distance_ = std::max(distance, 0.0f);
    }

    // 调试：读回某实体最近一次 GPU 剔除的可见 cluster 数（需 waitIdle 后调用）
    [[nodiscard]] std::uint32_t debugClusterVisibleCount(life::Handle<scene::Entity> handle);
    // 子网格可见 cluster 数（submesh = 0xFFFFFFFF 等价于组件基础路径）
    [[nodiscard]] std::uint32_t debugClusterVisibleCount(life::Handle<scene::Entity> handle,
                                                         std::uint32_t submesh);

    // 场景 SDF（3D 纹理，R 通道 = 世界空间距离；GBA = albedo）。
    // bounds 为生成 SDF 时的世界包围盒，采样时映射到纹理坐标。
    // 空纹理恢复默认（无遮蔽）距离纹理。
    void setSceneSdf(std::shared_ptr<Texture> texture, const glm::vec3& bounds_min,
                     const glm::vec3& bounds_max) {
        if (texture == nullptr) {
            clearSceneSdf();
            return;
        }
        sdf_texture_ = std::move(texture);
        sdf_bounds_min_ = bounds_min;
        sdf_bounds_size_ = glm::max(bounds_max - bounds_min, glm::vec3(1e-5f));
    }

    // 恢复默认远距离 SDF（关闭场景 SDF AO 与逐像素 GI）
    void clearSceneSdf() noexcept {
        sdf_texture_ = default_sdf_texture_;
        sdf_bounds_min_ = glm::vec3(0.0f);
        sdf_bounds_size_ = glm::vec3(1.0f);
    }

    // 当前场景 SDF 的包围盒与纹理（用于验证 / 共享给 GiPass 等通道）
    [[nodiscard]] const glm::vec3& sceneSdfBoundsMin() const noexcept { return sdf_bounds_min_; }
    [[nodiscard]] const glm::vec3& sceneSdfBoundsSize() const noexcept { return sdf_bounds_size_; }
    [[nodiscard]] const std::shared_ptr<Texture>& sceneSdfTexture() const noexcept {
        return sdf_texture_;
    }

    // 屏幕空间累积 GI（通常是 GiPass::result()）。设置后材质按屏幕坐标采样该纹理，
    // 同时关闭每像素 SDF 间接光（避免重复计算）；nullptr 恢复默认黑纹理。
    // 纹理必须与场景颜色目标同尺寸，并在使用期间保持存活。
    void setGiTexture(rhi::Texture* texture) noexcept { gi_texture_ = texture; }
    // 光追太阳阴影遮罩（R=可见度，由 RtShadowPass 生成）；空 = 无阴影（白纹理）。
    // 与 CSM 阴影相乘；Lambert 与 PBR 的直射太阳项都采样。
    void setShadowMaskTexture(rhi::Texture* texture) noexcept {
        shadow_mask_texture_ = texture;
    }
    // 纹理化 SDF 反射材质：layer 为 createSdfLayerTexture 生成的 3D 纹理，
    // array 为 RGBA8 2D 数组（层 i 对应体素层 i+1）；空 = 回退单色 albedo。
    void setSdfReflectionTextures(std::shared_ptr<Texture> layer,
                                  std::shared_ptr<Texture> albedo_array,
                                  std::shared_ptr<Texture> normal_array = nullptr) {
        sdf_layer_texture_ =
            layer != nullptr ? std::move(layer) : default_sdf_layer_texture_;
        sdf_albedo_array_ =
            albedo_array != nullptr ? std::move(albedo_array) : default_sdf_albedo_array_;
        sdf_normal_array_ =
            normal_array != nullptr ? std::move(normal_array) : default_sdf_normal_array_;
    }
    // 世界空间 GI 缓存（GiPass::worldGiTexture）+ 世界包围盒；材质着色采样
    void setWorldGi(std::shared_ptr<Texture> texture, const glm::vec3& bounds_min,
                    const glm::vec3& bounds_size);

    // 清空大场景收集缓存（静态标记变化后调用；下一帧全量重建并构建空间网格）
    void invalidateCollectCache() noexcept { collect_cache_valid_ = false; }

    // 生成 cluster 遮挡剔除用的 HZB（32x32 缩减深度）。
    // 必须在场景 pass 的 endPass 之后、该深度目标被下一帧复用之前调用。
    void generateClusterHzb(rhi::CommandList& commands, rhi::Texture& depth_texture,
                            rhi::Extent2D depth_size);

    // GPU cluster 剔除预计算：必须在场景 render pass 开启之前调用。
    // 记录本帧各 cluster 项的剔除 dispatch（compute 不能放在动态渲染 pass 内）。
    void prepareClusterCulling(rhi::CommandList& commands, const scene::Scene& scene,
                               const Camera& camera);

    // 方向光级联阴影：在 beginFrame 之后、场景 pass 之前调用（内部完成深度 pass）。
    // 以相机视锥计算 4 级级联，渲染到 4096 图集的 4 个象限；调用后场景绘制会采样阴影。
    void renderShadow(rhi::CommandList& commands, const scene::Scene& scene,
                      const Camera& camera);

    [[nodiscard]] bool shadowReady() const noexcept {
        return shadow_ready_;
    }

    // 绘制天空（全屏三角形采样 environment）。须在场景 pass 内、几何之前调用；
    // 未设置环境（setEnvironment 从未调用）时为空操作。
    void drawSky(rhi::CommandList& commands);

    [[nodiscard]] bool hasEnvironment() const noexcept {
        return environment_set_;
    }

private:
    // 粒子 billboard：顶点 quad + 实例（中心/世界尺寸/颜色）
    struct ParticleVertex {
        glm::vec2 position_;
        glm::vec2 uv_;
    };
    struct ParticleInstance {
        glm::vec3 center_;
        float size_ = 0.0f;
        glm::vec4 color_{1.0f};
    };
    struct ParticlePushConstants {
        glm::vec4 camera_right_;
        glm::vec4 camera_up_;
        // 软粒子：场景 SDF 包围盒（xyz），w 未用；params.x = 淡出距离，y = 启用
        glm::vec4 sdf_bounds_min_{0.0f};
        glm::vec4 sdf_bounds_size_{1.0f, 1.0f, 1.0f, 0.0f};
        glm::vec4 sdf_params_{0.0f};
    };

    // 帧级 uniform（std140 布局，1648 字节）
    struct FrameUniforms {
        glm::mat4 view_projection_;
        glm::vec4 camera_position_;  // xyz = 世界坐标，w 未用
        glm::vec4 sun_direction_;    // xyz = 指向太阳的方向，w = 强度
        glm::vec4 sun_color_;        // rgb = 颜色，w = 时间（秒，风摆用）
        glm::vec4 ambient_color_;    // rgb = 环境光
        std::array<glm::mat4, 4> light_view_projections_{};  // 每级联光源投影（含图集映射）
        glm::vec4 shadow_params_;    // x = 启用, y = bias, z = 1/图集尺寸, w = 级联数
        glm::vec4 cascade_splits_;   // 各联末端距离（世界单位）
        glm::vec4 sdf_bounds_min_;   // 场景 SDF 世界包围盒最小（xyz）
        glm::vec4 sdf_bounds_size_;  // 场景 SDF 世界包围盒尺寸（xyz）
        glm::vec4 gi_params_;        // x = 每像素 SDF 间接光缩放（有累积 GI 纹理时为 0）
        glm::vec4 world_gi_bounds_min_;  // 世界 GI 缓存包围盒最小
        glm::vec4 world_gi_bounds_size_; // 世界 GI 缓存包围盒尺寸
        glm::vec4 point_light_count_;    // x = 有效点光数量
        // 每盏灯四个 vec4：[位置 xyz, 半径]，[颜色 rgb, 强度]，
        // [聚光方向 xyz, cos 外锥角]（w < 0 = 点光），[SDF 阴影开关, 0,0,0]
        std::array<glm::vec4, 64> point_lights_{};
        glm::vec4 environment_params_;  // x = 是否存在 GGX 预过滤环境
        // 距离雾：rgb = 雾色（线性），params = {密度, 基准高度, 高度衰减, 起始距离}
        glm::vec4 fog_color_;
        glm::vec4 fog_params_;
        // 上一帧视图投影（速度缓冲/TAA 运动矢量用）
        glm::mat4 previous_view_projection_{1.0f};
    };
    static_assert(sizeof(FrameUniforms) == 1648, "帧 uniform 必须按 std140 对齐");

    // 每实体推送常量（112 字节，低于 Vulkan 保底 128）
    // 不同着色模型复用同一布局：
    //   Lambert：params0.x 高光强度，params0.y 高光指数，params0.zw 贴图平铺
    //   PBR：    params1.x metallic，params1.y roughness，params1.z ao
    //   Toon：   params0.x 高光强度，params1.z 边缘光，params1.w 色阶数
    struct PushConstants {
        glm::mat4 model_;
        glm::vec4 base_color_;  // rgb 基色，a 透明度
        glm::vec4 params0_;
        glm::vec4 params1_;
        glm::vec4 params2_;  // x = alpha cutoff（0 = 关闭）
    };
    static_assert(sizeof(PushConstants) == 128, "推送常量布局必须与着色器一致");

    // 每种着色模型一套管线（不透明单面/双面 / 透明双面 / 透明单面）
    struct PipelineSet {
        std::unique_ptr<rhi::Pipeline> opaque_;
        std::unique_ptr<rhi::Pipeline> opaque_double_;
        std::unique_ptr<rhi::Pipeline> transparent_;
        std::unique_ptr<rhi::Pipeline> transparent_culled_;
    };

    struct DrawItem {
        class Mesh* mesh_ = nullptr;
        const Material* material_ = nullptr;
        // 非空 = 虚拟几何路径（MeshComponent::clusters_ 非空）：
        // 逐 cluster 视锥剔除 + 间接绘制，不参与实例化合批
        const MeshComponent* cluster_component_ = nullptr;
        // 非空 = 子网格虚拟几何（使用该子网格的 clusters_/mesh_）
        const MeshComponent::SubMesh* cluster_submesh_ = nullptr;
        life::Handle<scene::Entity> handle_{};  // GPU 剔除资源索引key
        glm::mat4 model_{1.0f};
        float distance_ = 0.0f;
        // 透明排序距离：到世界包围盒中心的距离（distance_ 仍用于 LOD/impostor）
        float sort_distance_ = 0.0f;
        // LOD dither 过渡：-1 = 无过渡；0..1 = 近级淡出进度（远级共享同值）
        float lod_fade_ = -1.0f;
        bool lod_second_ = false;      // true = 该 item 画远级（淡入）
        std::uintptr_t lod_tag_ = 0;   // 过渡 item 的唯一 tag（禁止实例化）
        // 非空 = 远景 impostor：mesh_ 指向共享 quad，贴图/尺寸来自 MeshComponent
        Texture* impostor_texture_ = nullptr;
        glm::vec2 impostor_size_{1.0f, 1.0f};
        // 非空 = 每帧逐三角形排序后的索引缓冲（透明普通网格；绘制从 index_first_ 开始）
        rhi::Buffer* index_override_ = nullptr;
        std::uint32_t index_first_ = 0;
    };

    // 每种着色模型一套实例化管线（不透明 + 透明单/双面）
    struct InstancedPipelineSet {
        std::unique_ptr<rhi::Pipeline> single_;
        std::unique_ptr<rhi::Pipeline> double_;
        std::unique_ptr<rhi::Pipeline> transparent_;
        std::unique_ptr<rhi::Pipeline> transparent_culled_;
    };

    struct SkinnedDrawItem {
        const SkinnedMeshComponent* component_ = nullptr;
        glm::mat4 model_{1.0f};
        float distance_ = 0.0f;
        float sort_distance_ = 0.0f;  // 透明排序：包围盒中心到相机
        std::uint32_t slot_ = 0;
        bool transparent_ = false;
        bool ready_ = false;  // 矩阵已上传且槽位有效
    };

    // 透明绘制单元：普通单物体、实例化组、蒙皮各占一项，按距离统一降序绘制。
    // 实例化组是连续区段，组内仍按距离降序（近似组级排序）。
    struct TransparentUnit {
        enum class Kind : std::uint8_t { Item, InstancedGroup, Skinned };
        Kind kind_ = Kind::Item;
        std::size_t index_ = 0;
        float distance_ = 0.0f;
    };

    void createPipelines(rhi::Device& device, std::string_view shader_dir);
    void createShadowResources(rhi::Device& device, std::string_view shader_dir);
    void createShadowPipelines(rhi::Device& device, std::string_view shader_dir);
    void uploadFrameUniforms(const Camera& camera);
    void drawItem(rhi::CommandList& commands, const DrawItem& item);
    // 世界矩阵：有激活场景时沿父链累乘，否则回退本地矩阵（收集缓存路径用）
    [[nodiscard]] glm::mat4 worldMatrixOf(const scene::Entity& entity,
                                          life::Handle<scene::Entity> handle) const;
    void bindPipeline(rhi::CommandList& commands, ShadingModel model, bool transparent,
                      bool double_sided);
    [[nodiscard]] PushConstants makePushConstants(const Material& material,
                                                  const glm::mat4& model) const;
    void bindMaterialTextures(rhi::CommandList& commands, const Material& material);
    // Material::emission_ → 1×1 Rgba32Float 自发光纹理（直接光照采样）
    [[nodiscard]] Texture* emissionTextureFor(const glm::vec3& emission);
    // 大场景收集缓存：低于阈值返回 false（走全量路径）；否则确保快照有效并返回 true。
    // 场景增删按变更日志增量维护（流送挂载不触发全量重建）
    [[nodiscard]] bool ensureCollectCache(const scene::Scene& scene);
    // 全量重建实体/组件快照（首次/清空后调用）
    void rebuildCollectCache(const scene::Scene& scene);
    // 增量：追加/移除单个实体缓存项
    void appendCachedItem(const scene::Entity& entity, life::Handle<scene::Entity> handle);
    void removeCachedItem(life::Handle<scene::Entity> handle);

    struct EntityHandleHash {
        std::size_t operator()(const life::Handle<scene::Entity>& handle) const noexcept {
            return (static_cast<std::size_t>(handle.index) << 32) ^ handle.generation;
        }
    };

    // 计算全部蒙皮实例的关节矩阵并上传到本帧槽位（render/renderShadow 前调用）
    void prepareSkinnedJoints();
    // 虚拟几何（cluster 层级）：逐 cluster 视锥/遮挡剔除后间接绘制（CPU 或 GPU 路径）
    void drawClusterItems(rhi::CommandList& commands, const Frustum& view_frustum,
                          const glm::mat4& view_projection, RendererStats& stats);
    void drawClusterItemsGpu(rhi::CommandList& commands, const Frustum& view_frustum,
                             const glm::mat4& view_projection, RendererStats& stats);

    // 每实体的 GPU 剔除资源（cluster 数据 / 间接命令 / 可见计数）
    struct GpuCluster {
        glm::vec4 sphere_;  // xyz = 局部球心，w = 半径
        // x = first_index，y = index_count，
        // z = LOD first_index（组合索引缓冲内已含 mesh 索引偏移），
        // w = LOD index_count（0 = 无简化版本）
        glm::uvec4 range_;
    };
    struct ClusterGpuResources {
        std::unique_ptr<rhi::Buffer> clusters_;
        // cluster LOD 索引（全局顶点索引）；CPU 路径按距离切换
        std::unique_ptr<rhi::Buffer> lod_indices_;
        // GPU 剔除路径的组合索引缓冲 = mesh 索引 + LOD 索引，
        // 命令里的 first_index 直接切段；无 LOD 或无 CPU 索引时为空
        std::unique_ptr<rhi::Buffer> combined_indices_;
        std::size_t lod_index_count_ = 0;
        const void* lod_source_ = nullptr;
        // 命令/计数按帧槽独立：GPU 写入与主机清零不能跨在途帧共享
        std::vector<std::unique_ptr<rhi::Buffer>> commands_;
        std::vector<std::unique_ptr<rhi::Buffer>> count_;
        std::size_t cluster_count_ = 0;
        const Mesh* mesh_ = nullptr;
    };
    struct ClusterResourceKey {
        life::Handle<scene::Entity> handle_{};
        std::uint32_t submesh_ = 0xFFFFFFFFu;
        bool operator==(const ClusterResourceKey&) const noexcept = default;
    };
    struct ClusterResourceKeyHash {
        std::size_t operator()(const ClusterResourceKey& key) const noexcept {
            const std::size_t base =
                (static_cast<std::size_t>(key.handle_.index) << 32) ^ key.handle_.generation;
            return base ^ (static_cast<std::size_t>(key.submesh_) * 0x9e3779b97f4a7c15ULL);
        }
    };
    [[nodiscard]] ClusterGpuResources& ensureClusterResources(
        const ClusterResourceKey& key, const Mesh* mesh,
        std::span<const MeshCluster> clusters,
        std::span<const std::uint32_t> lod_indices = {});
    [[nodiscard]] std::span<const std::uint32_t> clusterLodListOf(
        const DrawItem& item) const;
    void eraseClusterResources(life::Handle<scene::Entity> handle);
    [[nodiscard]] static ClusterResourceKey clusterKey(const DrawItem& item);
    [[nodiscard]] static const std::vector<MeshCluster>& clusterListOf(const DrawItem& item);
    [[nodiscard]] static const Mesh* clusterMeshOf(const DrawItem& item);

    static constexpr std::uint32_t kMaxGpuClusterEntities = 64;
    static constexpr std::uint32_t kClusterHzbSize = 32;
    // 默认走 GPU 逐簇剔除；未在 pass 前调用 prepareClusterCulling 时自动回退 CPU
    bool gpu_cluster_culling_ = true;
    float cluster_lod_distance_ = 0.0f;
    glm::vec3 camera_position_{0.0f};
    bool clusters_prepared_ = false;
    // 上一帧 GPU 剔除的可见 cluster 总数（count 缓冲主机回读，滞后一帧）
    std::uint32_t last_gpu_cluster_visible_ = 0;
    // 最近一次 prepareClusterCulling 使用的帧槽（endFrame 后 frameSlot 会前进，
    // 调试回读必须读当时写入的槽位）
    std::uint32_t last_cluster_prepared_slot_ = 0;
    std::unique_ptr<rhi::Pipeline> cluster_cull_pipeline_;
    std::unique_ptr<rhi::Pipeline> cluster_hzb_pipeline_;
    std::unique_ptr<rhi::Buffer> cluster_hzb_buffer_;
    // HZB 至少生成过一帧才允许遮挡剔除；未生成时做遮挡测试会误剔
    bool cluster_hzb_ready_ = false;
    std::shared_ptr<Texture> sdf_texture_;          // 当前场景 SDF
    std::shared_ptr<Texture> default_sdf_texture_;  // 1x1x1 远距离（无遮蔽）
    // 纹理化 SDF 反射：体素层索引 3D 纹理 + 材质 albedo 2D 数组（最多 8 层）
    std::shared_ptr<Texture> sdf_layer_texture_;
    std::shared_ptr<Texture> sdf_albedo_array_;
    std::shared_ptr<Texture> default_sdf_layer_texture_;
    std::shared_ptr<Texture> default_sdf_albedo_array_;
    std::shared_ptr<Texture> sdf_normal_array_;
    std::shared_ptr<Texture> default_sdf_normal_array_;
    glm::vec3 sdf_bounds_min_{0.0f};
    glm::vec3 sdf_bounds_size_{1.0f};
    rhi::Texture* gi_texture_ = nullptr;
    rhi::Texture* shadow_mask_texture_ = nullptr;  // 累积 GI（为空时用黑纹理 + 每像素 SDF GI）
    std::vector<std::unique_ptr<rhi::Buffer>> cluster_planes_buffers_;
    std::unordered_map<ClusterResourceKey, ClusterGpuResources, ClusterResourceKeyHash>
        cluster_resources_;
    // 单实体准备：返回槽位偏移，失败返回 false
    bool prepareSkinnedSlot(const SkinnedDrawItem& item, std::uint32_t slot,
                            std::uint32_t& offset);
    void drawSkinnedItems(rhi::CommandList& commands, RendererStats& stats);
    // 透明蒙皮收集 + 逐项绘制（与普通透明项统一排序，不再合批）
    void collectTransparentSkinned();
    void drawTransparentSkinnedItem(rhi::CommandList& commands, const SkinnedDrawItem& item,
                                    RendererStats& stats);
    void ensureSkinnedInstanceCapacity(std::uint32_t instance_count);
    void ensureInstanceCapacity(std::uint32_t instance_count);
    void buildInstanceBatches();
    void drawInstancedBatches(rhi::CommandList& commands, RendererStats& stats);
    void drawTransparentInstanceGroup(rhi::CommandList& commands,
                                      const InstanceGroup& group,
                                      RendererStats& stats);
    void ensureTransparentInstanceCapacity(std::uint32_t instance_count);
    void ensureShadowInstanceCapacity(std::uint32_t instance_count);
    void drawParticles(rhi::CommandList& commands, const Camera& camera, RendererStats& stats);
    void ensureParticleInstanceCapacity(std::uint32_t instance_count);
    void ensureTransparentSortedIndexCapacity(std::uint32_t index_count);

    // GPU 蒙皮：每实体一个槽位（最多 256 骨骼 / 16KB），帧槽双缓冲
    static constexpr std::uint32_t kCascadeCount = 4;
    static constexpr std::uint32_t kDefaultShadowCascadeResolution = 2048;
    std::uint32_t shadow_cascade_resolution_ = kDefaultShadowCascadeResolution;
    std::uint32_t shadow_atlas_size_ = kDefaultShadowCascadeResolution * 2;
    // 每蒙皮对象骨骼上限：1360 × 48B = 65280B（64/256 字节对齐，满足
    // UNIFORM_BUFFER_DYNAMIC 偏移要求，且不超过 maxUniformBufferRange 65536）。
    // 关节矩阵按 3x4 压缩上传（省去恒定的最后一行），MMD 模型常见的
    // 500-1300 根骨骼可以放进单个槽。
    static constexpr std::uint32_t kMaxJoints = 1360;
    static constexpr std::uint32_t kJointSlotBytes = kMaxJoints * 48;
    // 关节槽：0..63 给场景/阴影 pass，64..127 给速度 pass（完全隔离）
    static constexpr std::uint32_t kSkinnedSlots = 128;
    static constexpr std::uint32_t kSceneSkinnedSlots = kSkinnedSlots / 2;

    rhi::Device& device_;
    std::string shader_dir_;
    bool shadow_resources_ready_ = false;
    std::array<PipelineSet, 3> pipelines_{};
    std::vector<std::unique_ptr<rhi::Buffer>> frame_uniforms_;
    std::shared_ptr<Texture> white_texture_;
    std::shared_ptr<Texture> black_texture_;
    std::shared_ptr<Texture> ssr_fallback_;
    rhi::Texture* ssr_texture_ = nullptr;
    std::shared_ptr<Texture> world_gi_texture_;
    std::shared_ptr<Texture> world_gi_fallback_;
    glm::vec3 world_gi_bounds_min_{0.0f};
    glm::vec3 world_gi_bounds_size_{1.0f};
    struct EmissionTextureEntry {
        glm::vec3 color_{0.0f};
        std::shared_ptr<Texture> texture_;
    };
    std::vector<EmissionTextureEntry> emission_textures_;
    std::shared_ptr<Texture> normal_texture_;
    std::shared_ptr<Texture> orm_texture_;
    std::shared_ptr<Texture> environment_texture_;
    std::shared_ptr<Texture> irradiance_texture_;
    std::shared_ptr<Texture> prefiltered_environment_texture_;
    std::vector<EnvironmentProbe> environment_probes_;
    // 无 cube 探针时的 fallback（全白 1x1 cube），保证 set7 始终有效
    std::shared_ptr<Texture> probe_fallback_cube_;
    // 最近探针环境选择；无匹配时回退全局环境（可能为空）
    [[nodiscard]] std::pair<Texture*, Texture*> selectEnvironment(
        const glm::vec3& world_position) const noexcept;
    // 最近 cube 探针（仅 cube_=true 的探针）；无匹配返回 nullptr
    [[nodiscard]] Texture* selectProbeCube(const glm::vec3& world_position) const noexcept;
    std::unique_ptr<rhi::RenderTarget> shadow_target_;
    std::unique_ptr<rhi::Pipeline> shadow_pipeline_;
    // Toon 几何描边（inverted hull，双面挤出外壳）：逐物体与实例化两条管线
    std::unique_ptr<rhi::Pipeline> toon_outline_pipeline_;
    std::unique_ptr<rhi::Pipeline> toon_outline_instanced_pipeline_;
    std::unique_ptr<rhi::Pipeline> skinned_toon_outline_pipeline_;
    std::unique_ptr<rhi::Pipeline> sky_pipeline_;
    std::unique_ptr<rhi::Pipeline> impostor_pipeline_;
    std::shared_ptr<Mesh> impostor_quad_;
    std::vector<std::unique_ptr<rhi::Buffer>> skinned_joint_buffers_;
    std::unique_ptr<rhi::Pipeline> skinned_pipeline_;
    std::unique_ptr<rhi::Pipeline> skinned_pipeline_double_;
    std::unique_ptr<rhi::Pipeline> skinned_transparent_;
    std::unique_ptr<rhi::Pipeline> skinned_transparent_culled_;
    std::unique_ptr<rhi::Pipeline> skinned_instanced_;
    std::unique_ptr<rhi::Pipeline> skinned_instanced_double_;
    std::unique_ptr<rhi::Pipeline> skinned_pbr_;
    std::unique_ptr<rhi::Pipeline> skinned_pbr_double_;
    // 蒙皮 Toon 管线（skinned.vert + toon.frag）：色阶/边缘光与普通网格一致
    std::unique_ptr<rhi::Pipeline> skinned_toon_;
    std::unique_ptr<rhi::Pipeline> skinned_toon_double_;
    std::unique_ptr<rhi::Pipeline> skinned_toon_transparent_;
    std::unique_ptr<rhi::Pipeline> skinned_toon_transparent_culled_;
    std::unique_ptr<rhi::Pipeline> skinned_instanced_toon_;
    std::unique_ptr<rhi::Pipeline> skinned_instanced_toon_double_;
    std::vector<std::unique_ptr<rhi::Buffer>> skinned_instance_buffers_;
    std::uint32_t skinned_instance_capacity_ = 0;
    std::vector<glm::mat4> skinned_instance_matrices_;
    std::unique_ptr<rhi::Pipeline> skinned_shadow_pipeline_;
    std::unique_ptr<rhi::Pipeline> shadow_instanced_pipeline_;
    // cube 探针 GGX 预过滤（Rgba8Srgb / Bgra8Srgb 两种附件格式）
    std::unique_ptr<rhi::Pipeline> probe_prefilter_rgba_pipeline_;
    std::unique_ptr<rhi::Pipeline> probe_prefilter_bgra_pipeline_;
    std::vector<std::unique_ptr<rhi::Buffer>> shadow_instance_buffers_;
    std::uint32_t shadow_instance_capacity_ = 0;
    std::vector<glm::mat4> shadow_instance_matrices_;
    std::vector<InstanceKey> shadow_instance_keys_;
    std::vector<InstanceGroup> shadow_instance_groups_;
    std::vector<std::pair<Mesh*, std::size_t>> shadow_single_items_;  // 未入批次的网格
    std::vector<std::pair<std::size_t, std::size_t>> shadow_group_ranges_;  // (start, count)
    std::vector<Mesh*> shadow_item_meshes_;
    std::vector<glm::mat4> shadow_item_models_;
    // alpha 裁剪贴图（nullptr = 不透明，绑定白纹理）；与 shadow_item_meshes_ 等长
    std::vector<rhi::Texture*> shadow_item_albedos_;
    // alpha cutoff 的 1x1 纹理；与 shadow_item_meshes_ 等长
    std::vector<rhi::Texture*> shadow_item_cutoffs_;
    std::vector<bool> shadow_item_in_batch_;
    std::unordered_set<Mesh*> shadow_instanced_meshes_;
    std::vector<glm::mat4> joint_scratch_;
    // 3x4 压缩后的关节上传缓冲（每骨骼 3 个 vec4）
    std::vector<glm::vec4> joint_upload_;
    bool environment_set_ = false;
    glm::mat4 light_view_projection_{1.0f};  // 阴影 pass 当前级联矩阵（临时）
    std::array<glm::mat4, kCascadeCount> cascade_matrices_{};
    glm::vec4 cascade_splits_{0.0f};
    float shadow_distance_ = 80.0f;
    static constexpr std::size_t kMaxPointLights = 16;
    std::array<PointLight, kMaxPointLights> point_lights_{};
    std::size_t point_light_count_ = 0;
    float time_seconds_ = 0.0f;
    std::optional<rhi::RenderTargetFormat> scene_format_;
    bool shadow_ready_ = false;
    Material default_material_;

    glm::vec3 sun_direction_{-0.35f, 0.85f, 0.4f};
    glm::vec3 sun_color_{1.0f, 0.96f, 0.88f};
    float sun_intensity_ = 1.15f;
    glm::vec3 ambient_{0.16f, 0.19f, 0.24f};
    glm::vec3 fog_color_{0.62f, 0.68f, 0.75f};
    float fog_density_ = 0.0f;
    float fog_height_falloff_ = 0.08f;
    float fog_start_ = 20.0f;

    // 每帧复用，避免热路径分配
    std::vector<DrawItem> opaque_items_;
    std::vector<DrawItem> transparent_items_;
    // 大场景收集缓存：实体数 >= kLargeSceneThreshold 且场景未增删（revision 不变）时，
    // 复用实体/组件快照，每帧只做视锥测试与绘制项组装。Transform 每帧对比快照：
    // 未变（静态）复用缓存矩阵；变化时重算。粗剔除用实体原点球（半径含局部包围球
    // 中心偏移，旋转无关），不可见实体不构造模型矩阵（10 万动态实体只剩可见的 ~4%）。
    // 组件/网格/材质替换由 refreshCachedItem 每帧校验并就地重算（实体指针与组件
    // 存活由 Scene::revision 保证：增删会重建整表）。
    static constexpr std::size_t kLargeSceneThreshold = 5000;
    struct CachedItem {
        life::Handle<scene::Entity> handle_{};
        const scene::Entity* entity_ = nullptr;  // 实体存活期间稳定（revision 保证）
        const MeshComponent* mesh_component_ = nullptr;
        const Mesh* mesh_ = nullptr;
        const Material* material_ = nullptr;
        glm::vec3 position_{0.0f};  // 构建时的 Transform 快照（未变检测）
        glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 scale_{1.0f};
        glm::mat4 model_{1.0f};
        glm::vec3 world_center_{0.0f};
        float world_radius_ = 0.0f;
        float coarse_radius_ = 0.0f;  // 实体原点粗剔除球半径（含局部中心偏移）
        int cell_x_ = 0;               // 所在空间网格单元（静态/动态统一分桶）
        int cell_y_ = 0;
        int cell_z_ = 0;
        bool gridded_ = false;
    };
    // 缓存项运行时校验：组件/网格/材质被替换时就地重算快照；
    // 返回 false 表示实体已无网格组件（跳过渲染）
    [[nodiscard]] bool refreshCachedItem(CachedItem& item);

    std::vector<CachedItem> collect_cache_;
    // 句柄 → 缓存项下标（增量增删；swap-and-pop 移除）
    std::unordered_map<life::Handle<scene::Entity>, std::size_t, EntityHandleHash>
        collect_cache_index_;
    // 蒙皮实体句柄（大场景缓存维护；渲染时只遍历该列表，避免每帧全场景扫描）
    std::vector<life::Handle<scene::Entity>> skinned_entities_;
    // 静态实体空间网格：单元键 → 实体句柄；动态实体单独列表
    struct GridKey {
        int x_ = 0;
        int y_ = 0;
        int z_ = 0;
        friend bool operator==(const GridKey&, const GridKey&) = default;
    };
    struct GridKeyHash {
        std::size_t operator()(const GridKey& key) const noexcept {
            return (static_cast<std::size_t>(static_cast<std::uint32_t>(key.x_)) * 73856093U) ^
                   (static_cast<std::size_t>(static_cast<std::uint32_t>(key.y_)) * 19349663U) ^
                   (static_cast<std::size_t>(static_cast<std::uint32_t>(key.z_)) * 83492791U);
        }
    };
    struct GridCell {
        glm::vec3 center_{0.0f};
        // 单元内实体的最大粗剔除半径：单元球必须扩张，否则大网格在视锥边缘
        // 会被单元外接球错误剔除
        float max_radius_ = 0.0f;
        std::vector<life::Handle<scene::Entity>> handles_;
    };
    std::unordered_map<GridKey, GridCell, GridKeyHash> static_grid_;
    std::vector<life::Handle<scene::Entity>> dynamic_entities_;
    float grid_cell_size_ = 64.0f;
    GridKey cellKeyFor(const glm::vec3& position) const noexcept {
        return GridKey{static_cast<int>(std::floor(position.x / grid_cell_size_)),
                       static_cast<int>(std::floor(position.y / grid_cell_size_)),
                       static_cast<int>(std::floor(position.z / grid_cell_size_))};
    }
    void removeFromStaticGrid(const glm::vec3& position, life::Handle<scene::Entity> handle);
    // 每帧更新动态实体的网格归属（移动跨单元时迁移）；静态实体不更新
    void updateDynamicGrid();
    std::size_t collect_cache_entity_count_ = 0;
    std::uint64_t collect_cache_revision_ = 0;
    bool collect_cache_valid_ = false;
    std::uintptr_t next_lod_tag_ = 1;
    std::vector<SkinnedDrawItem> skinned_items_;
    std::vector<const SkinnedDrawItem*> transparent_skinned_;
    std::vector<TransparentUnit> transparent_units_;
    TransparentSorter* transparent_sorter_ = nullptr;
    std::vector<float> transparent_sort_depths_;
    std::vector<std::uint32_t> transparent_sort_order_;
    std::vector<std::uint8_t> transparent_sort_marks_;
    std::vector<TransparentUnit> transparent_units_reordered_;
    // 当前 collect 使用的场景（仅 render/renderShadow/prepareClusterCulling/renderVelocity 期间有效）
    const scene::Scene* active_scene_ = nullptr;
    // 收集缓存中带父级的实体（不进入空间网格，每帧用世界矩阵单独处理）
    std::vector<life::Handle<scene::Entity>> hierarchy_cached_entities_;

    // 实例化：每帧分组、实例矩阵缓冲（帧槽双缓冲，按需扩容）
    static constexpr std::uint32_t kInstanceCapacityInitial = 8192;
    // 间接绘制命令布局（与 VkDrawIndexedIndirectCommand 一致，20 字节）
    struct ClusterIndirectCommand {
        std::uint32_t index_count_ = 0;
        std::uint32_t instance_count_ = 1;
        std::uint32_t first_index_ = 0;
        std::int32_t vertex_offset_ = 0;
        std::uint32_t first_instance_ = 0;
    };
    static_assert(sizeof(ClusterIndirectCommand) == 20, "间接绘制命令必须 20 字节");
    // 每帧槽的间接命令缓冲（单实体可见 cluster 上限）
    std::vector<ClusterIndirectCommand> cluster_commands_;
    std::array<InstancedPipelineSet, 3> instanced_pipelines_{};
    std::vector<std::unique_ptr<rhi::Buffer>> instance_buffers_;
    std::uint32_t instance_capacity_ = 0;
    // 粒子：共享单位 quad/索引 + 每帧槽实例缓冲
    std::unique_ptr<rhi::Pipeline> particle_pipeline_;
    // 速度缓冲：当前/上一帧模型矩阵差，输出 UV 空间运动矢量
    std::unique_ptr<rhi::Pipeline> velocity_pipeline_;
    std::unique_ptr<rhi::Pipeline> velocity_skinned_pipeline_;
    std::unique_ptr<rhi::Pipeline> velocity_pipeline_depth_;
    std::unique_ptr<rhi::Pipeline> velocity_skinned_pipeline_depth_;
    glm::mat4 previous_view_projection_{1.0f};
    bool has_previous_view_projection_ = false;
    // 键 = 实体句柄 (generation << 32 | index)：槽位复用不会产生假历史
    std::unordered_map<std::uint64_t, glm::mat4> previous_models_;
    std::unique_ptr<rhi::Buffer> particle_quad_buffer_;
    // 透明逐三角形排序：每帧槽一个动态索引缓冲，按 item 连续分配偏移
    std::vector<std::unique_ptr<rhi::Buffer>> transparent_sorted_index_buffers_;
    std::uint32_t transparent_sorted_index_capacity_ = 0;
    std::uint32_t transparent_sorted_index_offset_ = 0;
    std::vector<std::uint32_t> transparent_sort_indices_;
    std::vector<std::pair<float, std::uint32_t>> transparent_sort_triangles_;
    std::unique_ptr<rhi::Buffer> particle_index_buffer_;
    std::vector<std::unique_ptr<rhi::Buffer>> particle_instance_buffers_;
    std::uint32_t particle_instance_capacity_ = 0;
    std::vector<ParticleInstance> particle_instances_scratch_;
    static constexpr std::uint32_t kParticleCapacityInitial = 256;
    const ParticleSystem* particle_system_ = nullptr;
    Texture* particle_texture_ = nullptr;
    rhi::Texture* particle_depth_texture_ = nullptr;
    std::vector<InstanceKey> instance_keys_;
    std::vector<InstanceGroup> instance_groups_;
    // 实例变换：模型矩阵 + 逆转置法线矩阵（非均匀缩放正确）
    struct InstanceTransform {
        glm::mat4 model_{1.0f};
        glm::mat4 normal_{1.0f};
    };
    std::vector<InstanceTransform> instance_transforms_;
    static InstanceTransform makeInstanceTransform(const glm::mat4& model);
    std::vector<bool> item_in_batch_;
    bool instancing_enabled_ = true;

    // 透明实例化：独立实例缓冲（组内按距离降序，近似保持从远到近）
    std::vector<std::unique_ptr<rhi::Buffer>> transparent_instance_buffers_;
    std::uint32_t transparent_instance_capacity_ = 0;
    std::vector<InstanceKey> transparent_instance_keys_;
    std::vector<InstanceGroup> transparent_instance_groups_;
    std::vector<InstanceTransform> transparent_instance_transforms_;
    std::vector<bool> transparent_item_in_batch_;
    // 阴影 pass 的蒙皮槽位（组件指针 → 关节缓冲偏移），每帧重建
    std::unordered_map<const SkinnedMeshComponent*, std::uint32_t> shadow_skinned_offsets_;
    // 蒙皮阴影收集结果（每帧重建，级联循环只遍历该列表，避免 4 级联反复遍历场景）
    std::vector<std::pair<const SkinnedMeshComponent*, glm::mat4>> shadow_skinned_items_;
    RendererStats last_stats_{};
};

} // namespace ow::gfx
