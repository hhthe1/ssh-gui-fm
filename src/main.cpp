#include <QApplication>
#include <QDir>
#include <QStandardPaths>
#include <QTimer>

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "core/app_info.hpp"
#include "core/deps_probe.hpp"
#include "ui/main_window.hpp"

namespace {

void initLogging() {
    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());

    const QString logDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    try {
        QDir().mkpath(logDir);
        sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            QDir(logDir).filePath("ssh-gui-fm.log").toStdString(), 1024 * 1024, 3));
    } catch (const spdlog::spdlog_ex&) {
        // 日志目录不可用（如受限冒烟环境）时仅保留控制台输出
    }

    auto logger = std::make_shared<spdlog::logger>("ssh-gui-fm", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::debug);
    spdlog::register_logger(logger);
    spdlog::set_default_logger(logger);
}

// Phase 0 验收项①：核心依赖运行期自检输出（libssh / Boost.Asio / SQLite）
void logDepsProbe() {
    const std::string report = sshfm::core::depsProbeReport();
    std::istringstream iss(report);
    for (std::string line; std::getline(iss, line);) {
        if (!line.empty()) {
            spdlog::info("[deps] {}", line);
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QString::fromLatin1(sshfm::core::kAppName));
    QApplication::setApplicationVersion(QString::fromLatin1(sshfm::core::kAppVersion));
    QApplication::setOrganizationDomain("ssh-gui-fm.local");

    initLogging();
    spdlog::info("{} {} 启动 (starting)", sshfm::core::kAppDisplayName, sshfm::core::kAppVersion);
    logDepsProbe();

    sshfm::ui::MainWindow window;
    window.show();

    // CI / 冒烟模式：设置 SSH_GUI_FM_SMOKE=1 时 600ms 后自动退出（配合 QT_QPA_PLATFORM=offscreen）
    if (qEnvironmentVariableIsSet("SSH_GUI_FM_SMOKE")) {
        QTimer::singleShot(600, &app, [&app] { app.quit(); });
    }

    const int rc = app.exec();
    spdlog::info("退出 (exiting), code={}", rc);
    spdlog::shutdown();
    return rc;
}
