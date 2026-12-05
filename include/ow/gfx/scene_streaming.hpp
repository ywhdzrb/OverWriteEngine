// 场景分块流送：按相机位置加载/卸载场景文件分块。
// 职责：大世界的区域流送——后台解析分块、主线程增量挂载、按引用计数释放资产。
// 设计：
//   - 分块 = 中心/触发半径/场景 JSON 文件（saveScene 格式）
//   - update() 主线程按距离决定加载/卸载；加载中（Loading）不重复提交
//   - 后台：loadSceneFile 到临时 Scene，按 ComponentRegistry 编解码提取每个实体的
//     全部已注册组件（JSON 文本，纯 CPU，不触碰 GPU/主场景）；未注册/无编解码的组件
//     跳过并告警
//   - 主线程：按注册名重建组件、恢复字段，再按资产名解析网格/材质引用（引用计数）
//   - 卸载：destroyEntity 全部实体并清空引用；引用归零时资产随 shared_ptr 释放
//   - 加载失败：状态回到 Unloaded，下个 update 可重试
// 线程安全：update/addCell 主线程调用；后台任务经 AsyncLoader 完成回调在主线程执行。
// 生命周期：析构自动 waitAll；scene/assets 必须活得比流送器久。

#pragma once

#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "ow/asset/async_loader.hpp"
#include "ow/scene/scene.hpp"

namespace ow {
class TaskScheduler;
}

namespace ow::rhi {
class Device;
}

namespace ow::asset {
class AssetManager;
}

namespace ow::gfx {

class Mesh;
class Material;

class StreamedMeshPool;

class SceneStreamer {
public:
    struct Stats {
        std::size_t loaded_cells_ = 0;
        std::size_t preloaded_cells_ = 0;  // 解析完成、未挂载（预热点）
        std::size_t loading_cells_ = 0;    // 后台解析中
        std::size_t queued_cells_ = 0;     // 等待优先级队列提交
        std::size_t entities_ = 0;
    };

    // 生命周期：scene 与 assets 必须晚于 SceneStreamer 销毁（析构会卸载
    // 全部分块并移除其独占资产）。
    SceneStreamer(TaskScheduler& scheduler, scene::Scene& scene,
                  asset::AssetManager& assets);
    ~SceneStreamer();

    SceneStreamer(const SceneStreamer&) = delete;
    SceneStreamer& operator=(const SceneStreamer&) = delete;
    SceneStreamer(SceneStreamer&&) = delete;
    SceneStreamer& operator=(SceneStreamer&&) = delete;

    // 后台资产准备：在加载器工作线程调用，返回一个在主线程执行的注册闭包。
    // 约定：回调内只做纯 CPU 准备（读文件/生成几何），不得触碰 GPU/AssetManager；
    // 返回的闭包在主线程创建 GPU 资源并注册，随后才解析实体资产引用。
    // step 每次 update 在时间预算内调用，返回 true 表示资产全部注册完毕。
    using AssetPrepareFn = std::function<std::function<bool(asset::AssetManager&)>()>;

    // 注册分块（仅登记，不加载）。
    // owned_assets 为分块独占的资产名：卸载时从 AssetManager 移除，
    // 最后一个引用释放即回收；prepare 在每次进入分块时自动重建资产。
    void addCell(const glm::vec3& center, float radius, std::string scene_file,
                 std::vector<std::string> owned_assets = {}, AssetPrepareFn prepare = {});

    // 引擎侧图元资产生成：分块没有 prepare 回调时，后台按资产名
    // "primitive:cube:<half>" 生成 CPU 网格，主线程经池分帧上传并注册。
    // 材质仍由应用预注册（按分块场景里的 material 名）。
    void setPrimitiveAssetSource(rhi::Device& device, StreamedMeshPool& pool) noexcept {
        primitive_device_ = &device;
        primitive_pool_ = &pool;
    }

    // 每帧主线程资产上传/注册时间预算（毫秒，默认 2ms）。
    // 分块资产 step 在预算内推进，超出预算的部分留到下一帧。
    void setAssetUploadBudgetMs(float budget_ms) noexcept {
        asset_budget_ms_ = budget_ms < 0.05f ? 0.05f : (budget_ms > 100.0f ? 100.0f : budget_ms);
    }
    [[nodiscard]] std::size_t cellCount() const noexcept;

    // 主线程每帧调用：相机位置 → 加载/预加载/卸载决策。
    // load_radius 内挂载；preload_radius 内后台解析（预热点，不挂载，进入加载半径后立即挂载）；
    // unload_radius 外卸载。preload_radius 会被提升到至少 load_radius。
    void update(const glm::vec3& camera_position, float load_radius, float preload_radius,
                float unload_radius);

    // 兼容旧接口：预加载半径 = 加载半径
    void update(const glm::vec3& camera_position, float load_radius, float unload_radius);

    // 等待全部在途分块加载（测试/关闭）
    void waitAll();

    [[nodiscard]] Stats stats() const noexcept;

private:
    struct MountSpec {
        scene::Transform transform_;
        bool visible_ = true;
        // 组件注册名 → 序列化 JSON 文本（后台按 ComponentRegistry 编解码提取，
        // 主线程按注册名重建；不再假设只有 MeshComponent）
        std::vector<std::pair<std::string, std::string>> components_;
    };

    enum class CellState { Unloaded, Queued, Preloading, Preloaded, Loaded };

    struct Cell {
        glm::vec3 center_{0.0f};
        float radius_ = 0.0f;
        std::string scene_file_;
        CellState state_ = CellState::Unloaded;
        // 后台解析完成后是否立即挂载（在加载半径内为 true）
        bool want_mount_ = false;
        // 预加载解析结果（Preloaded 时非空；命中加载半径后直接挂载，零等待）
        std::shared_ptr<std::vector<MountSpec>> specs_;
        // 实体组件的 shared_ptr 即资产引用计数：卸载销毁实体即释放
        std::vector<life::Handle<scene::Entity>> entities_;
        // 分块独占资产（卸载时从 AssetManager 移除）
        std::vector<std::string> owned_assets_;
        // 后台准备的资产注册闭包（主线程挂载前执行）
        AssetPrepareFn prepare_;
        std::function<bool(asset::AssetManager&)> pending_assets_;
    };

    // 每次 update 的自适应提交预算上限：待解析队列越长提交越多，
    // 但在途解析任务达到 kMaxInFlightPrepares 时暂停提交（避免后台过载）。
    static constexpr std::size_t kMaxSubmitsPerUpdate = 4;
    static constexpr std::size_t kMaxInFlightPrepares = 8;

    void submitPrepare(std::size_t index);
    void mount(std::size_t index, const std::vector<MountSpec>& specs);
    void unload(std::size_t index) noexcept;
    [[nodiscard]] static float distanceTo(const Cell& cell,
                                          const glm::vec3& position) noexcept;

    // cells_ 先声明、loader_ 后声明：析构逆序时 loader_ 先排空任务，Cell 数据仍存活
    std::vector<std::unique_ptr<Cell>> cells_;
    std::unique_ptr<asset::AsyncLoader> loader_;
    float asset_budget_ms_ = 2.0f;
    rhi::Device* primitive_device_ = nullptr;
    StreamedMeshPool* primitive_pool_ = nullptr;
    scene::Scene& scene_;
    asset::AssetManager& assets_;
};

} // namespace ow::gfx
