# Qt 6 GUI 表现层（规格书 §3：仅运行在主线程）。
# Phase 1 T1.2：认证/主机密钥对话框 + QtAuthBridge（AuthDispatcher 的 Qt 侧编组）。
# Phase 1 T1.4：RemoteFsModel/RemoteFsProxyModel（远程文件列表模型，ui/models/）。
# Phase 1 T1.5：SessionController（连接/生命周期编排）+ 连接/chmod 对话框 + 主窗口。
add_library(ssh_gui_fm_ui STATIC
    main_window.cpp
    main_window.hpp
    dialogs/auth_dialog.cpp
    dialogs/auth_dialog.hpp
    dialogs/hostkey_dialog.cpp
    dialogs/hostkey_dialog.hpp
    dialogs/chmod_dialog.cpp
    dialogs/chmod_dialog.hpp
    dialogs/connect_dialog.cpp
    dialogs/connect_dialog.hpp
    dialogs/settings_dialog.cpp
    dialogs/settings_dialog.hpp
    dialogs/tunnel_dialog.cpp
    dialogs/tunnel_dialog.hpp
    dialogs/backup_dialog.cpp
    dialogs/backup_dialog.hpp
    config_backup.cpp
    config_backup.hpp
    models/remote_fs_model.cpp
    models/remote_fs_model.hpp
    models/remote_fs_proxy_model.cpp
    models/remote_fs_proxy_model.hpp
    qt_auth_bridge.cpp
    qt_auth_bridge.hpp
    session_controller.cpp
    session_controller.hpp
    local_file_panel.cpp
    local_file_panel.hpp
    icon_theme.cpp
    icon_theme.hpp
    theme.cpp
    theme.hpp
    syntax_highlighter.cpp
    syntax_highlighter.hpp
    code_editor.cpp
    code_editor.hpp
    preview_editor_panel.cpp
    preview_editor_panel.hpp
    site_sidebar.cpp
    site_sidebar.hpp
    scp_transfer.cpp
    scp_transfer.hpp
    auto_updater.cpp
    auto_updater.hpp
    tunnel_manager.cpp
    tunnel_manager.hpp
    terminal_launcher.cpp
    terminal_launcher.hpp
    transfer_queue_panel.cpp
    transfer_queue_panel.hpp
    i18n/sshfm_i18n.qrc)
add_library(ssh_gui_fm::ui ALIAS ssh_gui_fm_ui)

target_include_directories(ssh_gui_fm_ui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(ssh_gui_fm_ui PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Svg
    Qt6::Network
    ssh_gui_fm::core)

# T1.5 实机 Bug 修复：MainWindow 错误双通道（spdlog::error + 弹窗）需要 spdlog。
# 静态库 PRIVATE 依赖会进入最终链接行（消费方 exe 已显式链接 spdlog，测试目标
# 经 CMake 自动补链）。
target_link_libraries(ssh_gui_fm_ui PRIVATE spdlog::spdlog)
if(WIN32)
    target_link_libraries(ssh_gui_fm_ui PRIVATE bcrypt)
endif()

# 头文件依赖守卫（§6.8；宏定义见根 CMakeLists.txt）。
sshfm_add_header_dep_guard(ssh_gui_fm_ui)
