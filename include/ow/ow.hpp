// OverWriteEngine 总便捷头：一条 include 引入全部公共子系统。
// 适合应用/示例；插件或需要严格控制编译单元依赖的代码可按子系统精确 include。
// 依赖：ow_engine 的 PUBLIC include 目录（CMake target 负责）。

#pragma once

#include "ow_engine.hpp"

#include "ow/anim.hpp"
#include "ow/asset.hpp"
#include "ow/audio.hpp"
#include "ow/debug.hpp"
#include "ow/editor.hpp"
#include "ow/gfx.hpp"
#include "ow/input.hpp"
#include "ow/life.hpp"
#include "ow/log.hpp"
#include "ow/net.hpp"
#include "ow/physics.hpp"
#include "ow/plugin.hpp"
#include "ow/rhi.hpp"
#include "ow/scene.hpp"
#include "ow/script.hpp"
#include "ow/task.hpp"
#include "ow/ui.hpp"
