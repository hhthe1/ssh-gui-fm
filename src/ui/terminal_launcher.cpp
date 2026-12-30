#include "ui/terminal_launcher.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include "core/profile/profile_store.hpp"

namespace sshfm::ui {

namespace {

constexpr const char* kKeyPreset = "terminal_preset";
constexpr const char* kKeyExec = "terminal_exec_path";
constexpr const char* kKeyArgs = "terminal_args_template";

QString quotePowerShellLiteral(const QString& value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString quotePowerShellArg(const QString& arg) {
    if (arg.isEmpty()) {
        return QStringLiteral("''");
    }
    bool needQuote = false;
    for (QChar ch : arg) {
        if (ch.isSpace() || ch == QLatin1Char('\'') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('$') || ch == QLatin1Char(';') || ch == QLatin1Char('&') ||
            ch == QLatin1Char('(') || ch == QLatin1Char(')') || ch == QLatin1Char('`')) {
            needQuote = true;
            break;
        }
    }
    if (!needQuote) {
        return arg;
    }
    QString escaped = arg;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString quoteCmdArg(const QString& arg) {
    if (arg.isEmpty()) {
        return QStringLiteral("\"\"");
    }
    bool needQuote = false;
    for (QChar ch : arg) {
        if (ch.isSpace() || ch == QLatin1Char('"') || ch == QLatin1Char('&') ||
            ch == QLatin1Char('^') || ch == QLatin1Char('(') || ch == QLatin1Char(')')) {
            needQuote = true;
            break;
        }
    }
    if (!needQuote) {
        return arg;
    }
    QString escaped = arg;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quotePosixSingle(const QString& arg) {
    QString escaped = arg;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString buildRemoteCdCommand(const QString& remoteDir) {
    return QStringLiteral("cd -- %1; exec ${SHELL:-/bin/sh} -l")
        .arg(quotePosixSingle(remoteDir));
}

QString expandLeadingTilde(const QString& path) {
    if (path.startsWith(QStringLiteral("~/")) || path.startsWith(QStringLiteral("~\\"))) {
        const QString home = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
        if (!home.isEmpty()) {
            return QDir::toNativeSeparators(home + path.mid(1));
        }
    }
    return QDir::toNativeSeparators(path);
}

QString escapeDoubleQuotedValue(const QString& text) {
    QString out = text;
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return out;
}

QString encodePowerShellCommandBase64(const QString& script) {
    const auto* raw = reinterpret_cast<const char*>(script.utf16());
    const qsizetype byteLen = script.size() * static_cast<qsizetype>(sizeof(char16_t));
    return QString::fromLatin1(QByteArray(raw, byteLen).toBase64());
}

QString findPowerShellExecutable() {
    const QString p = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"));
    if (!p.isEmpty()) {
        return QDir::toNativeSeparators(p);
    }
    return QStringLiteral("C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
}

QString findCmdExecutable() {
    const QString p = QStandardPaths::findExecutable(QStringLiteral("cmd.exe"));
    if (!p.isEmpty()) {
        return QDir::toNativeSeparators(p);
    }
    return QStringLiteral("C:\\Windows\\System32\\cmd.exe");
}

QString findTabbyExecutable() {
    QString p = QStandardPaths::findExecutable(QStringLiteral("tabby.exe"));
    if (!p.isEmpty()) {
        return QDir::toNativeSeparators(p);
    }
    p = QStandardPaths::findExecutable(QStringLiteral("Tabby.exe"));
    if (!p.isEmpty()) {
        return QDir::toNativeSeparators(p);
    }
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    const QStringList candidates = {
        localApp + QStringLiteral("\\Programs\\Tabby\\Tabby.exe"),
        QStringLiteral("C:\\Program Files\\Tabby\\Tabby.exe"),
        QStringLiteral("C:\\Program Files (x86)\\Tabby\\Tabby.exe"),
    };
    for (const QString& c : candidates) {
        if (QFileInfo::exists(c)) {
            return QDir::toNativeSeparators(c);
        }
    }
    return {};
}

QString ensureAskpassHelperScript() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) {
        dir = QDir::tempPath();
    }
    QDir().mkpath(dir);
    const QString path = QDir::toNativeSeparators(QDir(dir).filePath(QStringLiteral("sshfm-askpass.cmd")));
    // 无密码辅助脚本：仅按 OpenSSH 传入的 prompt（经 %~1 -> SSHFM_PROMPT 避免单引号转义）
    // 从内存环境变量 SSHFM_ASKPASS_MAP（多跳 JSON 表）或 SSHFM_ASKPASS_PW 中选择对应密码。
    const QString psLookup = QStringLiteral(
        "$p=$env:SSHFM_PROMPT; "
        "if(-not $p -or $p -notmatch 'password'){exit 1}; "
        "if($env:SSHFM_ASKPASS_MAP){"
        "$m=$env:SSHFM_ASKPASS_MAP|ConvertFrom-Json; "
        "$pl=$p.ToLowerInvariant(); "
        "$best=$null; "
        "foreach($pr in $m.PSObject.Properties){"
        "$k=$pr.Name.ToLowerInvariant(); "
        "$idx=$pl.IndexOf($k); "
        "if($idx -ge 0){"
        "$after=$idx+$k.Length; "
        "$okL=($idx -eq 0 -or $pl[$idx-1] -notmatch '[a-z0-9._-]'); "
        "$okR=($after -ge $pl.Length -or $pl[$after] -notmatch '[a-z0-9._-]'); "
        "if($okL -and $okR -and ($null -eq $best -or $k.Length -gt $best.Name.Length)){$best=$pr}}}; "
        "if($null -ne $best){[Console]::Out.Write($best.Value); exit 0}}; "
        "if($env:SSHFM_ASKPASS_PW){[Console]::Out.Write($env:SSHFM_ASKPASS_PW); exit 0}; "
        "exit 1");
    const QByteArray content =
        QStringLiteral("@echo off\r\nset \"SSHFM_PROMPT=%~1\"\r\n\"%1\" -NoProfile -Command \"%2\"\r\n")
            .arg(findPowerShellExecutable(), psLookup)
            .toUtf8();
    QFile existing(path);
    if (existing.open(QIODevice::ReadOnly) && existing.readAll() == content) {
        return path;
    }
    existing.close();
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(content);
        f.close();
        return path;
    }
    return {};
}

} // namespace

QString resolveAskpassExecutable() {
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        const QString exe =
            QDir::toNativeSeparators(QDir(appDir).filePath(QStringLiteral("sshfm-askpass.exe")));
        if (QFileInfo::exists(exe)) {
            return exe;
        }
    }
    return ensureAskpassHelperScript();
}

QString encodeUtf8Base64(const std::string& text) {
    return QString::fromLatin1(
        QByteArray(text.data(), static_cast<qsizetype>(text.size())).toBase64());
}

namespace {

QString buildSshPowerShellScript(const ConnectParams& params, const QString& remoteDir) {
    QString sshExe = QStandardPaths::findExecutable(QStringLiteral("ssh.exe"));
    if (sshExe.isEmpty()) {
        sshExe = QStringLiteral("ssh.exe");
    } else {
        sshExe = QDir::toNativeSeparators(sshExe);
    }

    QStringList parts;
    parts << QStringLiteral("&") << quotePowerShellArg(sshExe);
    if (!remoteDir.isEmpty()) {
        parts << QStringLiteral("-t");
    }
    if (!params.sshAlias.empty()) {
        parts << quotePowerShellArg(QString::fromStdString(params.sshAlias));
    } else {
        if (params.port > 0 && params.port != 22) {
            parts << QStringLiteral("-p") << QString::number(params.port);
        }
        if (!params.proxyJump.empty()) {
            parts << QStringLiteral("-J")
                  << quotePowerShellArg(QString::fromStdString(params.proxyJump));
        }
        if (!params.hostKeyAlias.empty()) {
            parts << QStringLiteral("-o")
                  << quotePowerShellArg(
                         QStringLiteral("HostKeyAlias=%1")
                             .arg(QString::fromStdString(params.hostKeyAlias)));
        }
        if (!params.privateKeyPath.empty()) {
            const QString keyPath =
                expandLeadingTilde(QString::fromStdString(params.privateKeyPath));
            parts << QStringLiteral("-i") << quotePowerShellArg(keyPath);
        }
        const QString user = QString::fromStdString(params.username);
        const QString host = QString::fromStdString(params.host);
        const QString target = user.isEmpty() ? host : (user + QLatin1Char('@') + host);
        parts << quotePowerShellArg(target);
    }
    if (!remoteDir.isEmpty()) {
        parts << quotePowerShellArg(buildRemoteCdCommand(remoteDir));
    }
    const QString sshLine = parts.join(QLatin1Char(' '));
    bool hasAnyHopSecret = false;
    QStringList mapEntries;
    auto addMapEntry = [&](const std::string& user, const std::string& host,
                           const std::string& pw) {
        if (host.empty() || pw.empty()) {
            return;
        }
        const std::string key = user.empty() ? host : (user + "@" + host);
        mapEntries << (encodeUtf8Base64(key) + QLatin1Char(':') + encodeUtf8Base64(pw));
    };
    for (const auto& hs : params.hopSecrets) {
        if (!hs.password.empty() && !hs.host.empty()) {
            hasAnyHopSecret = true;
            addMapEntry(hs.username, hs.host, hs.password);
        }
    }
    if (!params.password.empty()) {
        addMapEntry(params.username, params.host, params.password);
        addMapEntry(params.username, params.sshAlias, params.password);
        addMapEntry(params.username, params.hostKeyAlias, params.password);
    }
    if (params.password.empty() && !hasAnyHopSecret) {
        return sshLine;
    }
    const QString askpass = resolveAskpassExecutable();
    if (askpass.isEmpty()) {
        return sshLine;
    }
    // 零明文落盘：凭据仅经纯 ASCII Base64 环境变量在内存中传递给 sshfm-askpass.exe，
    // 并在 ssh 退出后立即清除，彻底避免 PowerShell/cmd/代码页转义问题。
    QStringList envSetup;
    if (askpass.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)) {
        if (hasAnyHopSecret || mapEntries.size() > 1) {
            envSetup << QStringLiteral("$env:SSHFM_ASKPASS_MAP='%1'")
                            .arg(mapEntries.join(QLatin1Char(';')));
        } else if (!params.password.empty()) {
            envSetup << QStringLiteral("$env:SSHFM_ASKPASS_PW_B64='%1'")
                            .arg(encodeUtf8Base64(params.password));
        }
    } else {
        // 兼容回退：若未找到 sshfm-askpass.exe 则退回旧版 sshfm-askpass.cmd
        QJsonObject mapObj;
        for (const auto& hs : params.hopSecrets) {
            if (!hs.password.empty() && !hs.host.empty()) {
                mapObj.insert(QString::fromStdString(hs.username + "@" + hs.host),
                              QString::fromStdString(hs.password));
            }
        }
        if (!params.password.empty()) {
            if (!params.host.empty()) {
                mapObj.insert(QString::fromStdString(params.username + "@" + params.host),
                              QString::fromStdString(params.password));
            }
            if (!params.sshAlias.empty()) {
                mapObj.insert(QString::fromStdString(params.username + "@" + params.sshAlias),
                              QString::fromStdString(params.password));
            }
            if (!params.hostKeyAlias.empty()) {
                mapObj.insert(QString::fromStdString(params.username + "@" + params.hostKeyAlias),
                              QString::fromStdString(params.password));
            }
        }
        if (hasAnyHopSecret) {
            const QString json =
                QString::fromUtf8(QJsonDocument(mapObj).toJson(QJsonDocument::Compact));
            envSetup << QStringLiteral("$env:SSHFM_ASKPASS_MAP=%1").arg(quotePowerShellArg(json));
        } else if (!params.password.empty()) {
            envSetup << QStringLiteral("$env:SSHFM_ASKPASS_PW=%1")
                            .arg(quotePowerShellArg(QString::fromStdString(params.password)));
        }
    }
    envSetup << QStringLiteral("$env:SSH_ASKPASS=%1").arg(quotePowerShellLiteral(askpass));
    envSetup << QStringLiteral("$env:SSH_ASKPASS_REQUIRE='force'");
    envSetup << QStringLiteral("$env:DISPLAY='sshfm:0'");
    return QStringLiteral(
               "%1; %2; "
               "Remove-Item Env:SSHFM_ASKPASS_PW,Env:SSHFM_ASKPASS_PW_B64,Env:SSHFM_ASKPASS_MAP,"
               "Env:SSH_ASKPASS,Env:SSH_ASKPASS_REQUIRE,Env:DISPLAY "
               "-ErrorAction SilentlyContinue")
        .arg(envSetup.join(QStringLiteral("; ")), sshLine);
}

} // namespace

QString terminalPresetKey(TerminalPreset preset) {
    switch (preset) {
    case TerminalPreset::PowerShell:      return QStringLiteral("powershell");
    case TerminalPreset::WindowsTerminal: return QStringLiteral("wt");
    case TerminalPreset::Cmd:             return QStringLiteral("cmd");
    case TerminalPreset::Tabby:           return QStringLiteral("tabby");
    case TerminalPreset::Custom:          return QStringLiteral("custom");
    }
    return QStringLiteral("powershell");
}

TerminalPreset terminalPresetFromKey(const QString& key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("wt") || k == QLatin1String("windowsterminal")) {
        return TerminalPreset::WindowsTerminal;
    }
    if (k == QLatin1String("cmd")) {
        return TerminalPreset::Cmd;
    }
    if (k == QLatin1String("tabby")) {
        return TerminalPreset::Tabby;
    }
    if (k == QLatin1String("custom")) {
        return TerminalPreset::Custom;
    }
    return TerminalPreset::PowerShell;
}

