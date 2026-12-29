# Qt 6 GUI 表现层（规格书 §3：仅运行在主线程）。
add_library(ssh_gui_fm_ui STATIC
    main_window.cpp
    main_window.hpp)
add_library(ssh_gui_fm::ui ALIAS ssh_gui_fm_ui)

target_include_directories(ssh_gui_fm_ui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(ssh_gui_fm_ui PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    ssh_gui_fm::core)
