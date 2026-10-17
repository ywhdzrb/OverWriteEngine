# OverWriteEngine 顶层构建脚本。
# 职责：定义引擎库目标、C++ 标准与警告策略。
# 约定：依赖采取"用到才接"——第一个真正引用某库的模块出现时，才接入对应依赖。

cmake_minimum_required(VERSION 3.28)

project(OverWriteEngine
    VERSION 0.1.0
    DESCRIPTION "自研游戏引擎"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 不使用 C++ 模块：关闭模块扫描（同时规避 ninja 1.13.2 的 dyndep 断言崩溃）
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# 图形栈依赖：Vulkan loader、SDL3（窗口/输入）、GLM（数学）
find_package(Vulkan REQUIRED)
find_package(SDL3 REQUIRED CONFIG)
find_package(glm REQUIRED)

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
add_subdirectory(third_party/JoltPhysics/Build)
# Jolt 是纯计算库：Debug 构建下也开优化（保留调用方调试符号）
target_compile_options(Jolt PRIVATE -O2)

# 统一警告策略（面向 clang/gcc；移植 MSVC 时另做分支）
set(OW_WARNINGS -Wall -Wextra -Wpedantic)

# 无显式指定时默认 RelWithDebInfo：开发期兼顾优化与可调试
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "构建类型" FORCE)
endif()

# 导出 compile_commands.json 供 clangd 等语言工具使用
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 引擎核心库（当前仅版本信息，子系统随开发逐级并入）
add_library(ow_engine STATIC
    src/ow_engine.cpp
    src/log.cpp
    src/life.cpp
    src/input.cpp
    src/plugin/registry.cpp
    src/scene/scene.cpp
    src/rhi/vulkan/vulkan_context.cpp
    src/rhi/vulkan/vulkan_swapchain.cpp
    src/rhi/vulkan/vulkan_device.cpp
    src/gfx/platform.cpp
    src/gfx/window.cpp
    src/gfx/mesh.cpp
    src/gfx/renderer.cpp
    src/gfx/camera.cpp
)
target_include_directories(ow_engine PUBLIC include)
target_compile_options(ow_engine PRIVATE ${OW_WARNINGS})

# 版本宏以 project() VERSION 为唯一真相源，编译期注入（头文件不手写版本号）
target_compile_definitions(ow_engine PUBLIC
    OW_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    OW_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    OW_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    # 数学约定：Vulkan 深度范围 0..1（全工程单一真相源）
    GLM_FORCE_DEPTH_ZERO_TO_ONE
)

target_link_libraries(ow_engine PUBLIC
    Vulkan::Vulkan
    SDL3::SDL3
    glm::glm
)