QString terminalPresetDisplayName(TerminalPreset preset) {
    switch (preset) {
    case TerminalPreset::PowerShell:      return QCoreApplication::translate("sshfm::ui", "系统 PowerShell");
    case TerminalPreset::WindowsTerminal: return QStringLiteral("Windows Terminal (wt)");
    case TerminalPreset::Cmd:             return QCoreApplication::translate("sshfm::ui", "命令提示符 (CMD)");
    case TerminalPreset::Tabby:           return QStringLiteral("Tabby");
    case TerminalPreset::Custom:          return QCoreApplication::translate("sshfm::ui", "自定义终端");
    }
    return QCoreApplication::translate("sshfm::ui", "系统 PowerShell");
}

TerminalSettings loadTerminalSettings(const core::profile::ProfileStore* store) {
    TerminalSettings s;
    if (store == nullptr) {
        return s;
    }
    std::string err;
    const std::string preset = store->getSetting(kKeyPreset, err);
    if (!preset.empty()) {
        s.preset = terminalPresetFromKey(QString::fromStdString(preset));
    }
    s.customExecutable = QString::fromStdString(store->getSetting(kKeyExec, err));
    s.argsTemplate = QString::fromStdString(store->getSetting(kKeyArgs, err));
    return s;
}

bool saveTerminalSettings(core::profile::ProfileStore* store,
                          const TerminalSettings& settings,
                          QString& errorOut) {
    if (store == nullptr) {
        errorOut = QCoreApplication::translate("sshfm::ui", "配置数据库不可用");
        return false;
    }
    std::string err;
    if (!store->setSetting(kKeyPreset, terminalPresetKey(settings.preset).toStdString(), err).ok) {
        errorOut = QString::fromStdString(err);
        return false;
    }
    if (!store->setSetting(kKeyExec, settings.customExecutable.trimmed().toStdString(), err).ok) {
        errorOut = QString::fromStdString(err);
        return false;
    }
    if (!store->setSetting(kKeyArgs, settings.argsTemplate.trimmed().toStdString(), err).ok) {
        errorOut = QString::fromStdString(err);
        return false;
    }
    return true;
}

