// 2D 精灵批处理实现：共享 quad + 64 字节实例，整批一次实例化绘制。

#include "ow/gfx/sprite_batch.hpp"

#include "ow/gfx/texture.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace ow::gfx {
namespace {

struct SpritePushConstants {
    glm::mat4 projection{1.0f};
    glm::vec4 clip_rect{0.0f};
};

std::vector<std::byte> readBinaryFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开 SPIR-V：" + path);
    }
    const auto size = static_cast<std::size_t>(input.tellg());
    input.seekg(0);
    std::vector<std::byte> data(size);
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

// binding 0 = 共享 quad 顶点（0..1），binding 1 = 每精灵实例
constexpr std::array<rhi::VertexAttribute, 7> kSpriteAttributes{{
    {.location_ = 0, .offset_ = 0, .componentCount_ = 2,
     .format_ = rhi::VertexFormat::Float, .binding_ = 0},
    {.location_ = 1, .offset_ = 0, .componentCount_ = 2,
     .format_ = rhi::VertexFormat::Float, .binding_ = 1},
    {.location_ = 2, .offset_ = 8, .componentCount_ = 2,
     .format_ = rhi::VertexFormat::Float, .binding_ = 1},
    {.location_ = 3, .offset_ = 16, .componentCount_ = 2,
     .format_ = rhi::VertexFormat::Float, .binding_ = 1},
    {.location_ = 4, .offset_ = 24, .componentCount_ = 1,
     .format_ = rhi::VertexFormat::Float, .binding_ = 1},
    {.location_ = 5, .offset_ = 32, .componentCount_ = 4,
     .format_ = rhi::VertexFormat::Float, .binding_ = 1},
    {.location_ = 6, .offset_ = 48, .componentCount_ = 4,
     .format_ = rhi::VertexFormat::Float, .binding_ = 1},
}};

} // namespace

SpriteBatch::SpriteBatch(rhi::Device& device, std::string_view shader_dir,
                         std::uint32_t max_sprites,
                         std::optional<rhi::RenderTargetFormat> color_format,
                         std::uint32_t sample_count)
    : device_(device), max_sprites_(max_sprites) {
    if (max_sprites_ == 0) {
        throw std::runtime_error("SpriteBatch 容量必须大于 0");
    }
    const std::string dir(shader_dir);
    const std::vector<std::byte> vertex_shader = readBinaryFile(dir + "/sprite.vert.spv");
    const std::vector<std::byte> fragment_shader = readBinaryFile(dir + "/sprite.frag.spv");

    // 共享 quad：corner 0..1，索引组成两个三角形
    constexpr float kQuadVertices[] = {
        0.0f, 0.0f,
        1.0f, 0.0f,
        1.0f, 1.0f,
        0.0f, 1.0f,
    };
    constexpr std::uint32_t kQuadIndices[] = {0, 1, 2, 0, 2, 3};

    rhi::BufferDesc vertex_desc{};
    vertex_desc.usage_ = rhi::BufferUsage::Vertex;
    vertex_desc.data_ = std::as_bytes(std::span(kQuadVertices));
    vertex_buffer_ = device_.createBuffer(vertex_desc);

    rhi::BufferDesc index_desc{};
    index_desc.usage_ = rhi::BufferUsage::Index;
    index_desc.data_ = std::as_bytes(std::span(kQuadIndices));
    index_buffer_ = device_.createBuffer(index_desc);

    rhi::BufferDesc instance_desc{};
    instance_desc.usage_ = rhi::BufferUsage::Vertex;
    instance_desc.size_ = max_sprites_ * sizeof(Instance);
    instance_desc.dynamic_ = true;
    instance_buffer_ = device_.createBuffer(instance_desc);

    instances_.resize(max_sprites_);
    entries_.reserve(max_sprites_);

    rhi::VertexLayout layout{};
    layout.stride_ = 2 * sizeof(float);
    layout.attributes_ = kSpriteAttributes;
    layout.instance_stride_ = sizeof(Instance);

    rhi::PipelineDesc pipeline_desc{};
    pipeline_desc.vertexShader_ = vertex_shader;
    pipeline_desc.fragmentShader_ = fragment_shader;
    pipeline_desc.vertexLayout_ = layout;
    pipeline_desc.pushConstantSize_ = sizeof(SpritePushConstants);
    pipeline_desc.pushConstantsToFragment_ = true;
    pipeline_desc.texture_ = true;
    pipeline_desc.blend_ = true;
    pipeline_desc.depthTest_ = false;
    pipeline_desc.depthWrite_ = false;
    pipeline_desc.cullBack_ = false;
    pipeline_desc.color_format_ = color_format;
    pipeline_desc.sample_count_ = sample_count;
    pipeline_ = device_.createPipeline(pipeline_desc);
}

