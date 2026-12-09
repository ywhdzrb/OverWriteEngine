# 资产

[API 索引](README.md) · 上一篇：[场景](scene.md) · 下一篇：[动画与蒙皮](anim.md)

资产表按名字管理 `shared_ptr`；异步加载和热重载都在这层。

## AssetManager

头文件：`ow/asset/asset_manager.hpp`

```cpp
assets.add("tiles", tile_texture);       // 同名覆盖，返回是否覆盖
auto tex = assets.find<ow::gfx::Texture>("tiles");
assets.remove("tiles");
```

命名资产表，`shared_ptr` 共享所有权，`find<T>` 做类型校验，类型不符返回 nullptr。`forEach` 供资源浏览器遍历。非线程安全，主线程用。

## 异步加载

头文件：`ow/asset/async_loader.hpp`、`ow/gfx/async_assets.hpp`

```cpp
ow::asset::AsyncLoader loader(tasks);
ow::gfx::loadTextureAsync(loader, device, assets, "tiles", "tiles.png");
ow::gfx::loadMeshAsync(loader, device, assets, "tree", "tree.glb");
ow::gfx::loadSkeletalModelAsync(loader, assets, "hero", "hero.fbx");
while (running) {
    loader.poll();      // 主线程执行完成回调，GPU 上传在这里发生
}
```

`submit(work, complete)` 把加载拆成两段：`work` 在 worker 线程做纯 CPU 解析，`complete` 在调用 `poll()` 的主线程做 GPU 上传和注册。`work` 里不能碰 Device/Scene/AssetManager。

完成回调按完成顺序执行，不保证提交顺序。析构自动 `waitAll()`。`pendingCount()` / `completedCount()` 供诊断。

## 热重载

头文件：`ow/asset/hot_reloader.hpp`、`ow/gfx/hot_assets.hpp`

```cpp
ow::asset::HotReloader reloader(tasks);
ow::gfx::watchTexture(reloader, device, assets, "tiles", "tiles.png", true,
                      [&](std::shared_ptr<ow::gfx::Texture> tex) { mat->albedo_ = tex; });
while (running) {
    reloader.poll();    // 检查 mtime，提交后台构建，应用已完成结果
}
```

后台 `build` 返回新资产，主线程 `apply` 决定是否替换。构建失败或返回空时旧资产保留；`apply` 返回 false 也保留旧资产。同一文件构建期间不重复触发。

`watchTexture` / `watchMesh` / `watchSkeletalModel` 是常用封装，也支持着色器热重载（重调 `Renderer::reloadShaders` 或重建管线）。

## 场景流送

头文件：`ow/gfx/scene_streaming.hpp`

```cpp
ow::gfx::SceneStreamer streamer(tasks, scene, assets);
streamer.addCell({0, 0, 0}, 64.0f, "cells/cell_00.json");
streamer.addCell({64, 0, 0}, 64.0f, "cells/cell_01.json");
streamer.update(camera.position(), 80.0f, 120.0f, 160.0f);  // 加载/预加载/卸载半径
```

`addCell` 的参数：

- `center`、`radius`：触发范围。
- `scene_file`：`saveScene` 格式，坐标必须是世界坐标，挂载时不会再加中心偏移。
- `owned_assets`：分块独占的资产名，卸载时从 AssetManager 移除。
- `prepare`：后台资产准备回调，工作线程做纯 CPU 工作，返回主线程执行的注册闭包。

`update` 每帧在主线程调用：加载半径内挂载，预加载半径内后台解析，卸载半径外销毁实体。分块级 LOD 和资产上传预算都在这里推进（`setAssetUploadBudgetMs`，默认 2ms）。

`setPrimitiveAssetSource(device, pool)` 后，分块里出现 `primitive:cube:<half>` 资产名时自动生成图元网格。

状态：`Unloaded / Queued / Preloading / Preloaded / Loaded`。`stats()` 给出各状态数量和实体数。`waitAll()` 用于测试和关闭。

卸载时先 `destroyEntity`，再依赖 `Scene::collect()` 回收；引用计数是组件里的 `shared_ptr`，实体真正析构后才释放资产。
