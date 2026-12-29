# 纯 C++ 业务逻辑层（规格书 §3：严禁依赖 Qt Widgets，仅可依赖 QtCore 或纯 STL）。
# Phase 0 为 header-only 接口库；后续阶段按 security/ ssh/ fs/ storage/ 子目录扩展。
add_library(ssh_gui_fm_core INTERFACE)
add_library(ssh_gui_fm::core ALIAS ssh_gui_fm_core)

target_include_directories(ssh_gui_fm_core INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_compile_features(ssh_gui_fm_core INTERFACE cxx_std_20)
