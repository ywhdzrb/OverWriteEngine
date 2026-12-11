// 屏幕空间 SDF GI 通道实现。

#include "ow/gfx/gi_pass.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <fstream>
#include <span>
#include <stdexcept>
#include <vector>

#include <glm/gtc/matrix_inverse.hpp>

namespace ow::gfx {
namespace {

struct WorldVoxelPush {
    glm::mat4 inv_view_projection_{1.0f};
    glm::vec4 bounds_min_{0.0f};
    glm::vec4 bounds_size_{1.0f};
    glm::uvec2 extent_{0, 0};
    std::uint32_t resolution_ = 32;
};
static_assert(sizeof(WorldVoxelPush) == 108, "世界 GI 体素 push 常量布局");

struct WorldStorePush {
    glm::uvec2 extent_{0, 0};
    std::uint32_t resolution_ = 32;
};
static_assert(sizeof(WorldStorePush) == 12, "世界 GI 写入 push 常量布局");

// 世界 GI 未初始化体素补光：与 gi_world_fill.comp 的 push constant 对齐
struct WorldFillPush {
    glm::vec4 bounds_min_{0.0f};
    glm::vec4 bounds_size_{1.0f};
    std::uint32_t resolution_ = 64;
    std::uint32_t pad_[3]{0, 0, 0};
    glm::vec4 ambient_{0.12f, 0.13f, 0.15f, 1.0f};
};
static_assert(sizeof(WorldFillPush) == 64, "世界 GI 补光 push 常量布局");

std::vector<std::byte> readBinary(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error(std::format("无法打开着色器文件：{}", path));
    }
    const std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> buffer(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
        throw std::runtime_error(std::format("读取着色器文件失败：{}", path));
    }
    return buffer;
}

} // namespace

GiPass::GiPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent)
    : device_(device), extent_(extent) {
    // 每帧槽一份 uniform 缓冲与描述符集，避免覆盖在途帧仍在读取的数据
    const std::uint32_t frame_slots = std::max(device_.frameSlotCount(), 1U);
    uniform_buffers_.resize(frame_slots);
    uniform_sets_.resize(frame_slots);
    const Uniforms initial{};
    for (std::uint32_t slot = 0; slot < frame_slots; ++slot) {
        rhi::BufferDesc uniform_desc{};
        uniform_desc.usage_ = rhi::BufferUsage::Uniform;
        uniform_desc.dynamic_ = true;
        uniform_desc.data_ = std::as_bytes(std::span(&initial, 1));
        uniform_buffers_[slot] = device_.createBuffer(uniform_desc);
        uniform_sets_[slot] = device_.createPassUniformSet(*uniform_buffers_[slot]);
    }

    // 零发射体积：默认让所有既有调用方保持无自发光。
    // 用 32³ 而不是 1³：RHI 的 1×1×1 3D 纹理在部分驱动/验证层下
    // 与 sampler3D 组合会触发描述符集绑定告警。
    {
        std::vector<float> zeros(32U * 32U * 32U * 4U, 0.0f);
        rhi::TextureDesc desc{};
        desc.size_ = {32, 32};
        desc.format_ = rhi::TextureFormat::Rgba32Float;
        desc.pixels_ = std::as_bytes(std::span(zeros));
        desc.volume_ = true;
        desc.depth_ = 32;
        desc.generateMipmaps_ = false;
        emission_fallback_ = device_.createTexture(desc);
    }

    createTargets();
    createPipelines(shader_dir);
}

GiPass::~GiPass() = default;

void GiPass::resize(const rhi::Extent2D& extent) {
    if (extent.width_ == extent_.width_ && extent.height_ == extent_.height_) {
        return;
    }
    extent_ = extent;
    createTargets();
    resetHistory();
}

void GiPass::resetHistory() noexcept {
    frame_index_ = 0;
    has_previous_ = false;
}

std::uint32_t GiPass::frameSlotCount() const noexcept {
    return static_cast<std::uint32_t>(uniform_buffers_.size());
}

void GiPass::createTargets() {
    const auto make_target = [&]() {
        rhi::RenderTargetDesc desc{};
        desc.size_ = extent_;
        // GI 是线性辐射度，路径追踪多反弹可能超过 1.0：用半浮点避免每帧钳制
        desc.format_ = rhi::RenderTargetFormat::Rgba16Float;
        return device_.createRenderTarget(desc);
    };
    current_ = make_target();
    history_a_ = make_target();
    history_b_ = make_target();
    history_ = history_a_.get();
    has_previous_ = false;
    frame_index_ = 0;

    createWorldGiTargets();
}

