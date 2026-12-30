#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>
#include <QTimer>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "core/app_info.hpp"
#include "core/deps_probe.hpp"
#include "core/profile/profile_store.hpp"
#include "ui/main_window.hpp"
#include "ui/theme.hpp"

namespace {

void initLogging() {
    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());

    const QString logDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    try {
        QDir().mkpath(logDir);
        QString logName = QStringLiteral("ssh-gui-fm.log");
#ifdef _WIN32
        // 多开时副实例使用独立日志文件，避免 Windows 下 rotating_file_sink 轮转锁冲突
        static HANDLE s_logMutex = CreateMutexW(nullptr, FALSE, L"Local\\ssh-gui-fm-primary-log");
        if (s_logMutex != nullptr && WaitForSingleObject(s_logMutex, 0) == WAIT_TIMEOUT) {
            logName = QStringLiteral("ssh-gui-fm-%1.log").arg(QCoreApplication::applicationPid());
        }
#endif
        sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            QDir(logDir).filePath(logName).toStdString(), 1024 * 1024, 3));
    } catch (const spdlog::spdlog_ex&) {
        // 日志目录不可用（如受限冒烟环境）时仅保留控制台输出
    }

    auto logger = std::make_shared<spdlog::logger>("ssh-gui-fm", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::debug);
    // T1.5 实机 Bug 修复配套：spdlog 默认仅在进程干净退出（shutdown）时落盘——
    // 错误日志必须即时持久化（崩溃/强杀后仍可诊断）。warn 及以上立即 flush；
    // info/debug 保持缓冲（性能）。
    logger->flush_on(spdlog::level::warn);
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
    // 不变量（实机 IFileSaveDialog E_ACCESSDENIED 修复轮，phase1 日志 §6.8）：
    // QApplication 必须是 main() 的**最先构造**——Qt 在其构造期间初始化主线程
    // COM/OLE 套间；在此之前发生的任何 COM 调用、libssh/asio 初始化或依赖探针
    // 都可能把主线程提前置入 MTA（COINIT_MULTITHREADED），导致壳层
    // IFileSaveDialog（依赖 OleInitialize/STA）在桌面等目录保存时返回
    // E_ACCESSDENIED。下载对话框另经 DontUseNativeDialog 改用 Qt 内置实现
    // （main_window.cpp），彻底避开壳层跨进程 COM 拦截。
    QApplication app(argc, argv);
    QApplication::setApplicationName(QString::fromLatin1(sshfm::core::kAppName));
    QApplication::setApplicationVersion(QString::fromLatin1(sshfm::core::kAppVersion));
    QApplication::setOrganizationDomain("ssh-gui-fm.local");
    // 在创建 MainWindow 之前加载界面语言，确保全部菜单/标签/工具栏/对话框一致生效
    sshfm::ui::UiLanguage bootLang = sshfm::ui::UiLanguage::ZhCn;
    bool bootLangOk = true;
    {
        const QString dbPath = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                   .filePath(QStringLiteral("profiles.db"));
        sshfm::core::profile::ProfileStore bootStore(dbPath.toStdString());
        bootLang = sshfm::ui::loadUiLanguage(&bootStore);
        bootLangOk = sshfm::ui::applyAppLanguage(app, bootLang);
    }
    sshfm::ui::applyAppTheme(app);

    initLogging();
    spdlog::info("{} {} 启动 (starting)", sshfm::core::kAppDisplayName, sshfm::core::kAppVersion);
    spdlog::info("[i18n] language={} loaded={}",
                 sshfm::ui::uiLanguageKey(bootLang).toStdString(), bootLangOk);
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
