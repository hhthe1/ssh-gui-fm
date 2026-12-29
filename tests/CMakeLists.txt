# 单元测试（零 Qt；core 层逻辑经 IEventLoopBackend 接缝在 Fake 上验证）。
# 框架：tests/harness/test_harness.hpp（极简单文件框架，不引入 vcpkg 测试依赖，
# 避免 CI 二进制缓存因 vcpkg.json 变更整体失效）。
add_executable(sshfm-core-tests
    core/test_session_thread.cpp
    core/test_session_opener.cpp
    core/test_sftp_client.cpp)

# core 目标 PUBLIC 导出 src/ 头文件路径；libssh 为 core 的 PRIVATE 依赖，
# 测试自身包含 <libssh/libssh.h>，需显式解析并链接。
find_package(libssh CONFIG REQUIRED)

target_include_directories(sshfm-core-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}          # harness/test_harness.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/..)      # 与 core 一致：src/ 为根（core/ssh/...）

target_link_libraries(sshfm-core-tests PRIVATE
    ssh_gui_fm::core
    ssh)

target_compile_features(sshfm-core-tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(sshfm-core-tests PRIVATE /utf-8)
endif()

add_test(NAME core-session-thread COMMAND sshfm-core-tests)

# ---- Qt 模型测试（Phase 1 T1.4；经 ssh_gui_fm::ui 传递 Qt6::Core 与 core，
#      不污染纯 C++ 的 sshfm-core-tests；模型无 QWidget/QApplication 依赖）----
if(TARGET Qt6::Core)
    add_executable(sshfm-qt-model-tests
        qt/test_remote_fs_model.cpp)
    target_include_directories(sshfm-qt-model-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}          # harness/test_harness.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/..)      # src/ 为根（ui/models/...、core/...）
    target_link_libraries(sshfm-qt-model-tests PRIVATE
        ssh_gui_fm::ui)  # PUBLIC 传递 Qt6::Core/Gui/Widgets + core + moc 产物
    target_compile_features(sshfm-qt-model-tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(sshfm-qt-model-tests PRIVATE /utf-8)
    endif()
    add_test(NAME qt-remote-fs-model COMMAND sshfm-qt-model-tests)
    # 测试运行期需要 Qt DLL 在 PATH（主程序冒烟由 build.ps1 注入；ctest/手动运行
    # 经测试属性 ENVIRONMENT 自包含）。vcpkg 侧 DLL（ssh.dll 等）由 applocal-deps
    # 自动复制到 exe 同目录。
    if(WIN32 AND TARGET Qt6::Core)
        get_target_property(_qt6_core_loc Qt6::Core IMPORTED_LOCATION)
        if(_qt6_core_loc)
            get_filename_component(_qt_bin_dir "${_qt6_core_loc}" DIRECTORY)
            set_tests_properties(qt-remote-fs-model PROPERTIES
                ENVIRONMENT "PATH=${_qt_bin_dir};$ENV{PATH}")
        endif()
    endif()
endif()

# ---- 集成测试（真实 sshd 全链路；默认关闭，非 CTest 门禁）----
# 运行方式见 tests/integration/test_sshd_connect.cpp 头注释（环境变量驱动，
# 缺省环境时 SKIP + exit 0）。开启：cmake -DSSHFM_IT_TESTS=ON ...
option(SSHFM_IT_TESTS "Build the real-sshd integration test (manual run, not a default CTest gate)" OFF)
if(SSHFM_IT_TESTS)
    add_executable(sshfm-it-connect
        integration/test_sshd_connect.cpp)
    target_include_directories(sshfm-it-connect PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_link_libraries(sshfm-it-connect PRIVATE
        ssh_gui_fm::core
        ssh)
    target_compile_features(sshfm-it-connect PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(sshfm-it-connect PRIVATE /utf-8)
        # 集成测试读取环境变量用 std::getenv（MSVC 提示 C4996）；测试进程可接受
        target_compile_definitions(sshfm-it-connect PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    # 挂入 CTest 但默认环境缺失时自跳过（exit 0），不阻塞常规门禁
    add_test(NAME it-sshd-connect COMMAND sshfm-it-connect)

    # T1.3：SFTP 基础操作活体测试（同一环境门控；软链接不支持时自 SKIP）
    add_executable(sshfm-it-sftp
        integration/test_sftp_operations.cpp)
    target_include_directories(sshfm-it-sftp PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_link_libraries(sshfm-it-sftp PRIVATE
        ssh_gui_fm::core
        ssh)
    target_compile_features(sshfm-it-sftp PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(sshfm-it-sftp PRIVATE /utf-8)
        target_compile_definitions(sshfm-it-sftp PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME it-sftp-operations COMMAND sshfm-it-sftp)
endif()
