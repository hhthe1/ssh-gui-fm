cmake_minimum_required(VERSION 3.22)

project(ssh-gui-fm
    VERSION 0.1.0
    DESCRIPTION "Native cross-platform SSH remote file manager (WinSCP alternative)"
    LANGUAGES CXX)

# ---- 全局编译选项 ----
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    add_compile_options(/W4 /utf-8 /Zc:__cplusplus)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra)
endif()

# ---- 依赖 ----
# Qt6：官方/aqtinstall 预编译二进制（经 CMAKE_PREFIX_PATH 注入，不走 vcpkg）
# 非 Qt 依赖：vcpkg manifest 模式（见 vcpkg.json）
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)
find_package(spdlog CONFIG REQUIRED)

# ---- 源码分层（规格书 §3）----
add_subdirectory(src/core)
add_subdirectory(src/ui)

# ---- 单元测试（Phase 1 T1.1 起：core 层纯 C++ 测试，CTest 集成；-DBUILD_TESTING=OFF 可关）----
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

add_executable(ssh-gui-fm
    src/main.cpp)
target_link_libraries(ssh-gui-fm PRIVATE
    ssh_gui_fm::ui
    ssh_gui_fm::core
    spdlog::spdlog)

if(WIN32)
    set_target_properties(ssh-gui-fm PROPERTIES WIN32_EXECUTABLE ON)
endif()
