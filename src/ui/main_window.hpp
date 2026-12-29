#pragma once

#include <QMainWindow>

namespace sshfm::ui {

/// Phase 0 骨架主窗口：仅验证 Qt6 + CMake + vcpkg + MSVC 构建链可用性。
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);

private:
    void setupUi();
};

} // namespace sshfm::ui
