cmake_minimum_required(VERSION 3.28)
project(ow_blank LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OverWriteEngine 0.1 CONFIG REQUIRED)

add_executable(blank src/main.cpp)
target_link_libraries(blank PRIVATE OverWriteEngine::engine)
