# 动画与蒙皮

[API 索引](README.md) · 上一篇：[资产](asset.md) · 下一篇：[物理](physics.md)

骨骼、姿态、剪辑、动画器、状态机，加上蒙皮模型的加载与渲染。纯数据在 `ow/anim/`，GPU 部分在 `ow/gfx/skinned_*`。

头文件：`ow/anim/`

## 骨骼与姿态

```cpp
ow::anim::Skeleton skeleton(std::move(bones));   // 父索引 < 子索引
ow::anim::Pose pose(skeleton.boneCount());
ow::anim::computeSkinningMatrices(skeleton, pose, matrices);
```

| 类型 | 说明 |
| --- | --- |
| `Bone` | 名字、父索引、`inverse_bind_`、rest TRS |
| `Skeleton` | `boneCount/findBone/valid`；骨骼必须拓扑排序 |
| `Pose` | 每骨骼局部 TRS；`reset/resize` |
| `blendPoses(a, b, weight, out)` | 位置/缩放线性插值，旋转 slerp |
| `computeSkinningMatrices(...)` | `global * inverseBind`，尺寸或拓扑非法返回 false |

## 剪辑与动画器

```cpp
const auto& clip = model.clips_[0];
ow::anim::Animator animator;
animator.setBoneCount(model.skeleton_.boneCount());
animator.play(&clip, 0.25f);       // 交叉淡化 0.25 秒
animator.update(dt);
```

`AnimationClip` 保存每骨骼的 TRS 通道，`sample(time, pose)` 采样。循环剪辑对时间取模，非循环在首尾夹紧。缺通道时输出单位值。

`Animator` 单层播放：`play` / `stop` / `update` / `pose` / `finished` / `blending`。淡化期间两份剪辑各自推进再混合。

## 状态机

```cpp
ow::anim::StateMachine machine;
const auto idle = machine.addState({"idle", &idle_clip});
const auto run = machine.addState({"run", &run_clip});
machine.addTransition({idle, run, "run_start", 0.2f});
machine.setTrigger("run_start");
machine.update(dt);
```

转移条件可以是触发器、float 比较、bool 值，三者可叠加。`kAnyState` 作为 `from_` 表示任意状态。状态可挂 `ClipEvent`，`events()` 返回本帧触发的事件名。

`applyMaskedOverlay(base, overlay, mask, weight, out)` 按骨骼权重混合叠加层，用于上半身动作覆盖全身动画。

## 根运动

```cpp
auto delta = ow::anim::computeRootMotionDelta(clip, 0, prev_time, curr_time);
entity->transform().position_ += delta.translation_;
```

循环剪辑跨回绕时增量按首尾分段计算，保证位移连续。采样后要记得把姿态里的根骨骼平移归零，否则骨骼和实体会双倍移动。

## 形态键权重剪辑

头文件：`ow/anim/morph_clip.hpp`。`MorphClip` 保存关键帧时间与每个 target 的权重，`sample(time, out)` 支持线性/阶跃、循环取模或非循环夹紧。glTF 的 weights 动画由 `gfx::loadGltfMorphClips` 解析为带节点信息的绑定。

## 形态键播放器

头文件：`ow/anim/morph_player.hpp`。`MorphPlayer` 负责 `MorphClip` 的时间推进与采样：

```cpp
ow::anim::MorphPlayer morph;
morph.play(&clip);              // clip 必须比播放器活得久
// 每帧
morph.update(delta_seconds);
morph.sampleInto(weights);      // 至少 clip.targetCount() 个 float
mesh.setMorphWeights(weights);  // 或 setMorphChannelWeights（FBX 通道）
```

循环剪辑 `update` 取模，非循环到达 `duration` 后停止并保留末帧；`seek` 对非循环夹取、循环在采样时取模；`stop` 清空剪辑，之后采样输出 0。播放器不拥有剪辑，也不直接写网格。

## 骨骼弹簧