SpriteBatch::~SpriteBatch() = default;

void SpriteBatch::begin(rhi::CommandList& commands, const Camera& camera, Texture& texture) {
    if (active_) {
        throw std::runtime_error("SpriteBatch::begin 重复调用");
    }
    commands_ = &commands;
    default_texture_ = &texture;
    projection_ = camera.projectionMatrix();
    entries_.clear();
    clip_rect_ = glm::vec4{0.0f};
    active_ = true;
}

void SpriteBatch::setClipRect(const glm::vec4& rect) noexcept {
    clip_rect_ = rect;
}

void SpriteBatch::draw(const Sprite& sprite) {
    if (default_texture_ == nullptr) {
        throw std::runtime_error("SpriteBatch::draw 缺少默认纹理");
    }
    draw(sprite, *default_texture_);
}

void SpriteBatch::draw(const Sprite& sprite, Texture& texture) {
    if (!active_) {
        throw std::runtime_error("SpriteBatch::draw 必须在 begin/end 之间调用");
    }
    if (entries_.size() >= max_sprites_) {
        throw std::runtime_error("SpriteBatch 容量不足");
    }
    entries_.push_back(Entry{sprite, &texture});
}

void SpriteBatch::end() {
    if (!active_) {
        throw std::runtime_error("SpriteBatch::end 没有对应的 begin");
    }
    active_ = false;
    if (entries_.empty()) {
        return;
    }
    // 按层稳定排序：同层保持提交顺序
    std::stable_sort(entries_.begin(), entries_.end(),
                     [](const Entry& a, const Entry& b) {
                         return a.sprite_.layer_ < b.sprite_.layer_;
                     });
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Sprite& sprite = entries_[i].sprite_;
        instances_[i] = Instance{sprite.position_, sprite.size_, sprite.anchor_,
                                 sprite.rotation_, 0.0f, sprite.color_, sprite.uv_};
    }
    instance_buffer_->updateRange(
        std::as_bytes(std::span(instances_.data(), entries_.size())), 0);

    commands_->bindPipeline(*pipeline_);
    const SpritePushConstants push{projection_, clip_rect_};
    commands_->pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    commands_->bindVertexBuffer(*vertex_buffer_);
    commands_->bindIndexBuffer(*index_buffer_);

    // 排序后按纹理连续段合批：纹理切换拆成多次实例化绘制，保持层序
    std::size_t first = 0;
    while (first < entries_.size()) {
        Texture* texture = entries_[first].texture_;
        std::size_t last = first + 1;
        while (last < entries_.size() && entries_[last].texture_ == texture) {
            ++last;
        }
        commands_->bindTexture(texture->rhiTexture(), rhi::TextureSlot::Albedo);
        commands_->bindInstanceBuffer(
            *instance_buffer_,
            static_cast<std::uint32_t>(first * sizeof(Instance)));
        commands_->drawIndexedInstanced(6, static_cast<std::uint32_t>(last - first));
        first = last;
    }
}

std::uint32_t SpriteBatch::spriteCount() const noexcept {
    return static_cast<std::uint32_t>(entries_.size());
}

} // namespace ow::gfx