# 着色器：构建期编译 GLSL → SPIR-V，输出到 build/shaders（运行时按路径加载）
find_program(GLSLC_EXECUTABLE glslc REQUIRED)
set(OW_SHADER_DIR ${CMAKE_BINARY_DIR}/shaders)
set(OW_SHADER_OUTPUTS)
foreach(shader_file shaders/object.vert shaders/object.frag)
    get_filename_component(shader_name ${shader_file} NAME)
    set(spirv_file ${OW_SHADER_DIR}/${shader_name}.spv)
    add_custom_command(
        OUTPUT ${spirv_file}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${OW_SHADER_DIR}
        COMMAND ${GLSLC_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/${shader_file} -o ${spirv_file}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${shader_file}
        COMMENT "编译着色器 ${shader_name}"
        VERBATIM
    )
    list(APPEND OW_SHADER_OUTPUTS ${spirv_file})
endforeach()
add_custom_target(ow_shaders DEPENDS ${OW_SHADER_OUTPUTS})

# 内置插件：物理模拟（重力 + 地面碰撞）与自动旋转（组件注册随插件生效）
add_library(ow_plugin_physics OBJECT plugins/physics/physics_plugin.cpp)
target_link_libraries(ow_plugin_physics PUBLIC ow_engine Jolt)
target_include_directories(ow_plugin_physics PUBLIC plugins/physics)
target_compile_options(ow_plugin_physics PRIVATE ${OW_WARNINGS})

add_library(ow_plugin_spin OBJECT plugins/spin/spin_plugin.cpp)
target_link_libraries(ow_plugin_spin PUBLIC ow_engine)
target_include_directories(ow_plugin_spin PUBLIC plugins/spin)
target_compile_options(ow_plugin_spin PRIVATE ${OW_WARNINGS})

# 内置插件：水体模拟（动态波浪水面）
add_library(ow_plugin_water OBJECT plugins/water/water_plugin.cpp)
target_link_libraries(ow_plugin_water PUBLIC ow_engine)
target_include_directories(ow_plugin_water PUBLIC plugins/water)
# SPH 是数值热点：Debug 构建下也开优化，避免示例帧率过低
target_compile_options(ow_plugin_water PRIVATE ${OW_WARNINGS} -O2)

# 最小示例：跑通"初始化 → 窗口 → 摄像机 → 主循环 → 渲染"的最短路径
add_executable(ow_sandbox examples/sandbox/main.cpp)
target_link_libraries(ow_sandbox PRIVATE ow_engine)
target_compile_options(ow_sandbox PRIVATE ${OW_WARNINGS})
add_dependencies(ow_sandbox ow_shaders)
target_compile_definitions(ow_sandbox PRIVATE OW_SHADER_DIR="${OW_SHADER_DIR}")

# 第一人称示例：棋盘场景 + 鼠标视角 + WASD 移动 + 物理/旋转/水体插件
add_executable(ow_first_person examples/first_person/main.cpp)
target_link_libraries(ow_first_person PRIVATE ow_engine ow_plugin_physics ow_plugin_spin
    ow_plugin_water)
target_compile_options(ow_first_person PRIVATE ${OW_WARNINGS})
add_dependencies(ow_first_person ow_shaders)
target_compile_definitions(ow_first_person PRIVATE OW_SHADER_DIR="${OW_SHADER_DIR}")

# 示例插件：OBJECT 库（STATIC 归档会丢弃未被引用 TU 的静态初始化器，注册会丢失）
add_library(ow_plugin_hello OBJECT examples/plugins/hello_plugin/hello_plugin.cpp)
target_link_libraries(ow_plugin_hello PUBLIC ow_engine)
target_compile_options(ow_plugin_hello PRIVATE ${OW_WARNINGS})

# 单元测试：include(CTest) 提供 BUILD_TESTING 开关（默认开启）
include(CTest)
if(BUILD_TESTING)
    add_executable(test_log tests/test_log.cpp)
    target_link_libraries(test_log PRIVATE ow_engine)
    target_compile_options(test_log PRIVATE ${OW_WARNINGS})
    add_test(NAME test_log COMMAND test_log)

    add_executable(test_life tests/test_life.cpp)
    target_link_libraries(test_life PRIVATE ow_engine)
    target_compile_options(test_life PRIVATE ${OW_WARNINGS})
    add_test(NAME test_life COMMAND test_life)

    add_executable(test_input tests/test_input.cpp)
    target_link_libraries(test_input PRIVATE ow_engine)
    target_compile_options(test_input PRIVATE ${OW_WARNINGS})
    add_test(NAME test_input COMMAND test_input)

    # 插件系统：注册表逻辑 + 生命周期 + 双 TU 重名 fixture + hello 插件链入（链接即安装）
    add_executable(test_plugin
        tests/test_plugin.cpp
        tests/test_plugin_dup_a.cpp
        tests/test_plugin_dup_b.cpp
    )
    target_link_libraries(test_plugin PRIVATE ow_engine ow_plugin_hello)
    target_compile_options(test_plugin PRIVATE ${OW_WARNINGS})
    add_test(NAME test_plugin COMMAND test_plugin)

    add_executable(test_scene tests/test_scene.cpp)
    target_link_libraries(test_scene PRIVATE ow_engine)
    target_compile_options(test_scene PRIVATE ${OW_WARNINGS})
    add_test(NAME test_scene COMMAND test_scene)

    add_executable(test_physics_plugin tests/test_physics_plugin.cpp)
    target_link_libraries(test_physics_plugin PRIVATE ow_engine ow_plugin_physics)
    target_compile_options(test_physics_plugin PRIVATE ${OW_WARNINGS})
    add_test(NAME test_physics_plugin COMMAND test_physics_plugin)

    add_executable(test_water_plugin tests/test_water_plugin.cpp)
    target_link_libraries(test_water_plugin PRIVATE ow_engine ow_plugin_water)
    target_compile_options(test_water_plugin PRIVATE ${OW_WARNINGS})
    add_test(NAME test_water_plugin COMMAND test_water_plugin)
endif()