头文件：`ow/anim/bone_spring.hpp`。在 Animator 写入 Pose 后、`computeSkinningMatrices` 前调用：

```cpp
ow::anim::SpringBoneDesc hair;
hair.bone_ = "hair_01";
hair.stiffness_ = 25.0f;
hair.damping_ = 6.0f;
ow::anim::BoneSpring spring(skeleton, std::span(&hair, 1));

// 每帧
spring.update(skeleton, pose, delta_seconds);
```

弹簧骨骼必须是带父骨骼、静止段长非零的关节。目标位置取父骨骼当前变换下的静止段位置；
世界重力与弹簧-阻尼积分后约束回静止段长，写回骨骼局部平移，旋转保持动画值。
适合头发、裙摆、尾巴这类关节位置摆动链。传送、切换动画或大幅瞬移后调用
`reset()`，避免残留速度。

## 骨骼模型与蒙皮

头文件：`ow/gfx/skinned_model.hpp`、`ow/gfx/skinned_mesh.hpp`

```cpp
auto model = ow::gfx::loadSkeletalModel("hero.fbx");   // 纯 CPU
auto mesh = ow::gfx::SkinnedMesh::create(device, model.parts_[0]);

auto component = ow::gfx::SkinnedMeshComponent{};
component.mesh_ = mesh;
component.model_ = std::make_shared<ow::gfx::SkeletalModel>(std::move(model));
component.animator_ = std::make_shared<ow::anim::Animator>();
component.material_ = material;
entity->add<ow::gfx::SkinnedMeshComponent>(component);
```

| 类型 | 说明 |
| --- | --- |
| `SkinnedVertex` | 位置/法线/UV/颜色 + 4 关节索引与权重，80 字节 |
| `SkeletalModel` | `parts_` + 主 `skeleton_`/`clips_` + `skins_`（每 skin 的骨架/动画） |
| `SkinnedPart::skin_index_` | 该网格块所属的 skin |
| `loadSkeletalModel(path)` | glTF/GLB/FBX；无 skin 抛异常。MMD 的 PMX 经 `ow_plugin_mmd` 转换（见 [工具与插件](tooling.md) 的 MMD 导入插件） |
| `SkinnedMesh::create(device, part)` | 上传 GPU 资源 |

骨骼模型的 `part.material_` 与静态模型一致：glTF 读取 base color/normal/ORM/AO/emissive
贴图（外部 URI 或 GLB 内嵌 buffer_view，EXR 为线性半浮点），FBX 读取基础色/法线/ORM；
缺失贴图时对应字段为空，由调用方转成 `gfx::Material`。

多 skin：glTF 的每个 skin 独立建骨架与动画，`skins_` 数组保存全部；每个 `SkinnedPart` 带
`skin_index_`，组件用 `SkinnedMeshComponent::skin_index_` 选择骨架（越界时夹到最后一个）。
每个 skin 的 `clips_` 包含资产里的全部动画名，但只保留本 skin 关节的通道（无关通道按
rest 常量填充）；`Animator` 的骨骼数必须与所选 skin 骨架一致，否则蒙皮矩阵计算失败、
该实例本帧不绘制。单 skin 模型 `skins_` 只有一项，`skeleton_`/`clips_` 与 `skins_[0]`
内容一致，旧代码不受影响；FBX 固定单 skin。

`SkinnedMeshComponent` 的 `animator_` 为空时渲染 rest 姿态；`pose_override_` 优先于 animator，用于状态机合成姿态。`model_` 必须比 mesh/animator 活得久，共享指针保证。

渲染器为每个蒙皮实体维护关节槽，按骨架+skin+剪辑+时间量化共享槽位；淡化中的实例不共享。
单对象骨骼上限 1360（关节矩阵按 3x4 压缩上传，48 字节/骨骼，单个 64KB UBO 槽）；超出时
该实例跳过并记录警告。Toon 材质的蒙皮走独立 toon.frag 管线，色阶与边缘光和普通网格一致。
