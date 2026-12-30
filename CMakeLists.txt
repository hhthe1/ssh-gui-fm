cmake_minimum_required(VERSION 3.22)

project(ssh-gui-fm
    VERSION 0.3.0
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
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Svg Network)
find_package(spdlog CONFIG REQUIRED)

# ---- 头文件依赖守卫（phase1 日志 §6.8；构建工程事故第五例根因修复）----
# 本工具链（CMake 4.5.2 + Ninja + MSVC）对所有编译目标实证产出 "unscanned" 规则：
# 无 /showIncludes、无 depfile（build.ninja 0 处扫描）→ 仅头文件变化永不触发消费方
# 重编 → 陈旧 obj 栈布局失配事故五例（§3.4/§5.3-7/§6.3-5/§6.7/§6.8）。CMake 原生
# OBJECT_DEPENDS 与生成器无关：全部项目头文件（src/ + tests/）作为目标全部源文件
# 的显式依赖——任一头文件变化 → 目标全量重编（以构建时间换绝对正确性）。AUTOMOC
# 的 mocs 自带 timestamp/depfile 边（实证可靠），无需守卫。
# 注意：源文件属性按**设置目录**作用域——宏须在目标定义目录内调用（宏在调用点
# 内联展开 → 调用方目录作用域）。根作用域设置仅对根目录源文件生效（实证）。
file(GLOB_RECURSE SSHFM_ALL_PROJECT_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/*.hpp"
    "${CMAKE_SOURCE_DIR}/tests/*.hpp")
macro(sshfm_add_header_dep_guard tgt)
    if(TARGET ${tgt})
        get_target_property(_sshfm_guard_srcs ${tgt} SOURCES)
        foreach(_sshfm_guard_src IN LISTS _sshfm_guard_srcs)
            set_source_files_properties(${_sshfm_guard_src} PROPERTIES
                OBJECT_DEPENDS "${SSHFM_ALL_PROJECT_HEADERS}")
        endforeach()
    endif()
endmacro()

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

# 零依赖轻量 SSH_ASKPASS 控制台辅助程序（供外部终端多级跳板自动填密）
add_executable(sshfm-askpass
    src/askpass/main.cpp)
set_target_properties(sshfm-askpass PROPERTIES
    AUTOMOC OFF
    AUTOUIC OFF
    AUTORCC OFF)

# 头文件依赖守卫调用（ssh-gui-fm 的源在根目录；其余目标在各自定义目录调用——
# 源文件属性按设置目录作用域，见文件头宏定义处说明）。
sshfm_add_header_dep_guard(ssh-gui-fm)
