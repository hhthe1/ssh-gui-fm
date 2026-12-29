# 纯 C++ 业务逻辑层（规格书 §3/§4）：严禁链接 Qt6::Widgets（本阶段完全不链接任何 Qt）。
# Phase 0：静态库 + 核心依赖运行期探针（deps_probe，验收项①/③）。
# Phase 1 T1.1：SessionThread 统一非阻塞事件循环骨架（ssh/session_thread）。
add_library(ssh_gui_fm_core STATIC
    deps_probe.cpp
    ssh/session_thread.cpp
    ssh/session_opener.cpp
    sftp/sftp_client.cpp)
add_library(ssh_gui_fm::core ALIAS ssh_gui_fm_core)

target_include_directories(ssh_gui_fm_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_compile_features(ssh_gui_fm_core INTERFACE cxx_std_20)

# ---- 核心依赖（全部非 Qt）----
find_package(libssh CONFIG REQUIRED)
find_package(boost_asio CONFIG REQUIRED)
find_package(SQLiteCpp CONFIG REQUIRED)

# libssh 为 PUBLIC：core 的公开头文件（session_thread/session_opener/ssh_handles）
# 在接口中暴露 libssh 类型，消费方（ui/tests）需要其头文件与链接。
# Boost::asio / SQLiteCpp 未出现在公开头文件 → 保持 PRIVATE。
target_link_libraries(ssh_gui_fm_core PUBLIC
    ssh)  # libssh 的 vcpkg CMake target（见端口 usage 提示）

target_link_libraries(ssh_gui_fm_core PRIVATE
    Boost::asio
    SQLiteCpp)

if(WIN32)
    # Boost.Asio 在 Windows 上运行期需要 Winsock
    target_link_libraries(ssh_gui_fm_core PRIVATE ws2_32)
endif()

# ---- 隔离护栏（Phase 0 验收项③，Phase 1 T1.1 前焊死）----
# core 目标一旦链接任何 Qt6 目标（尤其 Qt6::Widgets）立即配置失败。
get_target_property(_sshfm_core_link_libs ssh_gui_fm_core LINK_LIBRARIES)
if(_sshfm_core_link_libs MATCHES "Qt6")
    message(FATAL_ERROR
        "隔离护栏触发：ssh_gui_fm_core 严禁链接 Qt6 目标（规格书 §3/§4）。"
        " 当前 LINK_LIBRARIES: ${_sshfm_core_link_libs}")
endif()
