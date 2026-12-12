# OverWriteEngine 顶层构建脚本。
# 职责：定义引擎库目标、C++ 标准与警告策略。
# 约定：依赖采取"用到才接"——第一个真正引用某库的模块出现时，才接入对应依赖。

cmake_minimum_required(VERSION 3.28)

# 版本号唯一真相源：顶层 version 文件（允许 `0.1.0` 或 `const char* version = "0.1.0";`）
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/version" OW_VERSION_FILE)
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" OW_VERSION_STRING "${OW_VERSION_FILE}")
if(OW_VERSION_STRING STREQUAL "")
    message(FATAL_ERROR "version 文件必须包含 MAJOR.MINOR.PATCH：${OW_VERSION_FILE}")
endif()

project(OverWriteEngine
    VERSION ${OW_VERSION_STRING}
    DESCRIPTION "游戏引擎"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# SDK 安装使用共享库（-DBUILD_SHARED_LIBS=ON）：vendored 静态库需要 PIC 才能链入 .so
if(BUILD_SHARED_LIBS)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# 不使用 C++ 模块：关闭模块扫描（同时规避 ninja 1.13.2 的 dyndep 断言崩溃）
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# 图形栈依赖：Vulkan loader、SDL3（窗口/输入）、GLM（数学）
find_package(Vulkan REQUIRED)
find_package(SDL3 REQUIRED CONFIG)
find_package(glm REQUIRED)
find_package(ZLIB REQUIRED)
# Zstd：KTX2 超压缩读取（可选；缺失时 KTX2 Zstd 文件被拒绝）
# WebKitGTK：WebView 插件（可选；缺失时插件不构建）
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(WEBKIT2GTK QUIET IMPORTED_TARGET webkit2gtk-4.1)
endif()

find_library(ZSTD_LIBRARY NAMES zstd)
find_path(ZSTD_INCLUDE_DIR NAMES zstd.h)
if(ZSTD_LIBRARY AND ZSTD_INCLUDE_DIR)
    set(OW_HAVE_ZSTD ON)
endif()

# Basis Universal KTX2 转码器（vendored，Apache-2.0，仅 transcoder）
add_library(basisu_transcoder STATIC
    third_party/basisu_transcoder/basisu_transcoder.cpp)
target_include_directories(basisu_transcoder PUBLIC
    third_party/basisu_transcoder)
target_compile_features(basisu_transcoder PUBLIC cxx_std_17)
target_compile_options(basisu_transcoder PRIVATE -w)
if(OW_HAVE_ZSTD)
    target_include_directories(basisu_transcoder PRIVATE ${ZSTD_INCLUDE_DIR})
    target_link_libraries(basisu_transcoder PUBLIC ${ZSTD_LIBRARY})
endif()

# Jolt Physics（vendored 源码，v5.6.0；仅保留 Jolt/ 与 Build/）
# 关闭 -Werror、LTO 与 GPU compute 后端，避免污染主工程构建配置
set(USE_ASSERTS OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE ON CACHE BOOL "" FORCE)
# vendored 依赖统一静态，只有 ow_engine 跟随 BUILD_SHARED_LIBS
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "Jolt vendored static library" FORCE)
# Jolt 默认注册 install 规则，会把自己的头和静态库装进 SDK；SDK 只暴露 include/ow
set(ENABLE_INSTALL OFF CACHE BOOL "Jolt 不随 SDK 安装" FORCE)
add_subdirectory(third_party/JoltPhysics/Build)
# Jolt 是纯计算库：Debug 构建下也开优化（保留调用方调试符号）
target_compile_options(Jolt PRIVATE -O2)

# 统一警告策略（面向 clang/gcc；移植 MSVC 时另做分支）
set(OW_WARNINGS -Wall -Wextra -Wpedantic)

