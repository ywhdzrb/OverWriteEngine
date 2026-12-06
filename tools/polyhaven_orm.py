#!/usr/bin/env python3
"""把 Poly Haven 的分离贴图合成为 glTF ORM 贴图。

Poly Haven 材质通常提供 diff / nor_gl / rough / disp 分离文件，而 glTF 的
metallicRoughnessTexture 要求 ORM 单图：R=AO、G=roughness、B=metallic。
本脚本自动发现目录中的贴图并合成 ORM，金属贴图缺失时 B 通道写常量（默认 0）。

用法：
    python3 tools/polyhaven_orm.py <材质目录> [--out out_orm.png] [--size 2048]
    python3 tools/polyhaven_orm.py --self-test

依赖：Pillow、numpy；EXR/HDR 通过 ImageMagick（magick/convert）预转换。
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

IMAGE_EXTENSIONS = {".png", ".jpg", ".jpeg", ".tif", ".tiff", ".bmp", ".exr", ".hdr"}

# Poly Haven 的文件名通常形如 tree_01_rough_4k.jpg，按关键词匹配需要的三类贴图。
PATTERNS = {
    "roughness": re.compile(r"(rough|roughness)", re.IGNORECASE),
    "ao": re.compile(r"(^|[_-])ao([_-]|$)|ambient[_ -]?occlusion", re.IGNORECASE),
    "metal": re.compile(r"(metal|metallic)", re.IGNORECASE),
}


def find_maps(directory: Path) -> dict[str, Path]:
    """在目录中按关键词归类贴图；同类多张时取文件名字典序第一张。"""
    maps: dict[str, Path] = {}
    for path in sorted(directory.iterdir()):
        if not path.is_file() or path.suffix.lower() not in IMAGE_EXTENSIONS:
            continue
        for kind, pattern in PATTERNS.items():
            if pattern.search(path.name) and kind not in maps:
                maps[kind] = path
                break
    return maps


def run_magick(source: Path, destination: Path) -> None:
    """用 ImageMagick 把 EXR/HDR 转成 16 位 PNG（Pillow 不支持这些格式）。"""
    executable = "magick" if _which("magick") else "convert"
    subprocess.run(
        [executable, str(source), "-depth", "16", str(destination)],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )


def _which(name: str) -> bool:
    paths = os.environ.get("PATH", "").split(os.pathsep)
    return any((Path(entry) / name).exists() for entry in paths)


def load_image(path: Path) -> Image.Image:
    """读取图片；EXR/HDR 先经 ImageMagick 转 PNG。返回 RGB 或灰度图。"""
    suffix = path.suffix.lower()
    if suffix in {".exr", ".hdr"}:
        if not (_which("magick") or _which("convert")):
            raise RuntimeError(f"读取 {path.name} 需要 ImageMagick（magick/convert）")
        with tempfile.TemporaryDirectory(prefix="polyhaven-orm-") as temp_dir:
            converted = Path(temp_dir) / "converted.png"
            run_magick(path, converted)
            with Image.open(converted) as image:
                return image.convert("RGB").copy()
    with Image.open(path) as image:
        return image.copy()


def to_linear_array(image: Image.Image) -> np.ndarray:
    """把图片转成 0..1 的浮点数组；16 位按位深归一化，不做 gamma 变换。"""
    if image.mode in {"I", "I;16", "I;16B", "I;16L"}:
        values = np.asarray(image, dtype=np.float32)
        scale = 65535.0 if values.max() > 255.0 else 255.0
        return np.clip(values / scale, 0.0, 1.0)
    if image.mode == "F":
        values = np.asarray(image, dtype=np.float32)
        return np.clip(values, 0.0, 1.0)
    rgb = np.asarray(image.convert("RGB"), dtype=np.float32) / 255.0
    # 粗糙度/AO/金属度都是标量贴图，用 Rec.709 亮度兼容灰度与彩色文件
    return np.clip(rgb @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32), 0.0, 1.0)


def load_scalar(path: Path, size: tuple[int, int]) -> np.ndarray:
    image = load_image(path)
    if image.size != size:
        image = image.resize(size, Image.Resampling.LANCZOS)
    return to_linear_array(image)


def compose_orm(
    roughness: Path,
    ao: Path | None,
    metal: Path | None,
    metal_value: float,
    size: tuple[int, int] | None = None,
) -> tuple[Image.Image, dict[str, float]]:
    """合成 ORM；返回 RGB 图片与各通道统计。"""
    roughness_image = load_image(roughness)
    if size is None:
        size = roughness_image.size
    height, width = size[1], size[0]
    rough_channel = load_scalar(roughness, size)
    ao_channel = load_scalar(ao, size) if ao is not None else np.ones((height, width), np.float32)
    if metal is not None:
        metal_channel = load_scalar(metal, size)
    else:
        metal_channel = np.full((height, width), float(np.clip(metal_value, 0.0, 1.0)), np.float32)

    # ORM 是线性数据纹理：直接量化到 8 位，不经过 sRGB 编码
    pixels = np.stack(
        [
            np.rint(np.clip(ao_channel, 0.0, 1.0) * 255.0),
            np.rint(np.clip(rough_channel, 0.0, 1.0) * 255.0),
            np.rint(np.clip(metal_channel, 0.0, 1.0) * 255.0),
        ],
        axis=-1,
    ).astype(np.uint8)
    stats = {
        "ao_mean": float(ao_channel.mean()),
        "roughness_mean": float(rough_channel.mean()),
        "metal_mean": float(metal_channel.mean()),
    }
    return Image.fromarray(pixels, mode="RGB"), stats


def self_test() -> int:
    """自检：4x4 固定贴图，逐通道核对 ORM 输出。"""
    with tempfile.TemporaryDirectory(prefix="polyhaven-orm-test-") as temp_dir:
        root = Path(temp_dir)
        rough_path = root / "test_rough_4k.png"
        ao_path = root / "test_ao_4k.png"
        metal_path = root / "test_metal_4k.png"
        Image.new("L", (4, 4), 64).save(rough_path)
        Image.new("L", (4, 4), 128).save(ao_path)
        Image.new("L", (4, 4), 192).save(metal_path)

        image, _ = compose_orm(rough_path, ao_path, metal_path, 0.0)
        pixels = np.asarray(image)
        assert pixels.shape == (4, 4, 3), pixels.shape
        assert np.all(pixels[..., 0] == 128), "AO 通道错误"
        assert np.all(pixels[..., 1] == 64), "roughness 通道错误"
        assert np.all(pixels[..., 2] == 192), "metallic 通道错误"

        image_no_metal, _ = compose_orm(rough_path, None, None, 0.25)
        pixels = np.asarray(image_no_metal)
        assert np.all(pixels[..., 0] == 255), "缺失 AO 时应写入 255"
        assert np.all(pixels[..., 2] == 64), "常量 metallic 通道错误"
    print("[OK] polyhaven_orm 自检通过（R=AO / G=roughness / B=metallic）")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Poly Haven 分离贴图 → glTF ORM 单图")
    parser.add_argument("directory", nargs="?", help="包含 diff/nor_gl/rough/... 的材质目录")
    parser.add_argument("--out", help="输出 ORM 路径（默认 <目录名>_orm.png）")
    parser.add_argument("--size", type=int, default=0, help="输出分辨率上限（默认保持粗糙度贴图尺寸）")
    parser.add_argument("--roughness", help="显式指定 roughness 贴图（默认自动发现）")
    parser.add_argument("--ao", help="显式指定 AO 贴图（默认自动发现）")
    parser.add_argument("--metal", help="显式指定 metallic 贴图（默认自动发现）")
    parser.add_argument("--metal-value", type=float, default=0.0, help="无金属贴图时 B 通道常量（默认 0）")
    parser.add_argument("--self-test", action="store_true", help="运行内置自检")
    args = parser.parse_args()

    if args.self_test:
        return self_test()
    if not args.directory:
        parser.error("需要材质目录（或使用 --self-test）")

    directory = Path(args.directory)
    if not directory.is_dir():
        print(f"目录不存在：{directory}", file=sys.stderr)
        return 1
    maps = find_maps(directory)
    roughness_path = Path(args.roughness) if args.roughness else maps.get("roughness")
    ao_path = Path(args.ao) if args.ao else maps.get("ao")
    metal_path = Path(args.metal) if args.metal else maps.get("metal")

    if roughness_path is None:
        print(
            "找不到 roughness 贴图（命名需包含 rough）；"
            "也可以用 --roughness 显式指定。目录内容：" + ", ".join(sorted(p.name for p in directory.iterdir())),
            file=sys.stderr,
        )
        return 1
    if not roughness_path.is_file():
        print(f"roughness 贴图不存在：{roughness_path}", file=sys.stderr)
        return 1

    rough_image = load_image(roughness_path)
    width, height = rough_image.size
    if args.size > 0 and max(width, height) > args.size:
        scale = args.size / float(max(width, height))
        width = max(1, int(round(width * scale)))
        height = max(1, int(round(height * scale)))

    try:
        orm, stats = compose_orm(roughness_path, ao_path, metal_path, args.metal_value,
                                 size=(width, height))
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"合成失败：{error}", file=sys.stderr)
        return 1

    output_path = Path(args.out) if args.out else directory / f"{directory.name}_orm.png"
    output_path.parent.mkdir(parents=True, exist_ok=True)
    orm.save(output_path)
    print(f"[OK] ORM → {output_path}（{width}x{height}）")
    print(
        f"     AO={ao_path.name if ao_path else '常量 1.0'}，"
        f"rough={roughness_path.name}，"
        f"metal={metal_path.name if metal_path else f'常量 {args.metal_value:.2f}'}"
    )
    print(("     通道均值：AO {ao_mean:.3f} / roughness {roughness_mean:.3f} / "
           "metallic {metal_mean:.3f}").format(**stats))
    return 0


if __name__ == "__main__":
    sys.exit(main())