QString buildSshCommand(const ConnectParams& params,
                        const QString& remoteDir,
                        bool forPowerShell) {
    auto quote = forPowerShell ? quotePowerShellArg : quoteCmdArg;
    QStringList parts;
    parts << QStringLiteral("ssh");
    if (!remoteDir.isEmpty()) {
        parts << QStringLiteral("-t");
    }
    if (!params.sshAlias.empty()) {
        parts << quote(QString::fromStdString(params.sshAlias));
    } else {
        if (params.port > 0 && params.port != 22) {
            parts << QStringLiteral("-p") << QString::number(params.port);
        }
        if (!params.proxyJump.empty()) {
            parts << QStringLiteral("-J") << quote(QString::fromStdString(params.proxyJump));
        }
        if (!params.privateKeyPath.empty()) {
            const QString keyPath =
                expandLeadingTilde(QString::fromStdString(params.privateKeyPath));
            parts << QStringLiteral("-i") << quote(keyPath);
        }
        const QString user = QString::fromStdString(params.username);
        const QString host = QString::fromStdString(params.host);
        const QString target = user.isEmpty() ? host : (user + QLatin1Char('@') + host);
        parts << quote(target);
    }
    if (!remoteDir.isEmpty()) {
        parts << quote(buildRemoteCdCommand(remoteDir));
    }
    return parts.join(QLatin1Char(' '));
}

