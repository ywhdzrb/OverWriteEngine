// 异步资产加载入口自检：后台解析 + 主线程注册、并发、失败路径、覆盖语义。
// 只覆盖 CPU 阶段；GPU 上传路径由示例验证。
// 运行方式：ctest --test-dir build -R test_async_assets --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/asset/async_loader.hpp>
#include <ow/gfx/async_assets.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/task.hpp>

#include <cstdio>
#include <memory>
#include <string>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

std::string assetPath(const std::string& relative) {
    return std::string(OW_ASSET_DIR) + "/" + relative;
}

} // namespace

int main() {
    // 1. 单模型异步加载 + 注册
    {
        ow::TaskScheduler tasks(2);
        ow::asset::AsyncLoader loader(tasks);
        ow::asset::AssetManager assets;
        ow::gfx::loadSkeletalModelAsync(loader, assets, "chain",
                                        assetPath("models/AnimatedChain.gltf"));
        check(assets.find<ow::gfx::SkeletalModel>("chain") == nullptr, "轮询前资产未注册");
        loader.waitAll();
        const auto model = assets.find<ow::gfx::SkeletalModel>("chain");
        check(model != nullptr, "完成后资产可查询");
        if (model != nullptr) {
            check(model->skeleton_.boneCount() == 3, "异步加载骨骼数正确");
            check(model->clips_.size() == 1, "异步加载剪辑数正确");
        }
        check(loader.pendingCount() == 0, "异步加载在途计数归零");
    }

    // 2. 并发加载两个模型
    {
        ow::TaskScheduler tasks(4);
        ow::asset::AsyncLoader loader(tasks);
        ow::asset::AssetManager assets;
        ow::gfx::loadSkeletalModelAsync(loader, assets, "quad",
                                        assetPath("models/AnimatedQuad.gltf"));
        ow::gfx::loadSkeletalModelAsync(loader, assets, "chain",
                                        assetPath("models/AnimatedChain.gltf"));
        loader.waitAll();
        check(assets.count() == 2, "并发加载两个资产");
        const auto quad = assets.find<ow::gfx::SkeletalModel>("quad");
        const auto chain = assets.find<ow::gfx::SkeletalModel>("chain");
        check(quad != nullptr && quad->skeleton_.boneCount() == 2, "并发四边面模型");
        check(chain != nullptr && chain->skeleton_.boneCount() == 3, "并发手臂模型");
    }

    // 3. 失败路径：坏路径不注册、不崩溃
    {
        ow::TaskScheduler tasks(2);
        ow::asset::AsyncLoader loader(tasks);
        ow::asset::AssetManager assets;
        ow::gfx::loadSkeletalModelAsync(loader, assets, "missing",
                                        assetPath("models/__not_found__.gltf"));
        loader.waitAll();
        check(assets.find<ow::gfx::SkeletalModel>("missing") == nullptr, "失败资产不注册");
        check(loader.completedCount() == 1, "失败任务仍计入完成");
    }

    // 4. 同名覆盖：后完成的注册覆盖先前的
    {
        ow::TaskScheduler tasks(2);
        ow::asset::AsyncLoader loader(tasks);
        ow::asset::AssetManager assets;
        ow::gfx::loadSkeletalModelAsync(loader, assets, "same",
                                        assetPath("models/AnimatedQuad.gltf"));
        loader.waitAll();
        check(assets.find<ow::gfx::SkeletalModel>("same")->skeleton_.boneCount() == 2,
              "首次注册四边面");
        ow::gfx::loadSkeletalModelAsync(loader, assets, "same",
                                        assetPath("models/AnimatedChain.gltf"));
        loader.waitAll();
        check(assets.find<ow::gfx::SkeletalModel>("same")->skeleton_.boneCount() == 3,
              "覆盖注册手臂模型");
        check(assets.count() == 1, "覆盖不增加条目");
    }

    // 5. 析构自动排空：不手动 waitAll 也能完成注册
    {
        ow::asset::AssetManager assets;
        {
            ow::TaskScheduler tasks(2);
            ow::asset::AsyncLoader loader(tasks);
            ow::gfx::loadSkeletalModelAsync(loader, assets, "auto",
                                            assetPath("models/AnimatedChain.gltf"));
        }
        check(assets.find<ow::gfx::SkeletalModel>("auto") != nullptr, "析构时完成注册");
    }

    // 6. 混合多种加载（纹理/网格的 CPU 路径无 GPU 时不测，骨骼模型覆盖验证）
    {
        ow::TaskScheduler tasks(3);
        ow::asset::AsyncLoader loader(tasks);
        ow::asset::AssetManager assets;
        for (int i = 0; i < 8; ++i) {
            ow::gfx::loadSkeletalModelAsync(loader, assets, "model_" + std::to_string(i),
                                            assetPath("models/AnimatedChain.gltf"));
        }
        loader.waitAll();
        check(assets.count() == 8, "批量异步加载全部注册");
    }

    if (g_failures == 0) {
        std::printf("[OK] async_assets 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
