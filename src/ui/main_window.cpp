#include "ui/main_window.hpp"

#include <QLabel>
#include <QMenuBar>
#include <QStatusBar>

#include "core/app_info.hpp"

namespace sshfm::ui {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) { setupUi(); }

void MainWindow::setupUi() {
    setWindowTitle(tr("%1 %2 — Phase 0 骨架 (skeleton)")
                       .arg(QString::fromLatin1(core::kAppDisplayName),
                            QString::fromLatin1(core::kAppVersion)));
    resize(1024, 640);

    auto* placeholder = new QLabel(
        tr("工程骨架已就绪。\n构建链：CMake + Ninja + MSVC + vcpkg + Qt 6\n下一步：Phase 1（SessionThread / SFTP / 文件视图）"),
        this);
    placeholder->setAlignment(Qt::AlignCenter);
    setCentralWidget(placeholder);

    if (auto* fileMenu = menuBar()->addMenu(tr("文件(&F)"))) {
        fileMenu->addAction(tr("退出"), [this] { close(); });
    }

    statusBar()->showMessage(tr("就绪"));
}

} // namespace sshfm::ui