QString resolveTerminalExecutable(const TerminalSettings& settings) {
    const QString overridePath = settings.customExecutable.trimmed();
    if (!overridePath.isEmpty()) {
        if (QFileInfo::exists(overridePath)) {
            return QDir::toNativeSeparators(overridePath);
        }
        const QString found = QStandardPaths::findExecutable(overridePath);
        if (!found.isEmpty()) {
            return QDir::toNativeSeparators(found);
        }
        return overridePath;
    }

    switch (settings.preset) {
    case TerminalPreset::PowerShell:
        return findPowerShellExecutable();
    case TerminalPreset::WindowsTerminal: {
        const QString p = QStandardPaths::findExecutable(QStringLiteral("wt.exe"));
        return p.isEmpty() ? QString() : QDir::toNativeSeparators(p);
    }
    case TerminalPreset::Cmd:
        return findCmdExecutable();
    case TerminalPreset::Tabby:
        return findTabbyExecutable();
    case TerminalPreset::Custom:
        return {};
    }
    return {};
}

QString buildTerminalArguments(const TerminalSettings& settings,
                               const ConnectParams& params,
                               const QString& remoteDir,
                               const QString& windowTitle) {
    const QString cmdSsh = buildSshCommand(params, remoteDir, false);
    const QString psScript = buildSshPowerShellScript(params, remoteDir);
    const QString psEncoded = encodePowerShellCommandBase64(psScript);
    const QString title = windowTitle.isEmpty() ? QStringLiteral("SSH") : windowTitle;

    switch (settings.preset) {
    case TerminalPreset::PowerShell:
        return QStringLiteral("-NoExit -EncodedCommand %1").arg(psEncoded);
    case TerminalPreset::WindowsTerminal:
        return QStringLiteral("new-tab --title \"%1\" \"%2\" -NoExit -EncodedCommand %3")
            .arg(escapeDoubleQuotedValue(title), findPowerShellExecutable(), psEncoded);
    case TerminalPreset::Cmd:
        if (!params.password.empty() || !params.hopSecrets.empty()) {
            return QStringLiteral("/k \"%1\" -NoExit -EncodedCommand %2")
                .arg(findPowerShellExecutable(), psEncoded);
        }
        return QStringLiteral("/k %1").arg(cmdSsh);
    case TerminalPreset::Tabby: {
        QString tmpl = settings.argsTemplate.trimmed();
        // 兼容旧版默认模板（Tabby yargs 的 `run -- ...` 会把 `--` 当作命令导致只打开窗口不连接）
        if (tmpl.isEmpty() || tmpl == QLatin1String("run -- {ssh_cmd}")) {
            // 经 cmd.exe /c 调用 PowerShell -EncodedCommand：
            //   1) 避开 Tabby yargs 对 `-t/-p/-J/-NoExit` 等参数名的误解析；
            //   2) 完整保留中文/空格/单引号/`${SHELL}`，无转义丢失。
            return QStringLiteral("run \"%1\" /c \"%2 -NoExit -EncodedCommand %3\"")
                .arg(findCmdExecutable(), findPowerShellExecutable(), psEncoded);
        }
        tmpl.replace(QStringLiteral("{ssh_cmd}"), cmdSsh);
        tmpl.replace(QStringLiteral("{title}"), title);
        return tmpl;
    }
    case TerminalPreset::Custom: {
        QString tmpl = settings.argsTemplate.trimmed();
        if (tmpl.isEmpty()) {
            return cmdSsh;
        }
        if (tmpl.contains(QStringLiteral("{ssh_cmd}"))) {
            tmpl.replace(QStringLiteral("{ssh_cmd}"), cmdSsh);
            tmpl.replace(QStringLiteral("{title}"), title);
            return tmpl;
        }
        return tmpl + QLatin1Char(' ') + cmdSsh;
    }
    }
    return {};
}

