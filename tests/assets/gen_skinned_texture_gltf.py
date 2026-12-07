# 生成带 base color 贴图的单 skin glTF：验证骨骼模型材质贴图加载。
import json
import os
import struct
import zlib

out_dir = os.path.abspath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..", "examples", "assets", "models"))
gltf_path = os.path.join(out_dir, "skinned_texture_quad.gltf")
bin_path = os.path.join(out_dir, "skinned_texture_quad.bin")
png_path = os.path.join(out_dir, "skinned_texture_quad.png")


def write_rgba_png(path, rgba, size=4):
    rows = []
    for _ in range(size):
        row = b"\x00" + bytes(rgba) * size
        rows.append(row)
    raw = b"".join(rows)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)


write_rgba_png(png_path, (200, 100, 50, 255))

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


positions = [(-1.0, -1.0, 0.0), (1.0, -1.0, 0.0), (1.0, 1.0, 0.0), (-1.0, 1.0, 0.0)]
normals = [(0.0, 0.0, 1.0)] * 4
uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
joints = [(0, 0, 0, 0)] * 4
weights = [(1.0, 0.0, 0.0, 0.0)] * 4
indices = [0, 1, 2, 0, 2, 3]

view = add_view(pack_vec3(positions), 34962)
position = add_accessor(view, 5126, 4, "VEC3", [-1.0, -1.0, 0.0], [1.0, 1.0, 0.0])
view = add_view(pack_vec3(normals), 34962)
normal = add_accessor(view, 5126, 4, "VEC3")
view = add_view(pack_vec2(uvs), 34962)
uv = add_accessor(view, 5126, 4, "VEC2")
view = add_view(b"".join(bytes(joint) for joint in joints), 34962)
joint_accessor = add_accessor(view, 5121, 4, "VEC4")
view = add_view(pack_vec4(weights), 34962)
weight_accessor = add_accessor(view, 5126, 4, "VEC4")
view = add_view(b"".join(struct.pack("<H", index) for index in indices), 34963)
index_accessor = add_accessor(view, 5123, len(indices), "SCALAR")

identity = [1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0]
view = add_view(struct.pack("<16f", *identity))
inverse_bind = add_accessor(view, 5126, 1, "MAT4")

document = {
    "asset": {"version": "2.0", "generator": "ow-skinned-texture-test"},
    "scene": 0,
    "scenes": [{"nodes": [0, 1]}],
    "nodes": [
        {"name": "jointA"},
        {"name": "meshA", "mesh": 0, "skin": 0},
    ],
    "meshes": [{
        "primitives": [{
            "attributes": {
                "POSITION": position,
                "NORMAL": normal,
                "TEXCOORD_0": uv,
                "JOINTS_0": joint_accessor,
                "WEIGHTS_0": weight_accessor,
            },
            "indices": index_accessor,
            "material": 0,
        }]
    }],
    "materials": [{
        "name": "skinned_mat",
        "pbrMetallicRoughness": {
            "baseColorTexture": {"index": 0},
            "metallicFactor": 0.0,
            "roughnessFactor": 0.5,
        },
    }],
    "textures": [{"source": 0}],
    "images": [{"uri": os.path.basename(png_path)}],
    "skins": [{"name": "skinA", "joints": [0], "inverseBindMatrices": inverse_bind}],
    "accessors": accessors,
    "bufferViews": views,
    "buffers": [{"uri": os.path.basename(bin_path), "byteLength": len(blob)}],
}

open(bin_path, "wb").write(blob)
open(gltf_path, "w").write(json.dumps(document, indent=2))

# 缺失贴图变体：引用不存在的 PNG，验证模型仍能加载（贴图为空）
missing_document = json.loads(json.dumps(document))
missing_document["images"][0]["uri"] = "missing_texture.png"
missing_path = os.path.join(out_dir, "skinned_texture_missing.gltf")
open(missing_path, "w").write(json.dumps(missing_document, indent=2))
print("wrote", gltf_path, bin_path, png_path, missing_path)
