#!/usr/bin/env python3
"""生成示例资产：纹理 PNG、环面 OBJ、提示音 WAV。

用法：python3 tools/gen_assets.py
输出目录：examples/assets/
可重复执行（固定随机种子，结果稳定）。
"""

from __future__ import annotations

import math
import os
import random
import struct
import wave

from PIL import Image, ImageDraw

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
ASSETS = os.path.join(ROOT, "examples", "assets")


def add_noise(image: Image.Image, strength: int, seed: int) -> Image.Image:
    rng = random.Random(seed)
    pixels = image.load()
    width, height = image.size
    for y in range(height):
        for x in range(width):
            delta = rng.randint(-strength, strength)
            r, g, b = pixels[x, y][:3]
            pixels[x, y] = (
                max(0, min(255, r + delta)),
                max(0, min(255, g + delta)),
                max(0, min(255, b + delta)),
            )
    return image


def make_brick() -> None:
    size = 512
    brick_w, brick_h, mortar = 128, 64, 6
    image = Image.new("RGB", (size, size), (52, 48, 46))
    draw = ImageDraw.Draw(image)
    rng = random.Random(7)
    for row in range(size // brick_h):
        offset = (brick_w // 2) if row % 2 else 0
        y0 = row * brick_h
        for col in range(-1, size // brick_w + 1):
            x0 = col * brick_w + offset
            shade = rng.randint(-16, 16)
            color = (150 + shade, 84 + shade // 2, 66 + shade // 3)
            draw.rectangle([x0 + mortar, y0 + mortar, x0 + brick_w - mortar,
                            y0 + brick_h - mortar], fill=color)
    add_noise(image, 8, 11)
    image.save(os.path.join(ASSETS, "brick.png"))


def make_tiles() -> None:
    size = 512
    tile = 128
    gap = 5
    image = Image.new("RGB", (size, size), (38, 42, 48))
    draw = ImageDraw.Draw(image)
    rng = random.Random(21)
    for row in range(size // tile):
        for col in range(size // tile):
            shade = rng.randint(-10, 10)
            color = (92 + shade, 104 + shade, 118 + shade)
            x0 = col * tile + gap
            y0 = row * tile + gap
            draw.rectangle([x0, y0, x0 + tile - gap * 2, y0 + tile - gap * 2], fill=color)
    add_noise(image, 5, 23)
    image.save(os.path.join(ASSETS, "tiles.png"))


def make_metal() -> None:
    size = 256
    image = Image.new("RGB", (size, size), (120, 126, 132))
    draw = ImageDraw.Draw(image)
    rng = random.Random(31)
    for y in range(size):
        shade = 108 + int(18 * math.sin(y * 0.35)) + rng.randint(-4, 4)
        draw.line([(0, y), (size, y)], fill=(shade, shade + 4, shade + 8))
    image.save(os.path.join(ASSETS, "metal.png"))


def make_torus() -> None:
    major, minor = 1.0, 0.35
    segments, rings = 64, 32
    lines: list[str] = ["# 环面（torus）：由 tools/gen_assets.py 生成\n"]
    uv_lines: list[str] = []
    normal_lines: list[str] = []
    for i in range(segments):
        u = 2.0 * math.pi * i / segments
        for j in range(rings):
            v = 2.0 * math.pi * j / rings
            cos_v, sin_v = math.cos(v), math.sin(v)
            cos_u, sin_u = math.cos(u), math.sin(u)
            x = (major + minor * cos_v) * cos_u
            y = minor * sin_v
            z = (major + minor * cos_v) * sin_u
            nx, ny, nz = cos_v * cos_u, sin_v, cos_v * sin_u
            lines.append(f"v {x:.6f} {y:.6f} {z:.6f}\n")
            normal_lines.append(f"vn {nx:.6f} {ny:.6f} {nz:.6f}\n")
            uv_lines.append(f"vt {i / segments:.6f} {j / rings:.6f}\n")
    lines.extend(uv_lines)
    lines.extend(normal_lines)
    for i in range(segments):
        for j in range(rings):
            i1 = (i + 1) % segments
            j1 = (j + 1) % rings
            a = i * rings + j + 1
            b = i * rings + j1 + 1
            c = i1 * rings + j1 + 1
            d = i1 * rings + j + 1
            lines.append(f"f {a}/{a}/{a} {b}/{b}/{b} {c}/{c}/{c}\n")
            lines.append(f"f {a}/{a}/{a} {c}/{c}/{c} {d}/{d}/{d}\n")
    with open(os.path.join(ASSETS, "torus.obj"), "w", encoding="utf-8") as file:
        file.writelines(lines)


def make_blip() -> None:
    sample_rate = 44100
    duration = 0.16
    count = int(sample_rate * duration)
    samples = []
    for i in range(count):
        t = i / sample_rate
        envelope = math.exp(-t * 28.0)
        value = (math.sin(2.0 * math.pi * 880.0 * t) * 0.6 +
                 math.sin(2.0 * math.pi * 1760.0 * t) * 0.2) * envelope * 0.5
        samples.append(int(max(-1.0, min(1.0, value)) * 32767))
    path = os.path.join(ASSETS, "blip.wav")
    with wave.open(path, "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(sample_rate)
        file.writeframes(struct.pack("<" + "h" * len(samples), *samples))


def write_wav(name: str, samples: list[int], sample_rate: int = 44100) -> None:
    path = os.path.join(ASSETS, name)
    with wave.open(path, "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(sample_rate)
        file.writeframes(struct.pack("<" + "h" * len(samples), *samples))


def make_shot() -> None:
    """发射音：低频脉冲 + 噪声，快速衰减。"""
    sample_rate = 44100
    count = int(sample_rate * 0.22)
    rng = random.Random(101)
    samples = []
    for i in range(count):
        t = i / sample_rate
        envelope = math.exp(-t * 26.0)
        noise = rng.uniform(-1.0, 1.0) * 0.25
        value = (math.sin(2.0 * math.pi * 110.0 * t) * 0.7 + noise +
                 math.sin(2.0 * math.pi * 55.0 * t) * 0.4) * envelope
        samples.append(int(max(-1.0, min(1.0, value)) * 32767))
    write_wav("shot.wav", samples)


def make_hit() -> None:
    """命中音：高频短促 ping。"""
    sample_rate = 44100
    count = int(sample_rate * 0.14)
    samples = []
    for i in range(count):
        t = i / sample_rate
        envelope = math.exp(-t * 45.0)
        value = (math.sin(2.0 * math.pi * 1500.0 * t) * 0.6 +
                 math.sin(2.0 * math.pi * 3100.0 * t) * 0.25) * envelope
        samples.append(int(max(-1.0, min(1.0, value)) * 32767))
    write_wav("hit.wav", samples)


def main() -> None:
    os.makedirs(ASSETS, exist_ok=True)
    make_brick()
    make_tiles()
    make_metal()
    make_torus()
    make_blip()
    make_shot()
    make_hit()
    print(f"资产已生成：{os.path.abspath(ASSETS)}")


if __name__ == "__main__":
    main()
