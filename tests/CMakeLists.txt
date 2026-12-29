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