void GiPass::createWorldGiTargets() {
    // 世界 GI 缓存：每帧槽一张 3D storage 纹理 + 屏幕体素索引缓冲
    const std::uint32_t frame_slots = std::max(device_.frameSlotCount(), 1U);
    const std::uint32_t resolution = world_gi_resolution_;
    std::vector<float> zeros(static_cast<std::size_t>(resolution) * resolution *
                                 resolution * 4U,
                             0.0f);
    rhi::TextureDesc world_desc{};
    world_desc.size_ = {resolution, resolution};
    world_desc.format_ = rhi::TextureFormat::Rgba32Float;
    world_desc.pixels_ = std::as_bytes(std::span(zeros));
    world_desc.volume_ = true;
    world_desc.depth_ = resolution;
    world_desc.storage_ = true;
    world_desc.generateMipmaps_ = false;
    // 材质按 [0,1] 包围盒 UV 采样，重复寻址会把边界 uv=1 回绕到 0 采错体素
    world_desc.address_u_ = rhi::SamplerAddressMode::ClampToEdge;
    world_desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
    world_desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
    world_gi_textures_.resize(frame_slots);
    world_voxel_buffers_.resize(frame_slots);
    for (std::uint32_t slot = 0; slot < frame_slots; ++slot) {
        world_gi_textures_[slot] =
            std::make_shared<Texture>(device_.createTexture(world_desc));
        rhi::BufferDesc buffer_desc{};
        buffer_desc.usage_ = rhi::BufferUsage::Storage;
        buffer_desc.size_ = extent_.width_ * extent_.height_ * 4U;
        world_voxel_buffers_[slot] = device_.createBuffer(buffer_desc);
    }
}

void GiPass::setWorldGiBounds(const glm::vec3& min, const glm::vec3& size,
                              std::uint32_t resolution) {
    if (!std::isfinite(min.x) || !std::isfinite(min.y) || !std::isfinite(min.z) ||
        !std::isfinite(size.x) || !std::isfinite(size.y) || !std::isfinite(size.z) ||
        size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f) {
        throw std::invalid_argument("世界 GI 包围盒必须是有限正尺寸");
    }
    if (resolution < 16U || resolution > 128U) {
        throw std::invalid_argument("世界 GI 分辨率必须在 16..128");
    }
    if (min == world_gi_min_ && size == world_gi_size_ &&
        resolution == world_gi_resolution_) {
        return;
    }
    world_gi_min_ = min;
    world_gi_size_ = size;
    world_gi_resolution_ = resolution;
    createWorldGiTargets();
}

void GiPass::createPipelines(std::string_view shader_dir) {
    const std::vector<std::byte> fullscreen_vertex =
        readBinary(std::format("{}/fullscreen.vert.spv", shader_dir));

    const auto make_fullscreen = [&](const std::vector<std::byte>& fragment) {
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = fullscreen_vertex;
        desc.fragmentShader_ = fragment;
        desc.vertexLayout_ = {};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.color_format_ = rhi::RenderTargetFormat::Rgba16Float;
        return device_.createPipeline(desc);
    };

    screen_pipeline_ = make_fullscreen(readBinary(std::format("{}/gi_screen.frag.spv", shader_dir)));
    reproject_pipeline_ =
        make_fullscreen(readBinary(std::format("{}/gi_reproject.frag.spv", shader_dir)));

    // 世界缓存：① 深度 → 体素索引；② 屏幕 GI → 3D 纹理
    const std::vector<std::byte> voxel_code =
        readBinary(std::format("{}/gi_world_voxel.comp.spv", shader_dir));
    rhi::ComputePipelineDesc voxel_desc{};
    voxel_desc.computeShader_ = voxel_code;
    voxel_desc.storage_buffer_count_ = 1;
    voxel_desc.sampled_texture_ = true;
    voxel_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(WorldVoxelPush));
    world_voxel_pipeline_ = device_.createComputePipeline(voxel_desc);

    const std::vector<std::byte> store_code =
        readBinary(std::format("{}/gi_world_store.comp.spv", shader_dir));
    rhi::ComputePipelineDesc store_desc{};
    store_desc.computeShader_ = store_code;
    store_desc.storage_buffer_count_ = 1;
    store_desc.storage_image_count_ = 1;
    store_desc.sampled_texture_ = true;
    store_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(WorldStorePush));
    world_store_pipeline_ = device_.createComputePipeline(store_desc);

    // 未初始化体素补光：每帧全量 dispatch（已初始化体素亚像素级跳过）
    const std::vector<std::byte> fill_code =
        readBinary(std::format("{}/gi_world_fill.comp.spv", shader_dir));
    rhi::ComputePipelineDesc fill_desc{};
    fill_desc.computeShader_ = fill_code;
    fill_desc.storage_buffer_count_ = 0;
    fill_desc.storage_image_count_ = 1;
    fill_desc.sampled_texture_ = true;
    fill_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(WorldFillPush));
    world_fill_pipeline_ = device_.createComputePipeline(fill_desc);
}