bool launchExternalTerminal(const TerminalSettings& settings,
                            const ConnectParams& params,
                            const QString& remoteDir,
                            QString& errorOut) {
    if (params.host.empty() && params.sshAlias.empty()) {
        errorOut = QCoreApplication::translate("sshfm::ui", "当前没有有效的 SSH 连接目标。");
        return false;
    }
    const QString exe = resolveTerminalExecutable(settings);
    if (exe.isEmpty()) {
        errorOut = QCoreApplication::translate("sshfm::ui", "未找到终端程序：%1，请在「文件 → 设置」中选择终端或指定路径。")
                       .arg(terminalPresetDisplayName(settings.preset));
        return false;
    }
    const QString title = !params.sshAlias.empty()
                              ? QString::fromStdString(params.sshAlias)
                              : (QString::fromStdString(params.username) + QLatin1Char('@') +
                                 QString::fromStdString(params.host));
    const QString args = buildTerminalArguments(settings, params, remoteDir, title);

#ifdef _WIN32
    const std::wstring wExe = exe.toStdWString();
    const std::wstring wArgs = args.toStdWString();
    const HINSTANCE rc =
        ShellExecuteW(nullptr, L"open", wExe.c_str(), wArgs.c_str(), nullptr, SW_SHOWNORMAL);
    const auto code = reinterpret_cast<qintptr>(rc);
    if (code <= 32) {
        errorOut = QCoreApplication::translate("sshfm::ui", "启动终端失败（ShellExecute 错误码 %1）：\n%2 %3")
                       .arg(code)
                       .arg(exe, args);
        return false;
    }
    return true;
#else
    errorOut = QCoreApplication::translate("sshfm::ui", "当前平台不支持外部终端启动。");
    return false;
#endif
}

} // namespace sshfm::ui
