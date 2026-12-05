# 手工构造 FBX 7.4 ASCII：plane 几何 + 材质（main|ambientOcclusion 属性挂 4x4 AO 纹理）
import struct, zlib, os

out_dir = "/tmp/opencode/fbx_ao"
os.makedirs(out_dir, exist_ok=True)

# 4x4 AO PNG：上半 255、下半 51
w = h = 4
rows = []
for y in range(h):
    value = 255 if y < 2 else 51
    rows.append(b"\x00" + bytes([value] * w))
raw = b"".join(rows)

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(raw))
png += chunk(b"IEND", b"")
open(os.path.join(out_dir, "occlusion.png"), "wb").write(png)

# plane（XY 平面，法线 +Z），两个三角形
verts = [(-1.0, -1.0, 0.0), (1.0, -1.0, 0.0), (1.0, 1.0, 0.0), (-1.0, 1.0, 0.0)]
uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
indices = [0, 1, 2, -1, 0, 2, -2]  # 最后顶点用 ^1 编码（FBX 惯例）
def fmt_verts(values):
    return ",".join(repr(v) for v in values)

fbx = f"""; FBX 7.4.0 project file
FBXHeaderExtension:  {{
    FBXHeaderVersion: 1003
    FBXVersion: 7400
}}
GlobalSettings:  {{
    Version: 1000
    Properties70:  {{
        P: "UpAxis", "int", "Integer", "",1
        P: "FrontAxis", "int", "Integer", "",2
        P: "CoordAxis", "int", "Integer", "",0
        P: "UnitScaleFactor", "double", "Number", "",1
    }}
}}
Definitions:  {{
    Version: 100
    Count: 5
    ObjectType: "Geometry" {{ Count: 1 }}
    ObjectType: "Model" {{ Count: 1 }}
    ObjectType: "Material" {{ Count: 1 }}
    ObjectType: "Texture" {{ Count: 1 }}
    ObjectType: "Video" {{ Count: 1 }}
}}
Objects:  {{
    Geometry: 100, "Geometry::Plane", "Mesh" {{
        Vertices: *{len(verts)*3} {{ a: {fmt_verts([c for v in verts for c in v])} }}
        PolygonVertexIndex: *{len(indices)} {{ a: {fmt_verts(indices)} }}
        GeometryVersion: 124
        LayerElementUV: 0 {{
            Version: 101
            Name: "UVMap"
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "IndexToDirect"
            UV: *{len(uvs)*2} {{ a: {fmt_verts([c for t in uvs for c in t])} }}
            UVIndex: *{len(uvs)} {{ a: {fmt_verts(list(range(len(uvs))))} }}
        }}
        Layer: 0 {{
            Version: 100
            LayerElement:  {{
                Type: "LayerElementUV"
                TypedIndex: 0
            }}
        }}
    }}
    Model: 200, "Model::Plane", "Mesh" {{
        Version: 232
        Properties70:  {{
            P: "Lcl Translation", "Lcl Translation", "", "A",0,0,0
            P: "Lcl Rotation", "Lcl Rotation", "", "A",0,0,0
            P: "Lcl Scaling", "Lcl Scaling", "", "A",1,1,1
        }}
        Shading: T
        Culling: "CullingOff"
    }}
    Material: 300, "Material::AoPlane", "" {{
        Version: 102
        ShadingModel: "unknown"
        MultiLayer: 0
        Properties70:  {{
            P: "DiffuseColor", "Color", "", "A",0.8,0.8,0.8
            P: "main|ambientOcclusion", "Number", "", "A",1
        }}
    }}
    Texture: 400, "Texture::AoMap", "" {{
        Type: "TextureVideoClip"
        Version: 202
        TextureName: "Texture::AoMap"
        Media: "Video::AoMap"
        FileName: "occlusion.png"
        RelativeFilename: "occlusion.png"
    }}
    Video: 500, "Video::AoMap", "Clip" {{
        Type: "Clip"
        Version: 202
        FileName: "occlusion.png"
        RelativeFilename: "occlusion.png"
    }}
}}
Connections:  {{
    C: "OO", 200, 0
    C: "OO", 100, 200
    C: "OO", 300, 200
    C: "OP", 400, 300, "main|ambientOcclusion"
    C: "OO", 500, 400
}}
"""
open(os.path.join(out_dir, "ao_plane.fbx"), "w").write(fbx)
print("WROTE", os.path.join(out_dir, "ao_plane.fbx"))
