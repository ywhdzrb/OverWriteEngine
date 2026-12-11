"""生成形态键测试资产：静态平面 + 蒙皮平面，各带 shape key，导出 FBX。

用法：blender --background --python tests/assets/gen_morph_fbx.py
输出（与本脚本同目录）：
  morph_shape_keys.fbx  静态网格 + Raise/Pinch
  morph_skinned.fbx     单骨骼蒙皮 + Raise

Blender 与引擎坐标系不同（Blender Z-up，ufbx 加载时转 Y-up），
因此这里沿 Z 轴抬升顶点，引擎里应看到 Y 增量。
"""

import bpy
import os

ASSETS = os.path.dirname(os.path.abspath(__file__))


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def add_raise_and_pinch(obj):
    obj.shape_key_add(name="Basis")
    raise_key = obj.shape_key_add(name="Raise")
    # 抬起第一个顶点（-X,-Y 角）
    raise_key.data[0].co.z += 1.0
    pinch_key = obj.shape_key_add(name="Pinch")
    pinch_key.data[1].co.x -= 0.5


def export(path):
    bpy.ops.export_scene.fbx(filepath=path, use_selection=False, bake_anim=False)
    print("written", path)


# 静态网格形态键
reset_scene()
bpy.ops.mesh.primitive_plane_add(size=2, location=(0, 0, 0))
plane = bpy.context.active_object
plane.name = "MorphPlane"
add_raise_and_pinch(plane)
export(os.path.join(ASSETS, "morph_shape_keys.fbx"))

# 蒙皮网格形态键：4 顶点全部绑到一根骨骼
reset_scene()
bpy.ops.mesh.primitive_plane_add(size=2, location=(0, 0, 0))
plane = bpy.context.active_object
plane.name = "SkinnedMorphPlane"

bpy.ops.object.armature_add(enter_editmode=True, location=(0, 0, 0))
armature = bpy.context.active_object
armature.name = "Rig"
bone = armature.data.edit_bones[0]
bone.head = (0.0, 0.0, 0.0)
bone.tail = (0.0, 1.0, 0.0)
bpy.ops.object.mode_set(mode="OBJECT")

group = plane.vertex_groups.new(name=armature.data.bones[0].name)
group.add(range(len(plane.data.vertices)), 1.0, "REPLACE")
modifier = plane.modifiers.new("Armature", "ARMATURE")
modifier.object = armature
plane.parent = armature

add_raise_and_pinch(plane)
export(os.path.join(ASSETS, "morph_skinned.fbx"))