void GiPass::renderWorldGi(rhi::CommandList& commands, rhi::Texture& depth,
                           const glm::mat4& view_projection, rhi::Texture& sdf_texture) {
    if (world_voxel_pipeline_ == nullptr || world_store_pipeline_ == nullptr ||
        world_gi_textures_.empty()) {
        return;
    }
    const std::uint32_t frame_slot =
        std::min(device_.frameSlot(), frameSlotCount() - 1U);
    if (world_voxel_buffers_[frame_slot] == nullptr ||
        world_gi_textures_[frame_slot] == nullptr) {
        return;
    }
    const std::uint32_t groups_x = (extent_.width_ + 7U) / 8U;
    const std::uint32_t groups_y = (extent_.height_ + 7U) / 8U;

    // 场景材质可能在本帧早先采样过该纹理：先插入屏障再写
    commands.computeBarrier();
    WorldVoxelPush voxel_push{};
    voxel_push.inv_view_projection_ = glm::inverse(view_projection);
    voxel_push.bounds_min_ = glm::vec4(world_gi_min_, 0.0f);
    voxel_push.bounds_size_ = glm::vec4(world_gi_size_, 0.0f);
    voxel_push.extent_ = {extent_.width_, extent_.height_};
    voxel_push.resolution_ = world_gi_resolution_;
    commands.bindComputePipeline(*world_voxel_pipeline_);
    commands.bindComputeStorageBuffer(*world_voxel_buffers_[frame_slot], 0, 0);
    commands.bindComputeTexture(depth, 1);
    commands.pushConstants(&voxel_push, static_cast<std::uint32_t>(sizeof(voxel_push)));
    commands.dispatch(groups_x, groups_y, 1);
    commands.computeBarrier();

    WorldStorePush store_push{};
    store_push.extent_ = {extent_.width_, extent_.height_};
    store_push.resolution_ = world_gi_resolution_;
    commands.bindComputePipeline(*world_store_pipeline_);
    commands.bindComputeStorageBuffer(*world_voxel_buffers_[frame_slot], 0, 0);
    commands.bindComputeStorageImage(world_gi_textures_[frame_slot]->rhiTexture(), 1, 0);
    commands.bindComputeTexture(result(), 1);
    commands.pushConstants(&store_push, static_cast<std::uint32_t>(sizeof(store_push)));
    commands.dispatch(groups_x, groups_y, 1);
    commands.computeBarrier();

    // 从未进入视锥的体素用 SDF 反照率 × 环境色补光，避免返回相机时全黑
    if (world_fill_pipeline_ != nullptr) {
        WorldFillPush fill_push{};
        fill_push.bounds_min_ = glm::vec4(world_gi_min_, 0.0f);
        fill_push.bounds_size_ = glm::vec4(world_gi_size_, 0.0f);
        fill_push.resolution_ = world_gi_resolution_;
        commands.bindComputePipeline(*world_fill_pipeline_);
        commands.bindComputeStorageImage(world_gi_textures_[frame_slot]->rhiTexture(), 0,
                                         0);
        commands.bindComputeTexture(sdf_texture, 1);
        commands.pushConstants(&fill_push,
                               static_cast<std::uint32_t>(sizeof(fill_push)));
        const std::uint32_t groups =
            (world_gi_resolution_ + 7U) / 8U;
        commands.dispatch(groups, groups, groups);
        commands.computeBarrier();
    }
}

