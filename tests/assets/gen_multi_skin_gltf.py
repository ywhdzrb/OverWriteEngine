# 生成多 skin 最小 glTF：两个独立 skin（1 关节 / 2 关节），各一个 quad。
# 用于验证加载器按 node.skin 分组、part.skin_index_ 与 skins_ 数组。
import json
import os
import struct

out_dir = os.path.abspath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..", "examples", "assets", "models"))
gltf_path = os.path.join(out_dir, "multi_skin_quads.gltf")
bin_path = os.path.join(out_dir, "multi_skin_quads.bin")

blob = b""
views = []
accessors = []


def add_view(data, target=None):
    global blob
    while len(blob) % 4:
        blob += b"\x00"
    offset = len(blob)
    blob += data
    view = {"buffer": 0, "byteOffset": offset, "byteLength": len(data)}
    if target is not None:
        view["target"] = target
    views.append(view)
    return len(views) - 1


def add_accessor(view, component_type, count, kind, min_value=None, max_value=None):
    accessor = {
        "bufferView": view,
        "componentType": component_type,
        "count": count,
        "type": kind,
    }
    if min_value is not None:
        accessor["min"] = min_value
    if max_value is not None:
        accessor["max"] = max_value
    accessors.append(accessor)
    return len(accessors) - 1


def pack_vec3(values):
    return b"".join(struct.pack("<3f", *value) for value in values)


def pack_vec2(values):
    return b"".join(struct.pack("<2f", *value) for value in values)


def pack_vec4(values):
    return b"".join(struct.pack("<4f", *value) for value in values)


def add_quad_mesh(x_center, joints, weights):
    positions = [
        (x_center - 1.0, -1.0, 0.0),
        (x_center + 1.0, -1.0, 0.0),
        (x_center + 1.0, 1.0, 0.0),
        (x_center - 1.0, 1.0, 0.0),
    ]
    normals = [(0.0, 0.0, 1.0)] * 4
    uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
    indices = [0, 1, 2, 0, 2, 3]

    view = add_view(pack_vec3(positions), 34962)
    position = add_accessor(view, 5126, 4, "VEC3",
                            [x_center - 1.0, -1.0, 0.0], [x_center + 1.0, 1.0, 0.0])
    view = add_view(pack_vec3(normals), 34962)
    normal = add_accessor(view, 5126, 4, "VEC3")
    view = add_view(pack_vec2(uvs), 34962)
    uv = add_accessor(view, 5126, 4, "VEC2")
    # 每个顶点一个 uvec4（4 字节），共 16 字节
    joint_bytes = b"".join(bytes(joint) for joint in joints)
    view = add_view(joint_bytes, 34962)
    joints_accessor = add_accessor(view, 5121, 4, "VEC4")
    view = add_view(pack_vec4(weights), 34962)
    weights_accessor = add_accessor(view, 5126, 4, "VEC4")
    view = add_view(b"".join(struct.pack("<H", index) for index in indices), 34963)
    index_accessor = add_accessor(view, 5123, len(indices), "SCALAR")
    return {
        "primitives": [{
            "attributes": {
                "POSITION": position,
                "NORMAL": normal,
                "TEXCOORD_0": uv,
                "JOINTS_0": joints_accessor,
                "WEIGHTS_0": weights_accessor,
            },
            "indices": index_accessor,
        }]
    }


# cloth A：单关节；cloth B：双关节混合
mesh_a = add_quad_mesh(-2.0, [(0, 0, 0, 0)] * 4, [(1.0, 0.0, 0.0, 0.0)] * 4)
mesh_b = add_quad_mesh(2.0, [(0, 1, 0, 0)] * 4, [(0.5, 0.5, 0.0, 0.0)] * 4)

identity = [1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0]
view = add_view(struct.pack("<16f", *identity))
inverse_a = add_accessor(view, 5126, 1, "MAT4")
view = add_view(struct.pack("<32f", *(identity * 2)))
inverse_b = add_accessor(view, 5126, 2, "MAT4")

nodes = [
    {"name": "jointA"},
    {"name": "meshA", "mesh": 0, "skin": 0},
    {"name": "jointB0", "children": [3]},
    {"name": "jointB1", "translation": [0.0, 2.0, 0.0]},
    {"name": "meshB", "mesh": 1, "skin": 1},
]
document = {
    "asset": {"version": "2.0", "generator": "ow-multi-skin-test"},
    "scene": 0,
    "scenes": [{"nodes": [0, 1, 2, 4]}],
    "nodes": nodes,
    "meshes": [mesh_a, mesh_b],
    "skins": [
        {"name": "skinA", "joints": [0], "inverseBindMatrices": inverse_a},
        {"name": "skinB", "joints": [2, 3], "inverseBindMatrices": inverse_b},
    ],
    "accessors": accessors,
    "bufferViews": views,
    "buffers": [{"uri": os.path.basename(bin_path), "byteLength": len(blob)}],
}

open(bin_path, "wb").write(blob)
open(gltf_path, "w").write(json.dumps(document, indent=2))
print("wrote", gltf_path, "and", bin_path, len(blob), "bytes")
