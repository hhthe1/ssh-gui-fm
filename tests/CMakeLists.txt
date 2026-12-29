# 单元测试（零 Qt；core 层逻辑经 IEventLoopBackend 接缝在 Fake 上验证）。
# 框架：tests/harness/test_harness.hpp（极简单文件框架，不引入 vcpkg 测试依赖，
# 避免 CI 二进制缓存因 vcpkg.json 变更整体失效）。
add_executable(sshfm-core-tests
    core/test_session_thread.cpp)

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