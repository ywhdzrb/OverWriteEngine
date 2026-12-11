# 物理

[API 索引](README.md) · 上一篇：[动画与蒙皮](anim.md) · 下一篇：[音频与脚本](audio-script.md)

头文件：`ow/physics/world.hpp`

Jolt 封装。公共头不出现 Jolt 类型。支持多个相互独立的 `World`（每个拥有自己的
PhysicsSystem/JobSystem，刚体、约束、角色完全隔离）；Jolt 全局分配器/Factory/类型注册
按引用计数只初始化一次。

```cpp
ow::physics::WorldDesc desc;
desc.gravity_ = {0, -9.81f, 0};
desc.create_ground_plane_ = true;
ow::physics::World world(desc);

ow::physics::BodyDesc body_desc;
body_desc.shape_.type_ = ow::physics::ShapeType::Box;
body_desc.shape_.half_extent_ = {0.5f};
body_desc.position_ = {0, 2, 0};
auto body = world.createBody(body_desc, /*user_data=*/42);
world.step(delta_seconds);       // 固定 1/60，内部累加
```

## 形状与刚体

`ShapeType`：`Box / Sphere / Capsule / ConvexHull / Compound / HeightField / TriangleMesh`。

| 字段 | 用途 |
| --- | --- |
| `half_extent_` | Box |
| `radius_` / `half_height_` | Sphere、Capsule（胶囊总高 = 2×(半高+半径)） |
| `points_` | ConvexHull，至少 4 点 |
| `children_` + `local_position_/local_rotation_` | Compound |
| `heights_` / `height_samples_` / `height_scale_` | HeightField，行主序 |
| `mesh_vertices_` / `mesh_indices_` | 静态 TriangleMesh |

`BodyDesc`：形状、位置、旋转、初速度、弹性、摩擦、是否受重力、是否动态。静态体之间默认不做碰撞检测。

## 约束

```cpp
ow::physics::JointDesc joint;
joint.type_ = ow::physics::JointDesc::Type::Hinge;
joint.body_a_ = door;
joint.body_b_ = frame;           // 无效 = 固定到世界
joint.anchor_a_ = {0, 0, 0};     // 世界坐标
joint.anchor_b_ = {0, 0, 0};
joint.axis_ = {0, 1, 0};
joint.motor_enabled_ = true;
joint.motor_target_velocity_ = 1.5f;
auto id = world.createJoint(joint);
```

类型：`Distance / Hinge / Slider / SixDof / SwingTwist`。Hinge 和 Slider 支持速度马达；SixDof 按轴设置自由/锁定；SwingTwist 设摆动锥角和扭转范围。

锚点是世界坐标，创建后不随实体移动。`destroyBody` 会自动清理关联约束。

## 查询与角色

| 接口 | 说明 |
| --- | --- |
| `bodyPosition/bodyRotation` | 刚体姿态 |
| `setBodyTransform` | 直接设置（会打断物理模拟） |
| `findBody(user_data)` | 反查句柄 |
| `forEachDynamicBody(fn)` | 遍历动态体；回调内只读 |
| `addForce/addImpulse/setLinearVelocity` | 外力/冲量/速度 |
| `overlapSphere/overlapBox` | 重叠查询 |
| `overlapBoxUsers(...)` | 返回命中的 user_data 列表 |
| `raycast(from, to, out_distance)` | 射线检测 |
| `createCharacter(CharacterDesc)` | 角色控制器 |

`Character` 是 `CharacterVirtual`，不是刚体：`setVelocity(水平速度)`、`setVerticalVelocity(speed)`、`setGravityScale(scale)`、`requestJump(speed)`、`update(dt)`、`velocity()`、`position()`、`onGround()`。角色与刚体各自更新，不参与刚体碰撞响应。游泳/飞行由应用层组合：水下把重力缩放设为 0 并设置垂直速度，出水恢复为 1。

`World::step` 单帧最多补 8 个固定步，防止卡顿后死亡螺旋。

## 多个 World

同一进程可创建多个相互独立的 `World`（主世界、编辑器预览、服务器分片等）：

```cpp
ow::physics::WorldDesc preview_desc;
preview_desc.job_threads_ = 0;  // 预览世界不建 worker 线程
ow::physics::World preview(preview_desc);
```

- 每个 `World` 有独立 PhysicsSystem / TempAllocator / JobSystem；刚体、约束、角色和
  查询完全隔离，`BodyId` 只在创建它的 `World` 内有效。
- `BodyId` 带 World 标签与存活校验：跨 `World` 或已销毁的句柄传给刚体/约束 API 都是
  安全无操作，不会误删/误改另一个 `World` 的数据。
- Jolt 全局分配器 / Factory / 类型注册按引用计数初始化，最后一个 `World` 析构时释放；
  多个线程可并发创建/销毁 `World`。
- 单个 `World` 的公开接口仍限主线程（同一时刻只给一个线程）；不同 `World` 可以各自
  从不同线程并发 `step`。
- `job_threads_`：`-1` 自动（`hardware_concurrency-1`，至少 1），`0` 不建 worker 线程
  （在调用线程执行），`n > 0` 固定 n。多 World 时建议显式设置，避免线程数按 World 叠加。
- `Character` 仍必须先于创建它的 `World` 销毁。

## 地形碰撞

`#include <ow/physics/terrain_collision.hpp>`：

```cpp
ow::physics::World world;
auto terrain_body = ow::physics::createTerrainBody(world, terrain);
```

把 `gfx::Terrain` 的整张高度图创建为静态 Jolt HeightField；刚体放在
`(-size/2, 0, -size/2)`，与 Terrain 世界坐标对齐；至少需要 3×3 采样。
高度图修改后销毁并重建刚体。角色/球体等动态体可直接与它碰撞。
