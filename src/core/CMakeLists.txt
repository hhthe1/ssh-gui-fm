# 纯 C++ 业务逻辑层（规格书 §3/§4）：严禁链接 Qt6::Widgets（本阶段完全不链接任何 Qt）。
# Phase 0：静态库 + 核心依赖运行期探针（deps_probe，验收项①/③）。
# Phase 1 T1.1：SessionThread 统一非阻塞事件循环骨架（ssh/session_thread）。
add_library(ssh_gui_fm_core STATIC
    deps_probe.cpp
    ssh/session_thread.cpp
    ssh/session_opener.cpp
    ssh/ssh_config.cpp
    ssh/remote_exec.cpp
    sftp/sftp_client.cpp
    sftp/transfer.cpp
    sftp/sftp_pipeline.cpp
    profile/profile_store.cpp)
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
    # T1.6：wincred.h（CredWriteW/CredReadW/CredDeleteW）→ advapi32
    target_link_libraries(ssh_gui_fm_core PRIVATE advapi32)

    # ---- wincred.h 变体探测（T1.6 实机发现）----
    # 本机 SDK 10.0.26100.0 的 wincred.h 为非标准变体（凭据结构体 CREDENTIALW、
    # UserName 在末尾；本机 advapi32 实测与该布局一致——探针 CredWriteW err=0，
    # 标准 CREDW 布局 err=87）。标准 SDK 提供 CREDW（UserName 第 4 字段）。
    # 探测顺序：标准 CREDW 可用 → 默认（profile_store.cpp 自声明标准 ABI，
    # 不依赖头文件差异）；否则系统头文件 CREDENTIALW 可用 → 定义
    # SSHFM_WINCRED_USE_SYSTEM_HEADER（profile_store.cpp 直接用系统头类型）。
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("
        #define WIN32_LEAN_AND_MEAN
        #include <windows.h>
        #include <wincred.h>
        CREDW probe = {};
        int main() { return 0; }
        " SSHFM_WINCRED_HAS_STANDARD_CREDW)
    if(NOT SSHFM_WINCRED_HAS_STANDARD_CREDW)
        check_cxx_source_compiles("
            #define WIN32_LEAN_AND_MEAN
            #include <windows.h>
            #include <wincred.h>
            CREDENTIALW probe = {};
            int main() { return 0; }
            " SSHFM_WINCRED_HAS_SYSTEM_CREDENTIALW)
        if(SSHFM_WINCRED_HAS_SYSTEM_CREDENTIALW)
            target_compile_definitions(ssh_gui_fm_core PRIVATE SSHFM_WINCRED_USE_SYSTEM_HEADER=1)
            message(STATUS "wincred: system-header variant (CREDENTIALW) detected")
        else()
            message(WARNING "wincred: neither CREDW nor CREDENTIALW detected; "
                "falling back to standard-ABI self-declaration")
        endif()
    endif()
endif()

# ---- 隔离护栏（Phase 0 验收项③，Phase 1 T1.1 前焊死）----
# core 目标一旦链接任何 Qt6 目标（尤其 Qt6::Widgets）立即配置失败。
get_target_property(_sshfm_core_link_libs ssh_gui_fm_core LINK_LIBRARIES)
if(_sshfm_core_link_libs MATCHES "Qt6")
    message(FATAL_ERROR
        "隔离护栏触发：ssh_gui_fm_core 严禁链接 Qt6 目标（规格书 §3/§4）。"
        " 当前 LINK_LIBRARIES: ${_sshfm_core_link_libs}")
endif()

# 头文件依赖守卫（§6.8；宏定义见根 CMakeLists.txt）：全部项目头文件作为本目标
# 全部源文件的显式依赖——仅头文件变化可靠触发重编（修复 unscanned 规则缺陷）。
sshfm_add_header_dep_guard(ssh_gui_fm_core)
