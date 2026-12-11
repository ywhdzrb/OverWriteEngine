cmake_minimum_required(VERSION 3.28)
project(ow_2d LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OverWriteEngine 0.1 CONFIG REQUIRED)

add_executable(game_2d src/main.cpp)
set_target_properties(game_2d PROPERTIES OUTPUT_NAME 2d)
target_link_libraries(game_2d PRIVATE OverWriteEngine::engine)
