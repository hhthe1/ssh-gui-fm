# Qt 6 GUI 表现层（规格书 §3：仅运行在主线程）。
# Phase 1 T1.2：认证/主机密钥对话框 + QtAuthBridge（AuthDispatcher 的 Qt 侧编组）。
# Phase 1 T1.4：RemoteFsModel/RemoteFsProxyModel（远程文件列表模型，ui/models/）。
add_library(ssh_gui_fm_ui STATIC
    main_window.cpp
    main_window.hpp
    dialogs/auth_dialog.cpp
    dialogs/auth_dialog.hpp
    dialogs/hostkey_dialog.cpp
    dialogs/hostkey_dialog.hpp
    models/remote_fs_model.cpp
    models/remote_fs_model.hpp
    models/remote_fs_proxy_model.cpp
    models/remote_fs_proxy_model.hpp
    qt_auth_bridge.cpp
    qt_auth_bridge.hpp)
add_library(ssh_gui_fm::ui ALIAS ssh_gui_fm_ui)

target_include_directories(ssh_gui_fm_ui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(ssh_gui_fm_ui PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    ssh_gui_fm::core)
