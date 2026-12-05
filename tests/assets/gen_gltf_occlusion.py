# 生成带 occlusionTexture 的最小 glTF（plane + AO 贴图上下两半），
# 用于验证 glTF occlusion 提取到渲染的完整链路。
import json, struct, zlib, os

out_dir = os.path.dirname(os.path.abspath(__file__))
gltf_path = os.path.join(out_dir, "occlusion_plane.gltf")
bin_path = os.path.join(out_dir, "occlusion_plane.bin")
png_path = os.path.join(out_dir, "occlusion_plane.png")

# 4x4 灰度 AO 贴图：上半 255（无遮蔽）、下半 51（0.2）
w = h = 4
rows = []
for y in range(h):
    value = 255 if y < 2 else 51
    row = b"\x00" + bytes([value] * w)
    rows.append(row)
raw = b"".join(rows)

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))  # 8-bit grayscale
png += chunk(b"IDAT", zlib.compress(raw))
png += chunk(b"IEND", b"")
open(png_path, "wb").write(png)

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
    "scene": 0,
    "scenes": [{"nodes": [0]}],
    "nodes": [{"mesh": 0, "scale": [4.0, 4.0, 4.0]}],
    "meshes": [{"primitives": [{
        "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
        "indices": 3,
        "material": 0,
    }]}],
    "materials": [{
        "name": "AoPlane",
        "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.8, 0.8, 1.0],
                                 "metallicFactor": 0.0, "roughnessFactor": 1.0},
        "occlusionTexture": {"index": 0},
    }],
    "textures": [{"source": 0, "sampler": 0}],
    "images": [{"uri": "occlusion_plane.png"}],
    "samplers": [{"magFilter": 9729, "minFilter": 9729, "wrapS": 10497, "wrapT": 10497}],
    "accessors": [
        {"bufferView": v_pos, "componentType": 5126, "count": 4, "type": "VEC3",
         "min": [-1.0, -1.0, 0.0], "max": [1.0, 1.0, 0.0]},
        {"bufferView": v_nrm, "componentType": 5126, "count": 4, "type": "VEC3"},
        {"bufferView": v_uv, "componentType": 5126, "count": 4, "type": "VEC2"},
        {"bufferView": v_idx, "componentType": 5123, "count": len(indices), "type": "SCALAR"},
    ],
    "bufferViews": views,
    "buffers": [{"uri": "occlusion_plane.bin", "byteLength": len(blob)}],
}
open(gltf_path, "w").write(json.dumps(gltf, indent=1))
print("WROTE", gltf_path)
