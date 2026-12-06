# 生成带完整 PBR 贴图的最小 glTF（plane + baseColor/normal/ORM/AO/emissive）。
# 用于验证 glTF 材质贴图提取：normal、metallicRoughness、emissive 都不能丢。
import json, struct, zlib, os

out_dir = os.path.dirname(os.path.abspath(__file__))
gltf_path = os.path.join(out_dir, "material_maps_plane.gltf")
bin_path = os.path.join(out_dir, "material_maps_plane.bin")


def write_rgba_png(path, rgba, size=4):
    """写纯色 RGBA PNG；颜色值固定，测试可逐字节断言。"""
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


# 每张贴图的 4x4 纯色内容
images = {
    "albedo": (200, 100, 50, 128),
    "orm": (51, 102, 204, 255),
    "normal": (128, 128, 255, 255),
    "occlusion": (64, 0, 0, 255),
    "emissive": (10, 20, 30, 255),
}
for name, color in images.items():
    write_rgba_png(os.path.join(out_dir, f"material_{name}.png"), color)

# plane：4 顶点（XY 平面，法线 +Z，UV 覆盖 0..1）
positions = [(-1.0, -1.0, 0.0), (1.0, -1.0, 0.0), (1.0, 1.0, 0.0), (-1.0, 1.0, 0.0)]
normals = [(0.0, 0.0, 1.0)] * 4
uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
indices = [0, 1, 2, 0, 2, 3]

blob = b""
views = []


def add_view(data, target=None):
    global blob
    offset = len(blob)
    blob += data
    while len(blob) % 4:
        blob += b"\x00"
    view = {"buffer": 0, "byteOffset": offset, "byteLength": len(data)}
    if target is not None:
        view["target"] = target
    views.append(view)
    return len(views) - 1


v_pos = add_view(struct.pack("<%df" % (len(positions) * 3), *[c for p in positions for c in p]), 34962)
v_nrm = add_view(struct.pack("<%df" % (len(normals) * 3), *[c for n in normals for c in n]), 34962)
v_uv = add_view(struct.pack("<%df" % (len(uvs) * 2), *[c for t in uvs for c in t]), 34962)
v_idx = add_view(struct.pack("<%dH" % len(indices), *indices), 34963)
open(bin_path, "wb").write(blob)

gltf = {
    "asset": {"version": "2.0"},
    "extensionsUsed": ["KHR_materials_emissive_strength"],
    "scene": 0,
    "scenes": [{"nodes": [0]}],
    "nodes": [{"mesh": 0, "scale": [4.0, 4.0, 4.0]}],
    "meshes": [{"primitives": [{
        "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
        "indices": 3,
        "material": 0,
    }]}],
    "materials": [{
        "name": "MaterialMaps",
        "pbrMetallicRoughness": {
            "baseColorFactor": [0.8, 0.7, 0.6, 0.5],
            "baseColorTexture": {"index": 0},
            "metallicFactor": 0.6,
            "roughnessFactor": 0.4,
            "metallicRoughnessTexture": {"index": 1},
        },
        "normalTexture": {"index": 2},
        "occlusionTexture": {"index": 3},
        "emissiveTexture": {"index": 4},
        "emissiveFactor": [0.5, 0.25, 0.75],
        "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 2.0}},
    }],
    "textures": [
        {"source": 0, "sampler": 0},
        {"source": 1, "sampler": 0},
        {"source": 2, "sampler": 0},
        {"source": 3, "sampler": 0},
        {"source": 4, "sampler": 0},
    ],
    "images": [
        {"uri": "material_albedo.png"},
        {"uri": "material_orm.png"},
        {"uri": "material_normal.png"},
        {"uri": "material_occlusion.png"},
        {"uri": "material_emissive.png"},
    ],
    "samplers": [{"magFilter": 9729, "minFilter": 9729, "wrapS": 10497, "wrapT": 10497}],
    "accessors": [
        {"bufferView": v_pos, "componentType": 5126, "count": 4, "type": "VEC3",
         "min": [-1.0, -1.0, 0.0], "max": [1.0, 1.0, 0.0]},
        {"bufferView": v_nrm, "componentType": 5126, "count": 4, "type": "VEC3"},
        {"bufferView": v_uv, "componentType": 5126, "count": 4, "type": "VEC2"},
        {"bufferView": v_idx, "componentType": 5123, "count": len(indices), "type": "SCALAR"},
    ],
    "bufferViews": views,
    "buffers": [{"uri": "material_maps_plane.bin", "byteLength": len(blob)}],
}
open(gltf_path, "w").write(json.dumps(gltf, indent=1))
print("WROTE", gltf_path)