# Lua 5.4（vendored 源码，脚本系统用）；排除解释器/编译器入口
file(GLOB LUA_SOURCES CONFIGURE_DEPENDS third_party/lua-src/src/*.c)
list(FILTER LUA_SOURCES EXCLUDE REGEX "/(lua|luac|onelua)\\.c$")
add_library(lua54 STATIC ${LUA_SOURCES})
target_include_directories(lua54 PUBLIC third_party/lua-src/src)
target_compile_definitions(lua54 PRIVATE LUA_USE_LINUX)
target_compile_options(lua54 PRIVATE -w)
target_link_libraries(lua54 PUBLIC ${CMAKE_DL_LIBS})

# ufbx（vendored 单文件 C 库；FBX 二进制/ASCII 解析）
add_library(ufbx STATIC third_party/ufbx/ufbx.c)
target_include_directories(ufbx PUBLIC third_party/ufbx)
target_compile_options(ufbx PRIVATE -w)

# meshoptimizer（vendored；自动 LOD 的 QEM 减面后端，MIT）
add_library(meshoptimizer STATIC third_party/meshoptimizer/src/simplifier.cpp)
target_include_directories(meshoptimizer PUBLIC third_party/meshoptimizer/src)
target_compile_options(meshoptimizer PRIVATE -w)

# bc7enc（vendored；BC7 纹理压缩编码器，MIT/public domain）
add_library(bc7enc STATIC third_party/bc7enc/bc7enc.c)
target_include_directories(bc7enc PUBLIC third_party/bc7enc)
target_compile_options(bc7enc PRIVATE -w)

# Dear ImGui（vendored；调试叠加层用 SDL3 + Vulkan 后端）
add_library(imgui STATIC
    third_party/imgui-src/imgui.cpp
    third_party/imgui-src/imgui_draw.cpp
    third_party/imgui-src/imgui_tables.cpp
    third_party/imgui-src/imgui_widgets.cpp
    third_party/imgui-src/backends/imgui_impl_sdl3.cpp
    third_party/imgui-src/backends/imgui_impl_vulkan.cpp
)
target_include_directories(imgui PUBLIC
    third_party/imgui-src
    third_party/imgui-src/backends
)
target_link_libraries(imgui PUBLIC SDL3::SDL3 Vulkan::Vulkan)
target_compile_options(imgui PRIVATE -w)

# 无显式指定时默认 RelWithDebInfo：开发期兼顾优化与可调试
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "构建类型" FORCE)
endif()

# 导出 compile_commands.json 供 clangd 等语言工具使用
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 引擎核心库（当前仅版本信息，子系统随开发逐级并入）
# 默认静态；-DBUILD_SHARED_LIBS=ON 时构建共享库供 SDK 安装。
add_library(ow_engine
    src/ow_engine.cpp
    src/log.cpp
    src/life.cpp
    src/task.cpp
    src/asset/async_loader.cpp
    src/asset/hot_reloader.cpp
    src/input.cpp
    src/anim/skeleton.cpp
    src/anim/clip.cpp
    src/anim/animator.cpp
    src/anim/state_machine.cpp
    src/anim/root_motion.cpp
    src/anim/bone_spring.cpp
    src/anim/morph_clip.cpp
    src/anim/morph_player.cpp
    src/plugin/registry.cpp
    src/scene/scene.cpp
    src/scene/serialize.cpp
    src/physics/world.cpp
    src/audio/audio.cpp
    src/audio/miniaudio_impl.cpp
    src/script/script_engine.cpp
    src/rhi/vulkan/vulkan_context.cpp
    src/rhi/vulkan/vulkan_swapchain.cpp
    src/rhi/vulkan/vulkan_device.cpp
    src/gfx/platform.cpp
    src/gfx/window.cpp
    src/gfx/sprite_batch.cpp
    src/gfx/font.cpp
    src/ui/ui.cpp
    src/gfx/sprite_animation.cpp
    src/gfx/morph_animation.cpp
    src/gfx/data_uri.cpp
    src/gfx/mesh.cpp
    src/gfx/clusterized_mesh.cpp
    src/gfx/sdf.cpp
    src/gfx/streamed_mesh_pool.cpp
    src/gfx/sdf_clipmap.cpp
    src/gfx/gi_pass.cpp
    src/gfx/gi_temporal.cpp
    src/gfx/skinned_mesh.cpp
    src/gfx/async_assets.cpp
    src/gfx/hot_assets.cpp
    src/gfx/mesh_loader.cpp
    src/gfx/mesh_lod.cpp
    src/gfx/shader.cpp
    src/gfx/skinned_model.cpp
    src/gfx/fbx_skeletal_model.cpp
    src/gfx/fbx_morph.cpp
    src/gfx/morph_weights.cpp
    src/gfx/rt_shadow.cpp
    src/gfx/mesh_component.cpp
    src/gfx/texture.cpp
    src/gfx/image_decode.cpp
    src/gfx/ktx2.cpp
    src/gfx/particles.cpp
    src/gfx/taa.cpp
    src/gfx/ssr.cpp
    src/gfx/terrain.cpp
    src/gfx/terrain_edit.cpp
    src/gfx/grass.cpp
    src/net/cipher.cpp
    src/net/schedule.cpp
    src/net/codec.cpp
    src/net/snapshot_buffer.cpp
    src/net/socket.cpp
    src/net/reliable.cpp
    src/net/lag_compensation.cpp
    src/net/delta.cpp
    src/net/ownership.cpp
    src/net/replication.cpp
    src/net/fragment.cpp
    src/physics/terrain_collision.cpp
    src/gfx/environment.cpp
    src/gfx/post_process.cpp
    src/gfx/mesh_batcher.cpp
    src/gfx/render_batch.cpp
    src/gfx/scene_streaming.cpp
    src/editor/gizmo_math.cpp
    src/editor/selection.cpp
    src/editor/undo_stack.cpp
    src/gfx/frustum.cpp
    src/gfx/shadow_cascade.cpp
    src/gfx/renderer.cpp
    src/gfx/fullscreen_pass.cpp
    src/gfx/camera.cpp
    src/debug/overlay.cpp
)
if(OW_HAVE_ZSTD)
    target_compile_definitions(ow_engine PRIVATE OW_HAVE_ZSTD)
    target_include_directories(ow_engine PRIVATE ${ZSTD_INCLUDE_DIR})
    target_link_libraries(ow_engine PRIVATE ${ZSTD_LIBRARY})
endif()
target_include_directories(ow_engine PRIVATE third_party/basisu_transcoder)
target_link_libraries(ow_engine PRIVATE basisu_transcoder)
target_include_directories(ow_engine
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
if(BUILD_SHARED_LIBS)
    # 共享库把第三方实现封在 .so 内，公开头只暴露 include/ow（依赖 GLM）
    target_include_directories(ow_engine PRIVATE
        third_party
        third_party/lua-src/src
        third_party/sol2/include
        third_party/tinyexr
        third_party/stb third_party/tinyobj third_party/miniaudio third_party/cgltf
        third_party/ufbx
    )
else()
    target_include_directories(ow_engine
        PUBLIC third_party
        PUBLIC third_party/lua-src/src
        PUBLIC third_party/sol2/include
        PUBLIC third_party/tinyexr
        PRIVATE third_party/stb third_party/tinyobj third_party/miniaudio third_party/cgltf
                third_party/ufbx
    )
endif()
target_compile_options(ow_engine PRIVATE ${OW_WARNINGS})
# 第三方单头实现：关闭本文件警告（miniaudio 体积大、告警多）
set_source_files_properties(src/audio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")
# Jolt 以 -fno-rtti 编译；world.cpp 实现其虚接口，开启 RTTI 时 -O2 下 vtable 会引用
# 第三方库中不存在的 typeinfo，导致 Release/RelWithDebInfo 链接失败。
if(NOT MSVC)
    set_source_files_properties(src/physics/world.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
endif()
# tinyobjloader 头文件在 C++20 下会产生少量第三方警告（非项目代码）
set_source_files_properties(src/gfx/mesh_loader.cpp PROPERTIES
    COMPILE_OPTIONS "-Wno-invalid-constexpr;-Wno-unused-function")

# 版本宏以 project() VERSION 为唯一真相源，编译期注入（头文件不手写版本号）
target_compile_definitions(ow_engine PUBLIC
    OW_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    OW_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    OW_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    # 数学约定：Vulkan 深度范围 0..1（全工程单一真相源）
    GLM_FORCE_DEPTH_ZERO_TO_ONE
)

if(BUILD_SHARED_LIBS)
    # 共享 SDK：内部依赖不进入消费方链接接口，只保留公开头所需的 GLM
    target_link_libraries(ow_engine PUBLIC glm::glm)
    target_link_libraries(ow_engine PRIVATE
        Vulkan::Vulkan
        SDL3::SDL3
        Jolt
        lua54
        ufbx
        meshoptimizer
        bc7enc
        ZLIB::ZLIB
        ${CMAKE_DL_LIBS}
        pthread
        m
        imgui
    )
else()
    target_link_libraries(ow_engine PUBLIC
        Vulkan::Vulkan
        SDL3::SDL3
        glm::glm
        Jolt
        lua54
        ufbx
        meshoptimizer
        bc7enc
        ZLIB::ZLIB
        ${CMAKE_DL_LIBS}
        pthread
        m
    )
    target_link_libraries(ow_engine PRIVATE imgui)
endif()

# 插件简化接入：一个 OBJECT 目标 + 自动链接 ow_engine。
# 用法：
#   ow_add_plugin(my_plugin SOURCES src/my_plugin.cpp INCLUDE_DIRS src)
#   target_link_libraries(my_game PRIVATE ow_engine my_plugin)
# 注意必须是 OBJECT 库：STATIC 归档可能丢弃未引用 TU 的注册宏。
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/OverWriteEnginePlugin.cmake)

# 着色器：构建期编译 GLSL → SPIR-V，输出到 build/shaders（运行时按路径加载）
find_program(GLSLC_EXECUTABLE glslc REQUIRED)
set(OW_SHADER_DIR ${CMAKE_BINARY_DIR}/shaders)
set(OW_SHADER_OUTPUTS)
foreach(shader_file shaders/object.vert shaders/object.frag shaders/skinned.vert shaders/skinned_shadow.vert shaders/skinned_instanced.vert shaders/instanced.vert shaders/shadow_debug.frag shaders/shadow_instanced.vert shaders/pbr.frag shaders/toon.frag shaders/toon_outline.vert shaders/toon_outline.frag shaders/toon_outline_instanced.vert shaders/skinned_outline.vert
        shaders/fullscreen.vert shaders/post.frag shaders/sky.frag
        shaders/shadow.vert shaders/shadow.frag
        shaders/bright.frag shaders/blur.frag shaders/composite.frag
        shaders/compute_test.comp shaders/cluster_cull.comp shaders/hzb.comp
        shaders/storage_image_test.comp shaders/storage_image_resolve.frag
        shaders/software_raster.comp shaders/visibility_resolve.frag
        shaders/software_raster_cluster.comp
        shaders/raster_compare.vert shaders/raster_compare.frag
        shaders/software_raster_tile.comp
        shaders/triangle_compact.comp shaders/software_raster_fifo.comp
        shaders/gi_accumulate.comp shaders/mrt_test.frag shaders/gi_scene.frag
        shaders/clear_counters.comp shaders/mrt_forward.frag
        shaders/gi_screen.frag shaders/gi_reproject.frag
        shaders/gi_world_voxel.comp shaders/gi_world_store.comp shaders/gi_world_fill.comp
        shaders/prefilter_cube.frag shaders/bc7_preview.frag shaders/billboard.vert
        shaders/particle.vert shaders/particle.frag shaders/taa.frag shaders/ssr.frag
        shaders/velocity.vert shaders/velocity.frag shaders/velocity_skinned.vert
        shaders/gpu_sort.comp shaders/ray_query_test.comp shaders/rt_shadow.comp shaders/grass.vert shaders/grass.frag shaders/sprite.vert shaders/sprite.frag
        shaders/texture_lod.frag shaders/texture_array.frag)
    get_filename_component(shader_name ${shader_file} NAME)
    set(spirv_file ${OW_SHADER_DIR}/${shader_name}.spv)
    set(shader_extra_flags "")
    if(shader_name STREQUAL "ray_query_test.comp" OR shader_name STREQUAL "rt_shadow.comp")
        # 光追查询需要 Vulkan 1.2 目标环境（SPIR-V 1.5）
        set(shader_extra_flags --target-env=vulkan1.2)
    endif()
    add_custom_command(
        OUTPUT ${spirv_file}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${OW_SHADER_DIR}
        COMMAND ${GLSLC_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/${shader_file} -o ${spirv_file} ${shader_extra_flags}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${shader_file}
        COMMENT "编译着色器 ${shader_name}"
        VERBATIM
    )
    list(APPEND OW_SHADER_OUTPUTS ${spirv_file})
endforeach()
add_custom_target(ow_shaders DEPENDS ${OW_SHADER_OUTPUTS})

# 导入简化：链接 ow_engine 即自动构建 SPIR-V，并带上运行时 shader 路径。
# 外部项目只需：
#   add_subdirectory(OverWriteEngine ...)
#   target_link_libraries(game PRIVATE OverWriteEngine::engine)
add_library(OverWriteEngine::engine ALIAS ow_engine)
set_target_properties(ow_engine PROPERTIES EXPORT_NAME engine)
target_compile_definitions(ow_engine INTERFACE
    $<BUILD_INTERFACE:OW_SHADER_DIR="${OW_SHADER_DIR}">
)
add_dependencies(ow_engine ow_shaders)

# SDK 安装：共享库 + 公开头 + SPIR-V。静态构建的内部依赖无法安全导出，不注册安装。
if(BUILD_SHARED_LIBS)
    include(CMakePackageConfigHelpers)
    install(TARGETS ow_engine EXPORT OverWriteEngineTargets
        RUNTIME DESTINATION bin
        LIBRARY DESTINATION lib
        ARCHIVE DESTINATION lib)
    install(EXPORT OverWriteEngineTargets
        FILE OverWriteEngineTargets.cmake
        NAMESPACE OverWriteEngine::
        DESTINATION lib/cmake/OverWriteEngine)
    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/OverWriteEngineConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/OverWriteEngineConfig.cmake
        INSTALL_DESTINATION lib/cmake/OverWriteEngine)
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/OverWriteEngineConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion)
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/OverWriteEngineConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/OverWriteEngineConfigVersion.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/OverWriteEnginePlugin.cmake
        DESTINATION lib/cmake/OverWriteEngine)
    # 分发 SDK 时保留主许可证与第三方声明
    install(FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
        ${CMAKE_CURRENT_SOURCE_DIR}/NOTICE
        ${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
        DESTINATION share/OverWriteEngine)
    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/ow
        DESTINATION include)
    # 安装前需要先构建 ow_shaders（冒烟脚本先 build 再 install）
    install(DIRECTORY ${OW_SHADER_DIR}/
        DESTINATION share/OverWriteEngine/shaders
        FILES_MATCHING PATTERN "*.spv")
endif()

# 内置插件：物理模拟（重力 + 地面碰撞）
ow_add_plugin(ow_plugin_physics
    SOURCES plugins/physics/physics_plugin.cpp
    INCLUDE_DIRS plugins/physics)

ow_add_plugin(ow_plugin_spin
    SOURCES plugins/spin/spin_plugin.cpp
    INCLUDE_DIRS plugins/spin)

# 物理扩展插件：约束 / 触发区 / 角色控制器（共用 Context.physics）
ow_add_plugin(ow_plugin_joints
    SOURCES plugins/physics_joints/joints_plugin.cpp
    INCLUDE_DIRS plugins/physics_joints)

ow_add_plugin(ow_plugin_sensor
    SOURCES plugins/physics_sensor/sensor_plugin.cpp
    INCLUDE_DIRS plugins/physics_sensor)

ow_add_plugin(ow_plugin_character
    SOURCES plugins/physics_character/character_plugin.cpp
    INCLUDE_DIRS plugins/physics_character)

ow_add_plugin(ow_plugin_ragdoll
    SOURCES plugins/physics_ragdoll/ragdoll_plugin.cpp
    INCLUDE_DIRS plugins/physics_ragdoll)

ow_add_plugin(ow_plugin_fracture
    SOURCES plugins/physics_fracture/fracture_plugin.cpp
    INCLUDE_DIRS plugins/physics_fracture)

ow_add_plugin(ow_plugin_vehicle
    SOURCES plugins/physics_vehicle/vehicle_plugin.cpp
    INCLUDE_DIRS plugins/physics_vehicle)

ow_add_plugin(ow_plugin_buoyancy
    SOURCES plugins/physics_buoyancy/buoyancy_plugin.cpp
    INCLUDE_DIRS plugins/physics_buoyancy)

if(WEBKIT2GTK_FOUND)
    ow_add_plugin(ow_plugin_webview
        SOURCES plugins/webview/webview.cpp
        INCLUDE_DIRS plugins/webview
        DEPENDS PkgConfig::WEBKIT2GTK)
endif()

ow_add_plugin(ow_plugin_raytrace
    SOURCES plugins/raytrace/raytrace.cpp
    INCLUDE_DIRS plugins/raytrace)

ow_add_plugin(ow_plugin_gpu_sort
    SOURCES plugins/gpu_sort/gpu_sort.cpp
    INCLUDE_DIRS plugins/gpu_sort)

ow_add_plugin(ow_plugin_nav_grid
    SOURCES plugins/nav_grid/nav_grid.cpp
    INCLUDE_DIRS plugins/nav_grid)

# MMD 资产导入：PMX 模型与 VMD 动作解析（纯 CPU 数据接口）
ow_add_plugin(ow_plugin_mmd
    SOURCES plugins/mmd/mmd.cpp plugins/mmd/mmd_plugin.cpp
    INCLUDE_DIRS plugins/mmd)

# 多边形导航：三角形单元 + 共享边邻接 + A* + 漏斗平滑（支持分块流式）
ow_add_plugin(ow_plugin_nav_mesh
    SOURCES plugins/nav_mesh/nav_mesh.cpp
    INCLUDE_DIRS plugins/nav_mesh)

# 渲染风格插件：PBR（写实）与 NPR（Toon）材质预设 + 光照基线
ow_add_plugin(ow_plugin_render_pbr
    SOURCES plugins/render_pbr/render_pbr.cpp
    INCLUDE_DIRS plugins/render_pbr)

ow_add_plugin(ow_plugin_render_npr
    SOURCES plugins/render_npr/render_npr.cpp
    INCLUDE_DIRS plugins/render_npr)

# 内置插件：水体模拟（动态波浪水面）
ow_add_plugin(ow_plugin_water
    SOURCES plugins/water/water_plugin.cpp
    INCLUDE_DIRS plugins/water
    COMPILE_OPTIONS -O2)

# 最小示例：跑通"初始化 → 窗口 → 摄像机 → 主循环 → 渲染"的最短路径
add_executable(ow_sandbox examples/sandbox/main.cpp)
target_link_libraries(ow_sandbox PRIVATE ow_engine)
target_compile_options(ow_sandbox PRIVATE ${OW_WARNINGS})
add_dependencies(ow_sandbox ow_shaders)
target_compile_definitions(ow_sandbox PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 地形/植被示例：高度图分块 LOD + 植被撒点 + 风摆
add_executable(ow_terrain_demo examples/terrain_demo/main.cpp)
target_link_libraries(ow_terrain_demo PRIVATE ow_engine)
target_compile_options(ow_terrain_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_terrain_demo ow_shaders)
target_compile_definitions(ow_terrain_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
)

# 第一人称示例：纹理/光照/透明 + 物理 + 旋转 + 音频 + 脚本 + 调试 UI + 场景存读
add_executable(ow_first_person examples/first_person/main.cpp)
target_link_libraries(ow_first_person PRIVATE ow_engine ow_plugin_physics ow_plugin_spin imgui)
target_compile_options(ow_first_person PRIVATE ${OW_WARNINGS})
add_dependencies(ow_first_person ow_shaders)
target_compile_definitions(ow_first_person PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 物理游乐场示例：刚体形状 / 距离约束 / 铰链 / 触发区 / 角色控制器
add_executable(ow_physics_playground examples/physics_playground/main.cpp)
target_link_libraries(ow_physics_playground PRIVATE
    ow_engine ow_plugin_physics ow_plugin_joints ow_plugin_sensor ow_plugin_character)
target_compile_options(ow_physics_playground PRIVATE ${OW_WARNINGS})
add_dependencies(ow_physics_playground ow_shaders)
target_compile_definitions(ow_physics_playground PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 水体 SPH 示例：PBF 粒子流体 + Surface Nets 等值面
add_executable(ow_water_demo examples/water_demo/main.cpp)
target_link_libraries(ow_water_demo PRIVATE ow_engine ow_plugin_water)
target_compile_options(ow_water_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_water_demo ow_shaders)
target_compile_definitions(ow_water_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# Demo 游戏：第一人称物理射击场（角色/刚体/水体/音频/脚本/HUD）
add_executable(ow_shooter examples/shooter/main.cpp)
target_link_libraries(ow_shooter PRIVATE
    ow_engine ow_plugin_physics ow_plugin_character ow_plugin_water imgui)
target_compile_options(ow_shooter PRIVATE ${OW_WARNINGS})
add_dependencies(ow_shooter ow_shaders)
target_compile_definitions(ow_shooter PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 渲染风格对比：PBR（写实）与 NPR/Toon（风格化）
add_executable(ow_render_styles examples/render_styles/main.cpp)
target_link_libraries(ow_render_styles PRIVATE
    ow_engine ow_plugin_render_pbr ow_plugin_render_npr imgui)
target_compile_options(ow_render_styles PRIVATE ${OW_WARNINGS})
add_dependencies(ow_render_styles ow_shaders)
target_compile_definitions(ow_render_styles PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 离屏渲染 + 全屏后处理（RHI 多 pass 验证）
add_executable(ow_gi_demo examples/gi_demo/main.cpp)
target_link_libraries(ow_gi_demo PRIVATE ow_engine)
target_compile_options(ow_gi_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_gi_demo ow_shaders)
target_compile_definitions(ow_gi_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
)

# 虚拟大世界：流送分块 + cluster 几何 + GPU 剔除 + SDF clipmap + GI
add_executable(ow_virtual_world_demo examples/virtual_world_demo/main.cpp)
target_link_libraries(ow_virtual_world_demo PRIVATE ow_engine imgui)
target_compile_options(ow_virtual_world_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_virtual_world_demo ow_shaders)
target_compile_definitions(ow_virtual_world_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
)

# 技术漫游：第一人称 + cluster 几何 + GPU 剔除 + SDF clipmap + GI + Jolt 物理
add_executable(ow_tech_tour examples/tech_tour/main.cpp)
target_link_libraries(ow_tech_tour PRIVATE ow_engine imgui)
target_compile_options(ow_tech_tour PRIVATE ${OW_WARNINGS})
add_dependencies(ow_tech_tour ow_shaders)
target_compile_definitions(ow_tech_tour PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
)

add_executable(ow_offscreen examples/offscreen_demo/main.cpp)
target_link_libraries(ow_offscreen PRIVATE ow_engine imgui)
target_compile_options(ow_offscreen PRIVATE ${OW_WARNINGS})
add_dependencies(ow_offscreen ow_shaders)
target_compile_definitions(ow_offscreen PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 程序化森林：移植 atelier 的地形与世界生成（IBL/阴影/后处理/批处理）
add_executable(ow_forest_demo
    examples/forest_demo/main.cpp
    examples/forest_demo/terrain.cpp
    examples/forest_demo/world_gen.cpp
)
target_link_libraries(ow_forest_demo PRIVATE ow_engine imgui)
target_compile_options(ow_forest_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_forest_demo ow_shaders)
target_compile_definitions(ow_forest_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 模型格式示例：OBJ / GLB / FBX 同场景加载
add_executable(ow_model_viewer examples/model_viewer/main.cpp)
target_link_libraries(ow_model_viewer PRIVATE ow_engine imgui)
target_compile_options(ow_model_viewer PRIVATE ${OW_WARNINGS})
add_dependencies(ow_model_viewer ow_shaders)
target_compile_definitions(ow_model_viewer PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 场景流送示例：分块按相机距离加载/卸载
add_executable(ow_streaming_demo examples/streaming_demo/main.cpp)
target_link_libraries(ow_streaming_demo PRIVATE ow_engine imgui)
target_compile_options(ow_streaming_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_streaming_demo ow_shaders)
target_compile_definitions(ow_streaming_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
)

# 场景编辑器（最小版本）：实体列表 + 变换编辑 + 保存/加载
add_executable(ow_editor_demo examples/editor_demo/main.cpp)
target_link_libraries(ow_editor_demo PRIVATE ow_engine imgui)
target_compile_options(ow_editor_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_editor_demo ow_shaders)
target_compile_definitions(ow_editor_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 实例化渲染示例：大量共享网格 + LOD 的 draw call 对比
add_executable(ow_instancing_demo examples/instancing_demo/main.cpp)
target_link_libraries(ow_instancing_demo PRIVATE ow_engine imgui)
target_compile_options(ow_instancing_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_instancing_demo ow_shaders)
target_compile_definitions(ow_instancing_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 骨骼动画示例：glTF 蒙皮模型 + 关键帧动画 + GPU 蒙皮
# MMD 模型查看器：PMX + VMD，Toon 渲染与形态键面板
add_executable(ow_mmd_viewer examples/mmd_viewer/main.cpp)
target_link_libraries(ow_mmd_viewer PRIVATE ow_engine ow_plugin_mmd imgui)
target_compile_options(ow_mmd_viewer PRIVATE ${OW_WARNINGS})
add_dependencies(ow_mmd_viewer ow_shaders)
target_compile_definitions(ow_mmd_viewer PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
)

add_executable(ow_skinned_demo examples/skinned_demo/main.cpp)
target_link_libraries(ow_skinned_demo PRIVATE ow_engine imgui)
target_compile_options(ow_skinned_demo PRIVATE ${OW_WARNINGS})
add_dependencies(ow_skinned_demo ow_shaders)
target_compile_definitions(ow_skinned_demo PRIVATE
    OW_SHADER_DIR="${OW_SHADER_DIR}"
    OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
)

# 示例插件：ow_add_plugin 自动创建 OBJECT 库并链接 ow_engine
ow_add_plugin(ow_plugin_hello
    SOURCES examples/plugins/hello_plugin/hello_plugin.cpp
    INCLUDE_DIRS examples/plugins/hello_plugin)

# 性能基线工具（不注册为测试；改动前后对比用）
add_executable(ow_bench_perf tools/bench_perf.cpp)
target_link_libraries(ow_bench_perf PRIVATE ow_engine ow_plugin_water)
target_compile_options(ow_bench_perf PRIVATE ${OW_WARNINGS})

# LOD 离线生成工具：高模模型减面，输出 LOD OBJ + 清单 JSON
add_executable(ow_lodgen tools/lodgen.cpp)
target_link_libraries(ow_lodgen PRIVATE ow_engine)
target_compile_options(ow_lodgen PRIVATE ${OW_WARNINGS})

# 单元测试：include(CTest) 提供 BUILD_TESTING 开关（默认开启）
include(CTest)

# 测试注册：窗口默认隐藏（Window 读取 OW_HIDDEN），避免 ctest 运行时弹窗打扰；
# 手动运行示例不带该环境变量，窗口正常显示。着色器依赖保证单独构建测试目标时
# SPIR-V 也被编译。
function(ow_test NAME)
    add_test(NAME ${NAME} COMMAND ${ARGN})
    set_tests_properties(${NAME} PROPERTIES ENVIRONMENT "OW_HIDDEN=1")
    if(TARGET ${ARGV1})
        add_dependencies(${ARGV1} ow_shaders)
    endif()
endfunction()

if(BUILD_TESTING)
    add_executable(test_log tests/test_log.cpp)
    target_link_libraries(test_log PRIVATE ow_engine)
    target_compile_options(test_log PRIVATE ${OW_WARNINGS})
    ow_test(test_log test_log)

    # 总便捷头 <ow/ow.hpp>：验证所有公共头可共存（纯 CPU）
    add_executable(test_umbrella tests/test_umbrella.cpp)
    target_link_libraries(test_umbrella PRIVATE ow_engine)
    target_compile_options(test_umbrella PRIVATE ${OW_WARNINGS})
    ow_test(test_umbrella test_umbrella)

    add_executable(test_life tests/test_life.cpp)
    target_link_libraries(test_life PRIVATE ow_engine)
    target_compile_options(test_life PRIVATE ${OW_WARNINGS})
    ow_test(test_life test_life)

    add_executable(test_input tests/test_input.cpp)
    target_link_libraries(test_input PRIVATE ow_engine)
    target_compile_options(test_input PRIVATE ${OW_WARNINGS})
    ow_test(test_input test_input)

    add_executable(test_task tests/test_task.cpp)
    target_link_libraries(test_task PRIVATE ow_engine)
    target_compile_options(test_task PRIVATE ${OW_WARNINGS})
    ow_test(test_task test_task)

    add_executable(test_async_loader tests/test_async_loader.cpp)
    target_link_libraries(test_async_loader PRIVATE ow_engine)
    target_compile_options(test_async_loader PRIVATE ${OW_WARNINGS})
    ow_test(test_async_loader test_async_loader)

    add_executable(test_hot_reload tests/test_hot_reload.cpp)
    target_link_libraries(test_hot_reload PRIVATE ow_engine)
    target_compile_options(test_hot_reload PRIVATE ${OW_WARNINGS})
    ow_test(test_hot_reload test_hot_reload)

    add_executable(test_collect_cache tests/test_collect_cache.cpp)
    target_link_libraries(test_collect_cache PRIVATE ow_engine)
    target_compile_options(test_collect_cache PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_collect_cache PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_collect_cache test_collect_cache)

    add_executable(test_sdf_gi tests/test_sdf_gi.cpp)
    target_link_libraries(test_sdf_gi PRIVATE ow_engine)
    target_compile_options(test_sdf_gi PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_sdf_gi PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_sdf_gi test_sdf_gi)

    add_executable(test_sdf_reflection tests/test_sdf_reflection.cpp)
    target_link_libraries(test_sdf_reflection PRIVATE ow_engine)
    target_compile_options(test_sdf_reflection PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_sdf_reflection PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_sdf_reflection test_sdf_reflection)

    add_executable(test_particles tests/test_particles.cpp)
    target_link_libraries(test_particles PRIVATE ow_engine)
    target_compile_options(test_particles PRIVATE ${OW_WARNINGS})
    ow_test(test_particles test_particles)

    add_executable(test_particle_render tests/test_particle_render.cpp)
    target_link_libraries(test_particle_render PRIVATE ow_engine)
    target_compile_options(test_particle_render PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_particle_render PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_particle_render test_particle_render)

    add_executable(test_particle_depth_soft tests/test_particle_depth_soft.cpp)
    target_link_libraries(test_particle_depth_soft PRIVATE ow_engine)
    target_compile_options(test_particle_depth_soft PRIVATE ${OW_WARNINGS})
    ow_test(test_particle_depth_soft test_particle_depth_soft)

    add_executable(test_particle_soft tests/test_particle_soft.cpp)
    target_link_libraries(test_particle_soft PRIVATE ow_engine)
    target_compile_options(test_particle_soft PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_particle_soft PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_particle_soft test_particle_soft)

    add_executable(test_particle_order tests/test_particle_order.cpp)
    target_link_libraries(test_particle_order PRIVATE ow_engine)
    target_compile_options(test_particle_order PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_particle_order PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_particle_order test_particle_order)

    add_executable(test_taa tests/test_taa.cpp)
    target_link_libraries(test_taa PRIVATE ow_engine)
    target_compile_options(test_taa PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_taa PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_taa test_taa)

    add_executable(test_taa_velocity_depth tests/test_taa_velocity_depth.cpp)
    target_link_libraries(test_taa_velocity_depth PRIVATE ow_engine)
    target_compile_options(test_taa_velocity_depth PRIVATE ${OW_WARNINGS})
    ow_test(test_taa_velocity_depth test_taa_velocity_depth)

    add_executable(test_taa_motion_skinned tests/test_taa_motion_skinned.cpp)
    target_link_libraries(test_taa_motion_skinned PRIVATE ow_engine)
    target_compile_options(test_taa_motion_skinned PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_taa_motion_skinned PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_taa_motion_skinned test_taa_motion_skinned)

    add_executable(test_taa_motion tests/test_taa_motion.cpp)
    target_link_libraries(test_taa_motion PRIVATE ow_engine)
    target_compile_options(test_taa_motion PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_taa_motion PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_taa_motion test_taa_motion)

    add_executable(test_ssr tests/test_ssr.cpp)
    target_link_libraries(test_ssr PRIVATE ow_engine)
    target_compile_options(test_ssr PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_ssr PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_ssr test_ssr)

    add_executable(test_terrain tests/test_terrain.cpp)
    target_link_libraries(test_terrain PRIVATE ow_engine)
    target_compile_options(test_terrain PRIVATE ${OW_WARNINGS})
    ow_test(test_terrain test_terrain)

    add_executable(test_net tests/test_net.cpp)
    target_link_libraries(test_net PRIVATE ow_engine)
    target_compile_options(test_net PRIVATE ${OW_WARNINGS})
    ow_test(test_net test_net)

    add_executable(test_net_fragments tests/test_net_fragments.cpp)
    target_link_libraries(test_net_fragments PRIVATE ow_engine)
    target_compile_options(test_net_fragments PRIVATE ${OW_WARNINGS})
    ow_test(test_net_fragments test_net_fragments)

    add_executable(test_prediction tests/test_prediction.cpp)
    target_link_libraries(test_prediction PRIVATE ow_engine)
    target_compile_options(test_prediction PRIVATE ${OW_WARNINGS})
    ow_test(test_prediction test_prediction)

    add_executable(test_reliable tests/test_reliable.cpp)
    target_link_libraries(test_reliable PRIVATE ow_engine)
    target_compile_options(test_reliable PRIVATE ${OW_WARNINGS})
    ow_test(test_reliable test_reliable)

    add_executable(test_lag_compensation tests/test_lag_compensation.cpp)
    target_link_libraries(test_lag_compensation PRIVATE ow_engine)
    target_compile_options(test_lag_compensation PRIVATE ${OW_WARNINGS})
    ow_test(test_lag_compensation test_lag_compensation)

    add_executable(test_delta tests/test_delta.cpp)
    target_link_libraries(test_delta PRIVATE ow_engine)
    target_compile_options(test_delta PRIVATE ${OW_WARNINGS})
    ow_test(test_delta test_delta)

    add_executable(test_ownership tests/test_ownership.cpp)
    target_link_libraries(test_ownership PRIVATE ow_engine)
    target_compile_options(test_ownership PRIVATE ${OW_WARNINGS})
    ow_test(test_ownership test_ownership)

    add_executable(test_replication_schedule tests/test_replication_schedule.cpp)
    target_link_libraries(test_replication_schedule PRIVATE ow_engine)
    target_compile_options(test_replication_schedule PRIVATE ${OW_WARNINGS})
    ow_test(test_replication_schedule test_replication_schedule)

    add_executable(test_net_cipher tests/test_net_cipher.cpp)
    target_link_libraries(test_net_cipher PRIVATE ow_engine)
    target_compile_options(test_net_cipher PRIVATE ${OW_WARNINGS})
    ow_test(test_net_cipher test_net_cipher)

    add_executable(test_replication tests/test_replication.cpp)
    target_link_libraries(test_replication PRIVATE ow_engine)
    target_compile_options(test_replication PRIVATE ${OW_WARNINGS})
    ow_test(test_replication test_replication)

    add_executable(test_editor_box_select tests/test_editor_box_select.cpp)
    target_link_libraries(test_editor_box_select PRIVATE ow_engine)
    target_compile_options(test_editor_box_select PRIVATE ${OW_WARNINGS})
    ow_test(test_editor_box_select test_editor_box_select)

    add_executable(test_transparent_sort tests/test_transparent_sort.cpp)
    target_link_libraries(test_transparent_sort PRIVATE ow_engine)
    target_compile_options(test_transparent_sort PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_transparent_sort PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_transparent_sort test_transparent_sort)

    add_executable(test_ktx2 tests/test_ktx2.cpp)
    target_link_libraries(test_ktx2 PRIVATE ow_engine)
    target_compile_options(test_ktx2 PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_ktx2 PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/assets"
    )
    if(OW_HAVE_ZSTD)
        target_compile_definitions(test_ktx2 PRIVATE OW_HAVE_ZSTD)
        target_include_directories(test_ktx2 PRIVATE ${ZSTD_INCLUDE_DIR})
        target_link_libraries(test_ktx2 PRIVATE ${ZSTD_LIBRARY})
    endif()
    ow_test(test_ktx2 test_ktx2)

    add_executable(test_ktx2_gpu tests/test_ktx2_gpu.cpp)
    target_link_libraries(test_ktx2_gpu PRIVATE ow_engine)
    target_compile_options(test_ktx2_gpu PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_ktx2_gpu PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/assets"
    )
    ow_test(test_ktx2_gpu test_ktx2_gpu)

    add_executable(test_ktx2_mip tests/test_ktx2_mip.cpp)
    target_link_libraries(test_ktx2_mip PRIVATE ow_engine)
    target_compile_options(test_ktx2_mip PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_ktx2_mip PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_ktx2_mip test_ktx2_mip)

    add_executable(test_ktx2_bc7_array tests/test_ktx2_bc7_array.cpp)
    target_link_libraries(test_ktx2_bc7_array PRIVATE ow_engine bc7enc)
    target_include_directories(test_ktx2_bc7_array PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/bc7enc)
    target_compile_options(test_ktx2_bc7_array PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_ktx2_bc7_array PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_ktx2_bc7_array test_ktx2_bc7_array)

    add_executable(test_transparent_large_mesh tests/test_transparent_large_mesh.cpp)
    target_link_libraries(test_transparent_large_mesh PRIVATE ow_engine)
    target_compile_options(test_transparent_large_mesh PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_transparent_large_mesh PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_transparent_large_mesh test_transparent_large_mesh)

    add_executable(test_terrain_collision tests/test_terrain_collision.cpp)
    target_link_libraries(test_terrain_collision PRIVATE ow_engine)
    target_compile_options(test_terrain_collision PRIVATE ${OW_WARNINGS})
    ow_test(test_terrain_collision test_terrain_collision)

    add_executable(test_physics_shapes_joints tests/test_physics_shapes_joints.cpp)
    target_link_libraries(test_physics_shapes_joints PRIVATE ow_engine)
    target_compile_options(test_physics_shapes_joints PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_shapes_joints test_physics_shapes_joints)

    add_executable(test_gi_scene_mrt tests/test_gi_scene_mrt.cpp)
    target_link_libraries(test_gi_scene_mrt PRIVATE ow_engine)
    target_compile_options(test_gi_scene_mrt PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gi_scene_mrt PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_gi_scene_mrt test_gi_scene_mrt)

    add_executable(test_mrt tests/test_mrt.cpp)
    target_link_libraries(test_mrt PRIVATE ow_engine)
    target_compile_options(test_mrt PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_mrt PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    add_executable(test_cluster_scene tests/test_cluster_scene.cpp)
    target_link_libraries(test_cluster_scene PRIVATE ow_engine)
    target_compile_options(test_cluster_scene PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_cluster_scene PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_cluster_scene test_cluster_scene)

    add_executable(test_submesh_cluster tests/test_submesh_cluster.cpp)
    target_link_libraries(test_submesh_cluster PRIVATE ow_engine)
    target_compile_options(test_submesh_cluster PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_submesh_cluster PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_submesh_cluster test_submesh_cluster)

    add_executable(test_submesh_lod tests/test_submesh_lod.cpp)
    target_link_libraries(test_submesh_lod PRIVATE ow_engine)
    target_compile_options(test_submesh_lod PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_submesh_lod PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_submesh_lod test_submesh_lod)

    add_executable(test_streamed_sdf tests/test_streamed_sdf.cpp)
    target_link_libraries(test_streamed_sdf PRIVATE ow_engine)
    target_compile_options(test_streamed_sdf PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_streamed_sdf PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_streamed_sdf test_streamed_sdf)

    add_executable(test_sdf_clipmap tests/test_sdf_clipmap.cpp)
    target_link_libraries(test_sdf_clipmap PRIVATE ow_engine)
    target_compile_options(test_sdf_clipmap PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_sdf_clipmap PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_sdf_clipmap test_sdf_clipmap)

    add_executable(test_sdf_stable_id tests/test_sdf_stable_id.cpp)
    target_link_libraries(test_sdf_stable_id PRIVATE ow_engine)
    target_compile_options(test_sdf_stable_id PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_stable_id test_sdf_stable_id)

    add_executable(test_sdf_bricks tests/test_sdf_bricks.cpp)
    target_link_libraries(test_sdf_bricks PRIVATE ow_engine)
    target_compile_options(test_sdf_bricks PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_bricks test_sdf_bricks)

    add_executable(test_sdf_incremental tests/test_sdf_incremental.cpp)
    target_link_libraries(test_sdf_incremental PRIVATE ow_engine)
    target_compile_options(test_sdf_incremental PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_incremental test_sdf_incremental)

    add_executable(test_gi_pass tests/test_gi_pass.cpp)
    target_link_libraries(test_gi_pass PRIVATE ow_engine)
    target_compile_options(test_gi_pass PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gi_pass PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_gi_pass test_gi_pass)

    add_executable(test_mrt_forward tests/test_mrt_forward.cpp)
    target_link_libraries(test_mrt_forward PRIVATE ow_engine)
    target_compile_options(test_mrt_forward PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_mrt_forward PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_mrt_forward test_mrt_forward)

    ow_test(test_mrt test_mrt)

    add_executable(test_gi_accumulation tests/test_gi_accumulation.cpp)
    target_link_libraries(test_gi_accumulation PRIVATE ow_engine)
    target_compile_options(test_gi_accumulation PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gi_accumulation PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_gi_accumulation test_gi_accumulation)

    add_executable(test_gi_temporal tests/test_gi_temporal.cpp)
    target_link_libraries(test_gi_temporal PRIVATE ow_engine)
    target_compile_options(test_gi_temporal PRIVATE ${OW_WARNINGS})
    ow_test(test_gi_temporal test_gi_temporal)

    add_executable(test_scene_sdf tests/test_scene_sdf.cpp)
    target_link_libraries(test_scene_sdf PRIVATE ow_engine)
    target_compile_options(test_scene_sdf PRIVATE ${OW_WARNINGS})
    ow_test(test_scene_sdf test_scene_sdf)

    add_executable(test_mesh_sdf tests/test_mesh_sdf.cpp)
    target_link_libraries(test_mesh_sdf PRIVATE ow_engine)
    target_compile_options(test_mesh_sdf PRIVATE ${OW_WARNINGS})
    ow_test(test_mesh_sdf test_mesh_sdf)

    add_executable(test_sdf_ao tests/test_sdf_ao.cpp)
    target_link_libraries(test_sdf_ao PRIVATE ow_engine)
    target_compile_options(test_sdf_ao PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_sdf_ao PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_sdf_ao test_sdf_ao)

    add_executable(test_hzb tests/test_hzb.cpp)
    target_link_libraries(test_hzb PRIVATE ow_engine)
    target_compile_options(test_hzb PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_hzb PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_hzb test_hzb)

    add_executable(test_cluster_cull_gpu tests/test_cluster_cull_gpu.cpp)
    target_link_libraries(test_cluster_cull_gpu PRIVATE ow_engine)
    target_compile_options(test_cluster_cull_gpu PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_cluster_cull_gpu PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_cluster_cull_gpu test_cluster_cull_gpu)

    add_executable(test_software_raster_fifo tests/test_software_raster_fifo.cpp)
    target_link_libraries(test_software_raster_fifo PRIVATE ow_engine)
    target_compile_options(test_software_raster_fifo PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_software_raster_fifo PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_software_raster_fifo test_software_raster_fifo)

    add_executable(test_software_raster_tile tests/test_software_raster_tile.cpp)
    target_link_libraries(test_software_raster_tile PRIVATE ow_engine)
    target_compile_options(test_software_raster_tile PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_software_raster_tile PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_software_raster_tile test_software_raster_tile)

    add_executable(test_software_raster_hw tests/test_software_raster_hw.cpp)
    target_link_libraries(test_software_raster_hw PRIVATE ow_engine)
    target_compile_options(test_software_raster_hw PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_software_raster_hw PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_software_raster_hw test_software_raster_hw)

    add_executable(test_software_raster_depth tests/test_software_raster_depth.cpp)
    target_link_libraries(test_software_raster_depth PRIVATE ow_engine)
    target_compile_options(test_software_raster_depth PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_software_raster_depth PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_software_raster_depth test_software_raster_depth)

    add_executable(test_cluster_raster tests/test_cluster_raster.cpp)
    target_link_libraries(test_cluster_raster PRIVATE ow_engine)
    target_compile_options(test_cluster_raster PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_cluster_raster PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_cluster_raster test_cluster_raster)

    add_executable(test_tree_lod tests/test_tree_lod.cpp)
    target_link_libraries(test_tree_lod PRIVATE ow_engine)
    target_compile_options(test_tree_lod PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_tree_lod PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_tree_lod test_tree_lod)

    add_executable(test_software_raster tests/test_software_raster.cpp)
    target_link_libraries(test_software_raster PRIVATE ow_engine)
    target_compile_options(test_software_raster PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_software_raster PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_software_raster test_software_raster)

    add_executable(test_storage_image tests/test_storage_image.cpp)
    target_link_libraries(test_storage_image PRIVATE ow_engine)
    target_compile_options(test_storage_image PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_storage_image PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_storage_image test_storage_image)

    add_executable(test_compute tests/test_compute.cpp)
    target_link_libraries(test_compute PRIVATE ow_engine)
    target_compile_options(test_compute PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_compute PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_compute test_compute)

    add_executable(test_rt_shadow tests/test_rt_shadow.cpp)
    target_link_libraries(test_rt_shadow PRIVATE ow_engine)
    target_compile_options(test_rt_shadow PRIVATE ${OW_WARNINGS})
    ow_test(test_rt_shadow test_rt_shadow)

    add_executable(test_ray_tracing tests/test_ray_tracing.cpp)
    target_link_libraries(test_ray_tracing PRIVATE ow_engine)
    target_compile_options(test_ray_tracing PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_ray_tracing PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_ray_tracing test_ray_tracing)

    add_executable(test_sprite_batch tests/test_sprite_batch.cpp)
    target_link_libraries(test_sprite_batch PRIVATE ow_engine)
    target_compile_options(test_sprite_batch PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_sprite_batch PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_sprite_batch test_sprite_batch)

    add_executable(test_ui tests/test_ui.cpp)
    target_link_libraries(test_ui PRIVATE ow_engine)
    target_compile_options(test_ui PRIVATE ${OW_WARNINGS})
    ow_test(test_ui test_ui)

    add_executable(test_sprite_animation tests/test_sprite_animation.cpp)
    target_link_libraries(test_sprite_animation PRIVATE ow_engine)
    target_compile_options(test_sprite_animation PRIVATE ${OW_WARNINGS})
    ow_test(test_sprite_animation test_sprite_animation)

    find_program(OW_PYTHON3_EXECUTABLE python3)
    if(OW_PYTHON3_EXECUTABLE)
        ow_test(test_sprite_atlas ${OW_PYTHON3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/sprite_atlas.py --self-test)
    endif()

    add_executable(test_cluster_lod_gpu tests/test_cluster_lod_gpu.cpp)
    target_link_libraries(test_cluster_lod_gpu PRIVATE ow_engine)
    target_compile_options(test_cluster_lod_gpu PRIVATE ${OW_WARNINGS})
    ow_test(test_cluster_lod_gpu test_cluster_lod_gpu)

    add_executable(test_cluster_lod tests/test_cluster_lod.cpp)
    target_link_libraries(test_cluster_lod PRIVATE ow_engine)
    target_compile_options(test_cluster_lod PRIVATE ${OW_WARNINGS})
    ow_test(test_cluster_lod test_cluster_lod)

    add_executable(test_cluster_mesh tests/test_cluster_mesh.cpp)
    target_link_libraries(test_cluster_mesh PRIVATE ow_engine)
    target_compile_options(test_cluster_mesh PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_cluster_mesh PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_cluster_mesh test_cluster_mesh)

    add_executable(test_fbx_occlusion tests/test_fbx_occlusion.cpp)
    target_link_libraries(test_fbx_occlusion PRIVATE ow_engine)
    target_compile_options(test_fbx_occlusion PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_fbx_occlusion PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_fbx_occlusion test_fbx_occlusion)

    add_executable(test_gltf_occlusion tests/test_gltf_occlusion.cpp)
    target_link_libraries(test_gltf_occlusion PRIVATE ow_engine)
    target_compile_options(test_gltf_occlusion PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gltf_occlusion PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_gltf_occlusion test_gltf_occlusion)

    add_executable(test_gltf_material_maps tests/test_gltf_material_maps.cpp)
    target_link_libraries(test_gltf_material_maps PRIVATE ow_engine)
    target_compile_options(test_gltf_material_maps PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gltf_material_maps PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/assets"
    )
    ow_test(test_gltf_material_maps test_gltf_material_maps)

    add_executable(test_gltf_data_uri tests/test_gltf_data_uri.cpp)
    target_link_libraries(test_gltf_data_uri PRIVATE ow_engine)
    target_compile_options(test_gltf_data_uri PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gltf_data_uri PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/assets"
    )
    ow_test(test_gltf_data_uri test_gltf_data_uri)

    # 示例自动化冒烟：启动 60 帧后自动退出，断言无崩溃（需要显示环境）
    ow_test(test_example_editor_import ow_editor_demo --self-test-import --no-validation)
    ow_test(test_example_editor_hierarchy ow_editor_demo --self-test-hierarchy --no-validation)
    ow_test(test_example_editor_tree ow_editor_demo --self-test-tree --no-validation)
    ow_test(test_example_editor_box_select ow_editor_demo --self-test-box --no-validation)
    ow_test(test_example_first_person ow_first_person --frames 60 --no-validation)
    ow_test(test_example_forest_demo ow_forest_demo --frames 60 --no-validation)
    ow_test(test_example_gi_demo ow_gi_demo --frames 240)
    ow_test(test_example_virtual_world ow_virtual_world_demo --frames 90)
    ow_test(test_example_virtual_world_soak ow_virtual_world_demo --frames 240)
    ow_test(test_example_virtual_world_long_soak ow_virtual_world_demo --frames 2000)
    ow_test(test_example_tech_tour ow_tech_tour --frames 120)
    ow_test(test_example_offscreen ow_offscreen --frames 60)
    ow_test(test_example_terrain ow_terrain_demo --frames 60)
    set_tests_properties(test_example_first_person test_example_forest_demo
        test_example_gi_demo test_example_virtual_world
        test_example_virtual_world_soak test_example_virtual_world_long_soak
        test_example_tech_tour test_example_offscreen test_example_terrain
        PROPERTIES
        TIMEOUT 900
        PASS_REGULAR_EXPRESSION "关闭|closed|退出"
    )

    add_executable(test_forest_stream_soak tests/test_forest_stream_soak.cpp)
    target_link_libraries(test_forest_stream_soak PRIVATE ow_engine)
    target_compile_options(test_forest_stream_soak PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_forest_stream_soak PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_forest_stream_soak test_forest_stream_soak)

    add_executable(test_fbx_emissive tests/test_fbx_emissive.cpp)
    target_link_libraries(test_fbx_emissive PRIVATE ow_engine)
    target_compile_options(test_fbx_emissive PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_fbx_emissive PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_fbx_emissive test_fbx_emissive)

    add_executable(test_forest_soak tests/test_forest_soak.cpp)
    target_link_libraries(test_forest_soak PRIVATE ow_engine)
    target_compile_options(test_forest_soak PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_forest_soak PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_forest_soak test_forest_soak)

    add_executable(test_cube tests/test_cube.cpp)
    target_link_libraries(test_cube PRIVATE ow_engine)
    target_compile_options(test_cube PRIVATE ${OW_WARNINGS})
    ow_test(test_cube test_cube)

    add_executable(test_mt_stress tests/test_mt_stress.cpp)
    target_link_libraries(test_mt_stress PRIVATE ow_engine)
    target_compile_options(test_mt_stress PRIVATE ${OW_WARNINGS})
    ow_test(test_mt_stress test_mt_stress)

    add_executable(test_gpu_soak tests/test_gpu_soak.cpp)
    target_link_libraries(test_gpu_soak PRIVATE ow_engine)
    target_compile_options(test_gpu_soak PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_gpu_soak PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_gpu_soak test_gpu_soak)

    add_executable(test_scene_stress tests/test_scene_stress.cpp)
    target_link_libraries(test_scene_stress PRIVATE ow_engine)
    target_compile_options(test_scene_stress PRIVATE ${OW_WARNINGS})
    ow_test(test_scene_stress test_scene_stress)

    add_executable(test_streaming tests/test_streaming.cpp)
    target_link_libraries(test_streaming PRIVATE ow_engine)
    target_compile_options(test_streaming PRIVATE ${OW_WARNINGS})
    ow_test(test_streaming test_streaming)

    add_executable(test_editor tests/test_editor.cpp)
    target_link_libraries(test_editor PRIVATE ow_engine)
    target_compile_options(test_editor PRIVATE ${OW_WARNINGS})
    ow_test(test_editor test_editor)

    add_executable(test_async_assets tests/test_async_assets.cpp)
    target_link_libraries(test_async_assets PRIVATE ow_engine)
    target_compile_options(test_async_assets PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_async_assets PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets")
    ow_test(test_async_assets test_async_assets)

    add_executable(test_render_batch tests/test_render_batch.cpp)
    target_link_libraries(test_render_batch PRIVATE ow_engine)
    target_compile_options(test_render_batch PRIVATE ${OW_WARNINGS})
    ow_test(test_render_batch test_render_batch)

    add_executable(test_culling tests/test_culling.cpp)
    target_link_libraries(test_culling PRIVATE ow_engine)
    target_compile_options(test_culling PRIVATE ${OW_WARNINGS})
    ow_test(test_culling test_culling)

    add_executable(test_anim tests/test_anim.cpp)
    target_link_libraries(test_anim PRIVATE ow_engine)
    target_compile_options(test_anim PRIVATE ${OW_WARNINGS})
    ow_test(test_anim test_anim)

    add_executable(test_bone_spring tests/test_bone_spring.cpp)
    target_link_libraries(test_bone_spring PRIVATE ow_engine)
    target_compile_options(test_bone_spring PRIVATE ${OW_WARNINGS})
    ow_test(test_bone_spring test_bone_spring)

    add_executable(test_morph_player tests/test_morph_player.cpp)
    target_link_libraries(test_morph_player PRIVATE ow_engine)
    target_compile_options(test_morph_player PRIVATE ${OW_WARNINGS})
    ow_test(test_morph_player test_morph_player)

    add_executable(test_mesh_morph tests/test_mesh_morph.cpp)
    target_link_libraries(test_mesh_morph PRIVATE ow_engine)
    target_compile_options(test_mesh_morph PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_mesh_morph PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/assets"
    )
    ow_test(test_mesh_morph test_mesh_morph)

    add_executable(test_state_machine tests/test_state_machine.cpp)
    target_link_libraries(test_state_machine PRIVATE ow_engine)
    target_compile_options(test_state_machine PRIVATE ${OW_WARNINGS})
    ow_test(test_state_machine test_state_machine)

    # 自动化渲染冒烟：离屏渲染 + 读回像素断言（无显示环境时自动跳过）
    add_executable(test_shadow_min tests/test_shadow_min.cpp)
    target_link_libraries(test_shadow_min PRIVATE ow_engine)
    target_compile_options(test_shadow_min PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_shadow_min PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_shadow_min test_shadow_min)

    add_executable(test_render_smoke tests/test_render_smoke.cpp)
    target_link_libraries(test_render_smoke PRIVATE ow_engine)
    target_compile_options(test_render_smoke PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_render_smoke PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_render_smoke test_render_smoke)

    add_executable(test_skinned_model tests/test_skinned_model.cpp)
    target_link_libraries(test_skinned_model PRIVATE ow_engine)
    target_compile_options(test_skinned_model PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_skinned_model PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets")
    ow_test(test_skinned_model test_skinned_model)

    add_executable(test_multi_skin tests/test_multi_skin.cpp)
    target_link_libraries(test_multi_skin PRIVATE ow_engine)
    target_compile_options(test_multi_skin PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_multi_skin PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets")
    ow_test(test_multi_skin test_multi_skin)

    add_executable(test_multi_skin_gpu tests/test_multi_skin_gpu.cpp)
    target_link_libraries(test_multi_skin_gpu PRIVATE ow_engine)
    target_compile_options(test_multi_skin_gpu PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_multi_skin_gpu PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_multi_skin_gpu test_multi_skin_gpu)

    # 插件系统：注册表逻辑 + 生命周期 + 双 TU 重名 fixture + hello 插件链入（链接即安装）
    add_executable(test_plugin
        tests/test_plugin.cpp
        tests/test_plugin_dup_a.cpp
        tests/test_plugin_dup_b.cpp
    )
    target_link_libraries(test_plugin PRIVATE ow_engine ow_plugin_hello)
    target_compile_options(test_plugin PRIVATE ${OW_WARNINGS})
    ow_test(test_plugin test_plugin)

    add_executable(test_scene tests/test_scene.cpp)
    target_link_libraries(test_scene PRIVATE ow_engine)
    target_compile_options(test_scene PRIVATE ${OW_WARNINGS})
    ow_test(test_scene test_scene)

    add_executable(test_physics_plugin tests/test_physics_plugin.cpp)
    target_link_libraries(test_physics_plugin PRIVATE ow_engine ow_plugin_physics)
    target_compile_options(test_physics_plugin PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_plugin test_physics_plugin)

    add_executable(test_water_plugin tests/test_water_plugin.cpp)
    target_link_libraries(test_water_plugin PRIVATE ow_engine ow_plugin_water)
    target_compile_options(test_water_plugin PRIVATE ${OW_WARNINGS})
    ow_test(test_water_plugin test_water_plugin)

    add_executable(test_transparent_tri_sort tests/test_transparent_tri_sort.cpp)
    target_link_libraries(test_transparent_tri_sort PRIVATE ow_engine)
    target_compile_options(test_transparent_tri_sort PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_transparent_tri_sort PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_transparent_tri_sort test_transparent_tri_sort)

    add_executable(test_scene_hierarchy tests/test_scene_hierarchy.cpp)
    target_link_libraries(test_scene_hierarchy PRIVATE ow_engine)
    target_compile_options(test_scene_hierarchy PRIVATE ${OW_WARNINGS})
    ow_test(test_scene_hierarchy test_scene_hierarchy)

    add_executable(test_scene_hierarchy_gpu tests/test_scene_hierarchy_gpu.cpp)
    target_link_libraries(test_scene_hierarchy_gpu PRIVATE ow_engine)
    target_compile_options(test_scene_hierarchy_gpu PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_scene_hierarchy_gpu PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
    )
    ow_test(test_scene_hierarchy_gpu test_scene_hierarchy_gpu)

    add_executable(test_serialize tests/test_serialize.cpp)
    target_link_libraries(test_serialize PRIVATE ow_engine)
    target_compile_options(test_serialize PRIVATE ${OW_WARNINGS})
    ow_test(test_serialize test_serialize)

    add_executable(test_scene_inline_assets tests/test_scene_inline_assets.cpp)
    target_link_libraries(test_scene_inline_assets PRIVATE ow_engine bc7enc)
    target_include_directories(test_scene_inline_assets PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/bc7enc)
    target_compile_options(test_scene_inline_assets PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_scene_inline_assets PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_scene_inline_assets test_scene_inline_assets)

    add_executable(test_script tests/test_script.cpp)
    target_link_libraries(test_script PRIVATE ow_engine)
    target_compile_options(test_script PRIVATE ${OW_WARNINGS})
    ow_test(test_script test_script)

    add_executable(test_script_allocation tests/test_script_allocation.cpp)
    target_link_libraries(test_script_allocation PRIVATE ow_engine)
    target_compile_options(test_script_allocation PRIVATE ${OW_WARNINGS})
    ow_test(test_script_allocation test_script_allocation)

    add_executable(test_audio tests/test_audio.cpp)
    target_link_libraries(test_audio PRIVATE ow_engine)
    target_compile_options(test_audio PRIVATE ${OW_WARNINGS})
    ow_test(test_audio test_audio)

    add_executable(test_physics_world tests/test_physics_world.cpp)
    target_link_libraries(test_physics_world PRIVATE ow_engine)
    target_compile_options(test_physics_world PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_world test_physics_world)

    add_executable(test_physics_multi_world tests/test_physics_multi_world.cpp)
    target_link_libraries(test_physics_multi_world PRIVATE ow_engine)
    target_compile_options(test_physics_multi_world PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_multi_world test_physics_multi_world)

    add_executable(test_sdf_clipmap_textures tests/test_sdf_clipmap_textures.cpp)
    target_link_libraries(test_sdf_clipmap_textures PRIVATE ow_engine)
    target_compile_options(test_sdf_clipmap_textures PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_clipmap_textures test_sdf_clipmap_textures)

    add_executable(test_gi_world_fill tests/test_gi_world_fill.cpp)
    target_link_libraries(test_gi_world_fill PRIVATE ow_engine)
    target_compile_options(test_gi_world_fill PRIVATE ${OW_WARNINGS})
    ow_test(test_gi_world_fill test_gi_world_fill)

    add_executable(test_gpu_grass tests/test_gpu_grass.cpp)
    target_link_libraries(test_gpu_grass PRIVATE ow_engine)
    target_compile_options(test_gpu_grass PRIVATE ${OW_WARNINGS})
    ow_test(test_gpu_grass test_gpu_grass)

    add_executable(test_sdf_triangle_tangent tests/test_sdf_triangle_tangent.cpp)
    target_link_libraries(test_sdf_triangle_tangent PRIVATE ow_engine)
    target_compile_options(test_sdf_triangle_tangent PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_triangle_tangent test_sdf_triangle_tangent)

    add_executable(test_sdf_tangent_basis tests/test_sdf_tangent_basis.cpp)
    target_link_libraries(test_sdf_tangent_basis PRIVATE ow_engine)
    target_compile_options(test_sdf_tangent_basis PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_tangent_basis test_sdf_tangent_basis)

    add_executable(test_sdf_normal_map tests/test_sdf_normal_map.cpp)
    target_link_libraries(test_sdf_normal_map PRIVATE ow_engine)
    target_compile_options(test_sdf_normal_map PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_normal_map test_sdf_normal_map)

    add_executable(test_sdf_uv_scale tests/test_sdf_uv_scale.cpp)
    target_link_libraries(test_sdf_uv_scale PRIVATE ow_engine)
    target_compile_options(test_sdf_uv_scale PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_uv_scale test_sdf_uv_scale)

    add_executable(test_sdf_many_layers tests/test_sdf_many_layers.cpp)
    target_link_libraries(test_sdf_many_layers PRIVATE ow_engine)
    target_compile_options(test_sdf_many_layers PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_many_layers test_sdf_many_layers)

    add_executable(test_sdf_textured_reflection tests/test_sdf_textured_reflection.cpp)
    target_link_libraries(test_sdf_textured_reflection PRIVATE ow_engine)
    target_compile_options(test_sdf_textured_reflection PRIVATE ${OW_WARNINGS})
    ow_test(test_sdf_textured_reflection test_sdf_textured_reflection)

    add_executable(test_vegetation_density tests/test_vegetation_density.cpp)
    target_link_libraries(test_vegetation_density PRIVATE ow_engine)
    target_compile_options(test_vegetation_density PRIVATE ${OW_WARNINGS})
    ow_test(test_vegetation_density test_vegetation_density)

    add_executable(test_terrain_edit_layer tests/test_terrain_edit_layer.cpp)
    target_link_libraries(test_terrain_edit_layer PRIVATE ow_engine)
    target_compile_options(test_terrain_edit_layer PRIVATE ${OW_WARNINGS})
    ow_test(test_terrain_edit_layer test_terrain_edit_layer)

    add_executable(test_terrain_import tests/test_terrain_import.cpp)
    target_link_libraries(test_terrain_import PRIVATE ow_engine)
    target_compile_options(test_terrain_import PRIVATE ${OW_WARNINGS})
    ow_test(test_terrain_import test_terrain_import)

    add_executable(test_nav_mesh tests/test_nav_mesh.cpp)
    target_link_libraries(test_nav_mesh PRIVATE ow_engine ow_plugin_nav_mesh)
    target_compile_options(test_nav_mesh PRIVATE ${OW_WARNINGS})
    target_include_directories(test_nav_mesh PRIVATE plugins/nav_mesh)
    ow_test(test_nav_mesh test_nav_mesh)

    add_executable(test_skinned_toon tests/test_skinned_toon.cpp)
    target_link_libraries(test_skinned_toon PRIVATE ow_engine)
    target_compile_options(test_skinned_toon PRIVATE ${OW_WARNINGS})
    add_dependencies(test_skinned_toon ow_shaders)
    target_compile_definitions(test_skinned_toon PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets"
    )
    ow_test(test_skinned_toon test_skinned_toon)

    add_executable(test_mmd tests/test_mmd.cpp)
    target_link_libraries(test_mmd PRIVATE ow_engine ow_plugin_mmd)
    target_compile_options(test_mmd PRIVATE ${OW_WARNINGS})
    ow_test(test_mmd test_mmd)

    add_executable(test_nav_grid tests/test_nav_grid.cpp)
    target_link_libraries(test_nav_grid PRIVATE ow_engine ow_plugin_nav_grid)
    target_compile_options(test_nav_grid PRIVATE ${OW_WARNINGS})
    ow_test(test_nav_grid test_nav_grid)

    add_executable(test_gpu_sort tests/test_gpu_sort.cpp)
    target_link_libraries(test_gpu_sort PRIVATE ow_engine ow_plugin_gpu_sort)
    target_compile_options(test_gpu_sort PRIVATE ${OW_WARNINGS})
    ow_test(test_gpu_sort test_gpu_sort)

    add_executable(test_transparent_sort_service tests/test_transparent_sort_service.cpp)
    target_link_libraries(test_transparent_sort_service PRIVATE ow_engine ow_plugin_gpu_sort)
    target_compile_options(test_transparent_sort_service PRIVATE ${OW_WARNINGS})
    target_include_directories(test_transparent_sort_service PRIVATE plugins/gpu_sort)
    ow_test(test_transparent_sort_service test_transparent_sort_service)

    add_executable(test_raytrace tests/test_raytrace.cpp)
    target_link_libraries(test_raytrace PRIVATE ow_engine ow_plugin_raytrace)
    target_compile_options(test_raytrace PRIVATE ${OW_WARNINGS})
    ow_test(test_raytrace test_raytrace)

    if(WEBKIT2GTK_FOUND)
        add_executable(test_webview tests/test_webview.cpp)
        target_link_libraries(test_webview PRIVATE
            ow_engine ow_plugin_webview PkgConfig::WEBKIT2GTK)
        target_compile_options(test_webview PRIVATE ${OW_WARNINGS})
        ow_test(test_webview test_webview)

        add_executable(test_webview_keyboard tests/test_webview_keyboard.cpp)
        target_link_libraries(test_webview_keyboard PRIVATE
            ow_engine ow_plugin_webview PkgConfig::WEBKIT2GTK)
        target_compile_options(test_webview_keyboard PRIVATE ${OW_WARNINGS})
        ow_test(test_webview_keyboard test_webview_keyboard)

        add_executable(test_webview_scroll tests/test_webview_scroll.cpp)
        target_link_libraries(test_webview_scroll PRIVATE
            ow_engine ow_plugin_webview PkgConfig::WEBKIT2GTK)
        target_compile_options(test_webview_scroll PRIVATE ${OW_WARNINGS})
        ow_test(test_webview_scroll test_webview_scroll)

        add_executable(test_webview_drag tests/test_webview_drag.cpp)
        target_link_libraries(test_webview_drag PRIVATE
            ow_engine ow_plugin_webview PkgConfig::WEBKIT2GTK)
        target_compile_options(test_webview_drag PRIVATE ${OW_WARNINGS})
        ow_test(test_webview_drag test_webview_drag)

        add_executable(test_webview_ime tests/test_webview_ime.cpp)
        target_link_libraries(test_webview_ime PRIVATE
            ow_engine ow_plugin_webview PkgConfig::WEBKIT2GTK)
        target_compile_options(test_webview_ime PRIVATE ${OW_WARNINGS})
        ow_test(test_webview_ime test_webview_ime)
    endif()

    add_executable(test_physics_buoyancy tests/test_physics_buoyancy.cpp)
    target_link_libraries(test_physics_buoyancy PRIVATE ow_engine ow_plugin_buoyancy)
    target_compile_options(test_physics_buoyancy PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_buoyancy test_physics_buoyancy)

    add_executable(test_physics_vehicle tests/test_physics_vehicle.cpp)
    target_link_libraries(test_physics_vehicle PRIVATE ow_engine ow_plugin_vehicle)
    target_compile_options(test_physics_vehicle PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_vehicle test_physics_vehicle)

    add_executable(test_physics_fracture tests/test_physics_fracture.cpp)
    target_link_libraries(test_physics_fracture PRIVATE ow_engine ow_plugin_fracture)
    target_compile_options(test_physics_fracture PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_fracture test_physics_fracture)

    add_executable(test_physics_ragdoll tests/test_physics_ragdoll.cpp)
    target_link_libraries(test_physics_ragdoll PRIVATE ow_engine ow_plugin_ragdoll)
    target_compile_options(test_physics_ragdoll PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_ragdoll test_physics_ragdoll)

    add_executable(test_physics_extensions tests/test_physics_extensions.cpp)
    target_link_libraries(test_physics_extensions PRIVATE
        ow_engine ow_plugin_physics ow_plugin_joints ow_plugin_sensor ow_plugin_character)
    target_compile_options(test_physics_extensions PRIVATE ${OW_WARNINGS})
    ow_test(test_physics_extensions test_physics_extensions)

    add_executable(test_water_interaction tests/test_water_interaction.cpp)
    target_link_libraries(test_water_interaction PRIVATE ow_engine ow_plugin_water)
    target_compile_options(test_water_interaction PRIVATE ${OW_WARNINGS})
    ow_test(test_water_interaction test_water_interaction)

    add_executable(test_character_swim tests/test_character_swim.cpp)
    target_link_libraries(test_character_swim PRIVATE ow_engine ow_plugin_water)
    target_compile_options(test_character_swim PRIVATE ${OW_WARNINGS})
    ow_test(test_character_swim test_character_swim)

    add_executable(test_render_styles tests/test_render_styles.cpp)
    target_link_libraries(test_render_styles PRIVATE
        ow_engine ow_plugin_render_pbr ow_plugin_render_npr)
    target_compile_options(test_render_styles PRIVATE ${OW_WARNINGS})
    ow_test(test_render_styles test_render_styles)

    add_executable(test_forest_world
        tests/test_forest_world.cpp
        examples/forest_demo/terrain.cpp
        examples/forest_demo/world_gen.cpp
    )
    target_link_libraries(test_forest_world PRIVATE ow_engine)
    target_include_directories(test_forest_world PRIVATE examples/forest_demo)
    target_compile_options(test_forest_world PRIVATE ${OW_WARNINGS})
    ow_test(test_forest_world test_forest_world)

    add_executable(test_mesh_batcher tests/test_mesh_batcher.cpp)
    target_link_libraries(test_mesh_batcher PRIVATE ow_engine)
    target_compile_options(test_mesh_batcher PRIVATE ${OW_WARNINGS})
    ow_test(test_mesh_batcher test_mesh_batcher)

    add_executable(test_mesh_lod tests/test_mesh_lod.cpp)
    target_link_libraries(test_mesh_lod PRIVATE ow_engine)
    target_compile_options(test_mesh_lod PRIVATE ${OW_WARNINGS})
    ow_test(test_mesh_lod test_mesh_lod)

    add_executable(test_shader_library tests/test_shader_library.cpp)
    target_link_libraries(test_shader_library PRIVATE ow_engine)
    target_compile_options(test_shader_library PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_shader_library PRIVATE
        OW_SHADER_DIR="${OW_SHADER_DIR}"
        OW_SHADER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
    )
    ow_test(test_shader_library test_shader_library)

    # LOD 工具冒烟：加载 OBJ → 减面 → 写 GLB/清单，退出码非 0 即失败
    add_test(NAME test_lodgen
             COMMAND $<TARGET_FILE:ow_lodgen>
                     ${CMAKE_CURRENT_SOURCE_DIR}/examples/assets/torus.obj
                     --out-dir ${CMAKE_CURRENT_BINARY_DIR}/lodgen_test
                     --levels 2 --ratio 0.5 --force)

    add_executable(test_mesh_loading tests/test_mesh_loading.cpp)
    target_link_libraries(test_mesh_loading PRIVATE ow_engine)
    target_compile_options(test_mesh_loading PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_mesh_loading PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/assets")
    ow_test(test_mesh_loading test_mesh_loading)

    # EXR 解码：运行时生成 [-1,1] 法线 EXR，验证 Rgba16Float 与 [0,1] 编码
    add_executable(test_exr_texture tests/test_exr_texture.cpp)
    target_link_libraries(test_exr_texture PRIVATE ow_engine)
    target_compile_options(test_exr_texture PRIVATE ${OW_WARNINGS})
    target_compile_definitions(test_exr_texture PRIVATE
        OW_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/assets")
    ow_test(test_exr_texture test_exr_texture)
endif()
