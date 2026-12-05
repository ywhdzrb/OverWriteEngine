import bpy
bpy.ops.wm.read_factory_settings(use_empty=True)
# 立方体 + emission 材质
bpy.ops.mesh.primitive_cube_add(size=1.0)
cube = bpy.context.active_object
mat = bpy.data.materials.new("EmissiveCube")
mat.use_nodes = True
bsdf = mat.node_tree.nodes.get("Principled BSDF")
bsdf.inputs["Base Color"].default_value = (0.05, 0.05, 0.05, 1.0)
bsdf.inputs["Emission Color"].default_value = (1.0, 0.1, 0.1, 1.0)
bsdf.inputs["Emission Strength"].default_value = 2.0
cube.data.materials.append(mat)
# 单骨 armature + 自动权重（满足骨骼模型加载要求）
bpy.ops.object.armature_add(location=(0.0, 0.0, 0.0))
arm = bpy.context.active_object
bpy.ops.object.mode_set(mode='EDIT')
eb = arm.data.edit_bones[0]
eb.head = (0.0, 0.0, -0.5)
eb.tail = (0.0, 0.0, 0.5)
bpy.ops.object.mode_set(mode='OBJECT')
bpy.ops.object.select_all(action='DESELECT')
cube.select_set(True)
arm.select_set(True)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.parent_set(type='ARMATURE_AUTO')
bpy.ops.export_scene.fbx(filepath="/tmp/opencode/blender_assets/emissive_skinned.fbx", use_selection=False)
print("EXPORTED")
