#!/usr/bin/env bash
# SDK 安装冒烟：共享库安装 → 源码树外构建模板 → 有显示时运行 60 帧。
# 用法：tools/sdk_smoke.sh
# 环境变量：OW_SDK_SMOKE_DIR（默认 /tmp/ow-sdk-smoke）、OW_SDK_SMOKE_FRAMES（默认 60）
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${OW_SDK_SMOKE_DIR:-/tmp/ow-sdk-smoke}"
BUILD="$WORK/build"
PREFIX="$WORK/prefix"
FRAMES="${OW_SDK_SMOKE_FRAMES:-60}"

rm -rf "$BUILD" "$PREFIX" "$WORK"/tpl-*
mkdir -p "$WORK"

echo "[1/4] 配置共享库构建"
cmake -S "$ROOT" -B "$BUILD" -G Ninja \
    -DBUILD_SHARED_LIBS=ON \
    -DBUILD_TESTING=OFF \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_INSTALL_PREFIX="$PREFIX"

echo "[2/4] 构建并安装 SDK"
cmake --build "$BUILD"
cmake --install "$BUILD"

echo "[3/4] 源码树外构建模板"
for tpl in blank first_person 2d; do
    cmake -S "$ROOT/templates/$tpl" -B "$WORK/tpl-$tpl" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_PREFIX_PATH="$PREFIX"
    cmake --build "$WORK/tpl-$tpl"
done

if [[ -n "${WAYLAND_DISPLAY:-}" || -n "${DISPLAY:-}" ]]; then
    echo "[4/4] 运行模板 ${FRAMES} 帧"
    for tpl in blank first_person 2d; do
        echo "--- $tpl ---"
        OW_HIDDEN=1 "$WORK/tpl-$tpl/$tpl" --frames "$FRAMES"
    done
else
    echo "[4/4] [SKIP] 无显示环境，模板仅构建不运行"
fi

echo "[OK] SDK 冒烟通过：$PREFIX"
