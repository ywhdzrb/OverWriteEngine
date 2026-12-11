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

echo "[1/5] 配置共享库构建"
cmake -S "$ROOT" -B "$BUILD" -G Ninja \
    -DBUILD_SHARED_LIBS=ON \
    -DBUILD_TESTING=OFF \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_INSTALL_PREFIX="$PREFIX"

echo "[2/5] 构建并安装 SDK"
cmake --build "$BUILD"
cmake --install "$BUILD"
for file in LICENSE NOTICE THIRD_PARTY_NOTICES.md; do
    if [[ ! -f "$PREFIX/share/OverWriteEngine/$file" ]]; then
        echo "安装包缺少 $file" >&2
        exit 1
    fi
done

echo "[3/5] 源码树外构建模板"
for tpl in blank first_person 2d; do
    cmake -S "$ROOT/templates/$tpl" -B "$WORK/tpl-$tpl" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_PREFIX_PATH="$PREFIX"
    cmake --build "$WORK/tpl-$tpl"
done

echo "[4/5] 源码树外构建插件"
mkdir -p "$WORK/plugin-demo"
cp "$ROOT/examples/plugins/hello_plugin/hello_plugin.cpp" "$WORK/plugin-demo/"
cat > "$WORK/plugin-demo/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.28)
project(ow_plugin_demo LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
find_package(OverWriteEngine 0.1 CONFIG REQUIRED)
ow_add_plugin(hello SOURCES hello_plugin.cpp)
EOF
cmake -S "$WORK/plugin-demo" -B "$WORK/plugin-demo/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_PREFIX_PATH="$PREFIX"
cmake --build "$WORK/plugin-demo/build"

if [[ -n "${WAYLAND_DISPLAY:-}" || -n "${DISPLAY:-}" ]]; then
    echo "[5/5] 运行模板 ${FRAMES} 帧"
    for tpl in blank first_person 2d; do
        echo "--- $tpl ---"
        OW_HIDDEN=1 "$WORK/tpl-$tpl/$tpl" --frames "$FRAMES"
    done
else
    echo "[5/5] [SKIP] 无显示环境，模板仅构建不运行"
fi

echo "[OK] SDK 冒烟通过：$PREFIX"