void GiPass::render(rhi::CommandList& commands, rhi::Texture& depth, rhi::Texture& sdf_texture,
                    const glm::vec3& sdf_bounds_min, const glm::vec3& sdf_bounds_size,
                    const glm::mat4& view_projection, const glm::vec3& camera_position,
                    rhi::Texture* emission_texture) {
    const rhi::Extent2D depth_extent = depth.size();
    if (depth_extent.width_ != extent_.width_ || depth_extent.height_ != extent_.height_) {
        throw std::runtime_error("GiPass：深度缓冲尺寸与 GI 目标不一致");
    }

    Uniforms uniforms{};
    uniforms.inv_view_projection_ = glm::inverse(view_projection);
    uniforms.prev_view_projection_ = has_previous_ ? previous_view_projection_ : view_projection;
    uniforms.sdf_bounds_min_ = glm::vec4(sdf_bounds_min, 0.0f);
    uniforms.sdf_bounds_size_ = glm::vec4(sdf_bounds_size, 0.0f);
    uniforms.camera_position_ = glm::vec4(camera_position, 1.0f);
    // 首帧直接采用当前帧；之后 1/n 收敛。最低当前帧权重随运动量变化：
    // 静止 0.02（约 50 帧历史，压住每帧随机采样的闪烁），
    // 快速移动 0.65（快速丢弃错位历史，避免重投影拖影/果冻）
    // 快速移动时几乎完全丢弃历史：重投影/世界 GI 的滞后在运动中会呈现
    // 为沿运动方向的拖影（果冻），运动时宁可接受噪声也不能拖
    const float min_weight = 0.006f + frame_motion_ * 0.894f;
    const float current_weight =
        has_previous_ ? std::max(1.0f / static_cast<float>(frame_index_ + 1U), min_weight)
                      : 1.0f;
    uniforms.params_ = glm::vec4(static_cast<float>(frame_index_) * 0.6180339f, intensity_,
                                 reprojection_enabled_ ? 1.0f : 0.0f, current_weight);
    // y = 最大追踪距离：由 SDF 包围盒决定，避免大场景炉膛被固定 3.5m 截断
    const float max_trace_distance =
        std::max(3.5f, glm::length(sdf_bounds_size) * 1.1f);
    uniforms.trace_params_ =
        glm::vec4(static_cast<float>(bounce_count_), max_trace_distance, 0.0f, 0.0f);
    uniforms.screen_ = glm::vec4(static_cast<float>(extent_.width_),
                                 static_cast<float>(extent_.height_),
                                 1.0f / static_cast<float>(extent_.width_),
                                 1.0f / static_cast<float>(extent_.height_));
    const std::uint32_t frame_slot = std::min(device_.frameSlot(), frameSlotCount() - 1U);
    uniform_buffers_[frame_slot]->update(std::as_bytes(std::span(&uniforms, 1)));

    rhi::RenderTarget* current_target = current_.get();

    // ① 当前帧 GI：深度 + SDF → GI 目标
    {
        rhi::RenderPassDesc pass{};
        rhi::RenderTarget* targets[] = {current_target};
        pass.color_targets_ = targets;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(pass);
        commands.bindPipeline(*screen_pipeline_);
        commands.bindPassUniformSet(*uniform_sets_[frame_slot]);
        commands.bindTexture(depth, rhi::TextureSlot::Albedo);
        commands.bindTexture(sdf_texture, rhi::TextureSlot::Sdf);
        commands.bindTexture(emission_texture != nullptr ? *emission_texture
                                                         : *emission_fallback_,
                             rhi::TextureSlot::Emissive);
        commands.draw(3);
        commands.endPass();
    }

    // 首帧历史目标尚未使用过（布局未定义）：先清空一次，使其转为可采样布局。
    // 否则重投影 pass 采样历史会违反描述符布局要求（VUID-vkCmdDraw-None-09600）。
    if (!has_previous_) {
        rhi::RenderPassDesc init_pass{};
        rhi::RenderTarget* init_targets[] = {history_};
        init_pass.color_targets_ = init_targets;
        init_pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(init_pass);
        commands.endPass();
    }

    // ② 重投影累积：当前 GI + 历史 → 另一张历史目标（双缓冲避免读写同一纹理）
    rhi::RenderTarget* history_source = history_;
    rhi::RenderTarget* output =
        (history_source == history_a_.get()) ? history_b_.get() : history_a_.get();
    {
        rhi::RenderPassDesc pass{};
        rhi::RenderTarget* targets[] = {output};
        pass.color_targets_ = targets;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        commands.beginPass(pass);
        commands.bindPipeline(*reproject_pipeline_);
        commands.bindPassUniformSet(*uniform_sets_[frame_slot]);
        commands.bindTexture(depth, rhi::TextureSlot::Albedo);
        commands.bindTexture(*current_target, rhi::TextureSlot::Normal);
        commands.bindTexture(*history_source, rhi::TextureSlot::MetallicRoughness);
        commands.draw(3);
        commands.endPass();
    }

    history_ = output;
    renderWorldGi(commands, depth, view_projection, sdf_texture);
    previous_view_projection_ = view_projection;
    has_previous_ = true;
    ++frame_index_;
}

rhi::Texture& GiPass::result() noexcept {
    return *history_;
}

rhi::Texture& GiPass::current() noexcept {
    return *current_;
}

} // namespace ow::gfx
