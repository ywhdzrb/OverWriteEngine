#!/usr/bin/env python3
"""2D 图集打包：PNG 输入 -> 图集 PNG + 帧 JSON。

布局使用 shelf 算法：按输入顺序逐行放置，行宽超过图集宽度时换行。
输出 JSON 的 frames 保持输入顺序，包含像素矩形与引擎直接可用的 UV。

依赖 Pillow（仅本工具与自测需要，引擎运行时不依赖）。
用法：
    python3 tools/sprite_atlas.py a.png b.png --output atlas.png --json atlas.json
    python3 tools/sprite_atlas.py --self-test
"""

from __future__ import annotations

import argparse
import json
import math
import sys
import tempfile
from pathlib import Path

try:
    from PIL import Image
except ImportError:  # 自测在无 Pillow 环境跳过；正常模式报错
    Image = None


def _next_power_of_two(value: int) -> int:
    if value <= 1:
        return 1
    return 1 << (value - 1).bit_length()


def _load_images(paths: list[Path]) -> list[tuple[str, "Image.Image"]]:
    loaded: list[tuple[str, Image.Image]] = []
    names: set[str] = set()
    for path in paths:
        if not path.is_file():
            raise ValueError(f"输入不存在：{path}")
        name = path.stem
        if name in names:
            raise ValueError(f"帧名重复：{name}（文件名去扩展名后必须唯一）")
        names.add(name)
        with Image.open(path) as source:
            loaded.append((name, source.convert("RGBA")))
    if not loaded:
        raise ValueError("至少需要 1 个 PNG 输入")
    return loaded


def pack_images(
    images: list[tuple[str, "Image.Image"]],
    padding: int = 2,
    width: int | None = None,
    power_of_two: bool = True,
) -> tuple["Image.Image", dict]:
    """返回 (图集, 清单)。宽度自动按总面积估算并向上取 2 的幂。"""
    if padding < 0:
        raise ValueError("padding 不能为负")
    max_w = max(image.width for _, image in images)
    max_h = max(image.height for _, image in images)
    if width is None:
        area = sum((image.width + padding) * (image.height + padding) for _, image in images)
        width = max(max_w + padding * 2, int(math.ceil(math.sqrt(area))) + padding * 2)
        if power_of_two:
            width = _next_power_of_two(width)
    width = max(width, max_w + padding * 2)

    positions: list[tuple[str, int, int, "Image.Image"]] = []
    x = padding
    y = padding
    row_height = 0
    for name, image in images:
        if x + image.width + padding > width and x > padding:
            x = padding
            y += row_height + padding
            row_height = 0
        positions.append((name, x, y, image))
        x += image.width + padding
        row_height = max(row_height, image.height)
    height = y + row_height + padding
    if power_of_two:
        height = _next_power_of_two(height)
    if width > 8192 or height > 8192:
        raise ValueError(f"图集尺寸超过 8192：{width}x{height}")

    atlas = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    frames: dict[str, dict] = {}
    for name, px, py, image in positions:
        atlas.paste(image, (px, py))
        frames[name] = {
            "x": px,
            "y": py,
            "w": image.width,
            "h": image.height,
            "u0": px / width,
            "v0": py / height,
            "u1": (px + image.width) / width,
            "v1": (py + image.height) / height,
        }
    manifest = {"image": "", "size": {"w": width, "h": height}, "frames": frames}
    return atlas, manifest


def _self_test() -> int:
    if Image is None:
        print("[SKIP] Pillow 未安装，跳作图集自测")
        return 0
    failures = 0

    def check(condition: bool, what: str) -> None:
        nonlocal failures
        if condition:
            print(f"[OK] {what}")
        else:
            print(f"[FAIL] {what}")
            failures += 1

    colors = [(255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255)]
    sizes = [(8, 8), (16, 8), (8, 16)]
    with tempfile.TemporaryDirectory(prefix="ow_atlas_") as temp_dir:
        root = Path(temp_dir)
        inputs = []
        for index, (size, color) in enumerate(zip(sizes, colors)):
            image = Image.new("RGBA", size, color)
            path = root / f"frame{index}.png"
            image.save(path)
            inputs.append(path)

        images = _load_images(inputs)
        atlas, manifest = pack_images(images, padding=2)
        atlas_path = root / "atlas.png"
        json_path = root / "atlas.json"
        atlas.save(atlas_path)
        manifest["image"] = atlas_path.name
        json_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                             encoding="utf-8")

        reloaded = json.loads(json_path.read_text(encoding="utf-8"))
        width = reloaded["size"]["w"]
        height = reloaded["size"]["h"]
        check(width & (width - 1) == 0, "图集宽度是 2 的幂")
        check(height & (height - 1) == 0, "图集高度是 2 的幂")
        check(list(reloaded["frames"].keys()) == ["frame0", "frame1", "frame2"],
              "帧顺序与输入一致")

        with Image.open(atlas_path) as result:
            result = result.convert("RGBA")
            for index, (name, color) in enumerate(zip(["frame0", "frame1", "frame2"], colors)):
                frame = reloaded["frames"][name]
                center = result.getpixel((frame["x"] + frame["w"] // 2,
                                          frame["y"] + frame["h"] // 2))
                check(center == color, f"{name} 图集像素颜色正确")
                check(0.0 <= frame["u0"] < frame["u1"] <= 1.0 and
                      0.0 <= frame["v0"] < frame["v1"] <= 1.0, f"{name} UV 在 0..1 内")

    if failures == 0:
        print("[OK] 图集打包自测通过")
        return 0
    print(f"[FAIL] {failures} 项失败")
    return 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="2D 图集打包：PNG -> 图集 PNG + JSON")
    parser.add_argument("inputs", nargs="*", type=Path, help="输入 PNG")
    parser.add_argument("--output", type=Path, default=Path("atlas.png"))
    parser.add_argument("--json", type=Path, default=Path("atlas.json"))
    parser.add_argument("--padding", type=int, default=2)
    parser.add_argument("--width", type=int, default=None, help="图集宽度；默认自动")
    parser.add_argument("--no-pot", action="store_true", help="不强制 2 的幂尺寸")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)

    if args.self_test:
        return _self_test()
    if Image is None:
        print("需要 Pillow：pip install pillow", file=sys.stderr)
        return 2
    try:
        images = _load_images(args.inputs)
        atlas, manifest = pack_images(images, args.padding, args.width,
                                      not args.no_pot)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        atlas.save(args.output)
        manifest["image"] = args.output.name
        args.json.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                             encoding="utf-8")
    except (ValueError, OSError) as error:
        print(f"打包失败：{error}", file=sys.stderr)
        return 1
    print(f"图集：{args.output} ({manifest['size']['w']}x{manifest['size']['h']})，"
          f"{len(manifest['frames'])} 帧 -> {args.json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
