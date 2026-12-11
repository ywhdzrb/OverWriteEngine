# 场景

[API 索引](README.md) · 上一篇：[图形设施](gfx.md) · 下一篇：[资产](asset.md)

实体是场景的单位，组件挂在实体上，每类型一个。场景管增删、父子层级和 JSON 存取。

头文件：`ow/scene/scene.hpp`、`ow/scene/serialize.hpp`

## 实体与组件

`Entity` 自带一个 `Transform` 和一个可见性开关，其余组件放在类型擦除容器里，每类型最多一个。

```cpp
auto handle = scene.createEntity();
auto* entity = scene.getEntity(handle);
entity->transform().position_ = {1, 0, 2};

auto& mesh = entity->add<ow::gfx::MeshComponent>(cube_mesh, material);
auto& material = entity->add<ow::gfx::Material>();   // 任意 Component 派生类型
entity->remove<ow::gfx::Material>();
entity->setVisible(false);
entity->setStatic(true);       // 告诉渲染器这个实体不再移动
```

| 接口 | 说明 |
| --- | --- |
| `transform()` | 内置变换，`matrix()` 返回 T×R×S |
| `visible()/setVisible(bool)` | 渲染开关 |
| `isStatic()/setStatic(bool)` | 静态实体按空间网格缓存；标记后要调 `Renderer::invalidateCollectCache()` |
| `add<T>(args...)` | 已存在同类型时返回现有实例 |
| `get<T>()` / `remove<T>()` | 查询/移除 |
| `forEachComponent(fn)` | 回调内不要增删组件 |
| `createComponent("name")` | 按注册名创建，没注册返回 nullptr |
| `componentCount()` | 组件数 |

`Transform` 字段：`position_`、`rotation_`（四元数）、`scale_`，默认单位变换。

## 场景容器

| 接口 | 说明 |
| --- | --- |
| `createEntity()` | 返回句柄 |
| `destroyEntity(handle)` | 标记销毁，句柄立即失效 |
| `collect()` | 安全点回收；主循环每帧调一次 |
| `clear()` | 清空全部实体 |
| `getEntity(handle)` | 失效返回 nullptr |
| `entityCount()` | 存活数量 |
| `revision()` | 场景修订号，任何增删都会涨 |
| `changes()` | 自上次 `clearChanges()` 以来的变更日志（Created/Destroyed/Cleared） |
| `forEachEntity(fn)` | 遍历存活实体 |
| `setParent(child, parent)` | 建立父子层级；自指/成环/无效句柄返回 false |
| `clearParent(child)` | 解除父子关系（本地变换不变） |
| `parentOf(handle)` | 查询父句柄（optional） |
| `worldMatrix(handle)` | 沿父链累乘的世界矩阵（根即本地矩阵） |

`Scene` 内部是 `life::Pool<Entity>`，遍历中销毁是安全的，但要记得 `collect()` 才会真正析构。

层级：实体默认是根；`setParent` 后子实体的世界矩阵为 `parent.worldMatrix * local`，渲染/SDF/阴影
等使用 `worldMatrix`。销毁父实体会让子实体自动解绑（本地变换不变，世界位置会跳变），
流送/`clear()` 会清理父引用。序列化按实体数组序号保存 `parent`，版本 1 的旧文件没有该字段，
加载后全部为根。

## 组件注册

```cpp
class Health final : public ow::scene::Component {
public:
    int hp_ = 100;
};

OW_REGISTER_COMPONENT(Health, Health);   // 命名创建
```

要参与序列化，类型还需提供 ADL 的 `toJson(const T&, Json&)` 与 `fromJson(T&, const Json&)`，然后改用：

```cpp
OW_REGISTER_COMPONENT_SERIALIZED(Health, Health);
```

注册表提供 `ComponentRegistry::create(name)`、`registeredNames()`、`describe(component)`。

## 序列化

```cpp
ow::scene::saveSceneFile(scene, "level.json");
ow::scene::loadSceneFile(scene, "level.json");   // 先清空再重建
```

也提供字符串版本 `saveScene(scene)` / `loadScene(scene, json)`。

保存内容：实体顺序、可见性、Transform、全部已注册且带编解码的组件。网格/材质优先存资产名；没有资产名的匿名基础网格/材质会内嵌几何与常用材质参数，加载后需要调用带 Device 的重载：

```cpp
ow::gfx::resolveSceneAssets(scene, assets);   // 全场景
ow::gfx::resolveEntityAssets(entity, assets); // 单个（流送挂载用）
```

组件不可序列化时 `saveScene` 直接抛异常，不会静默丢字段。匿名网格支持基础几何、子网格、LOD 链及常用材质参数；`Texture::create/createSolid` 与 `Texture::load` 的匿名纹理会内嵌像素；KTX2/BC7 保存原始层级与格式，加载后用 `createFromKtx2` 重建。命名 LOD 链要求运行时挂指针时同时填 `lod_asset_names_`，匿名 LOD 链直接填 `lod_meshes_` 与距离。
