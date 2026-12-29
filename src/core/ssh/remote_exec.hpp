#pragma once

// ============================================================================
// 远程命令执行辅助（zero Qt；全在 SessionThread 上运行）
//
// 用于在当前活跃 ssh_session 上新开 exec channel 执行服务器原生命令
// （例如右键「压缩为 zip」直接调用服务器上的 `zip -r`），不绕过 SessionThread：
//   - open_session / request_exec 在短阻塞事务 ctx.runBlocking 内执行；
//   - 等待输出与 EOF 期间每轮用非阻塞 ssh_channel_poll 读取 stdout/stderr，
//     无数据时通过 ctx.yieldToEventLoop() 让出事件循环与 Control 队列；
//   - 退出前统一 close + free channel（RAII 守卫）。
// ============================================================================

#include "core/ssh/session_thread.hpp"

#include <atomic>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace sshfm::core::ssh {

struct RemoteExecResult {
    bool ok = false;         ///< channel 成功打开、执行完毕并正常收尾（exitCode 另行判断）
    bool cancelled = false;
    int exitCode = -1;
    std::string stdoutText;
    std::string stderrText;
    std::string errorText;   ///< 仅传输/协议级错误
};

/// POSIX 单引号安全转义：'abc'，内部单引号转为 '\''。
/// 适用于空格、中文 UTF-8、$、`、;、引号、括号等任意文件名。
std::string shellQuotePosix(std::string_view arg);

/// 构造远程 zip 压缩命令：
///   cd -- <workingDir> && zip -r -- <archiveName> <item1> <item2> ...
/// 参数为空时返回空串。若 archiveName 或 itemName 以 '-' 开头，自动加 "./" 前缀防选项注入。
std::string buildRemoteZipCommand(const std::string& workingDir,
                                  const std::string& archiveName,
                                  const std::vector<std::string>& itemNames);

/// 判断文件名是否为支持的压缩包格式（.zip / .tar / .tar.gz / .tgz / .tar.bz2 / .tbz2 /
/// .tar.xz / .txz / .tar.zst）。
bool isExtractableArchiveName(std::string_view fileName);

/// 根据压缩包文件名推导默认解压目录名（如 data.tar.gz → data，foo.zip → foo）。
std::string defaultExtractDirName(std::string_view archiveName);

/// 构造远程解压命令（自动根据扩展名选择 unzip / tar）。
/// targetDir 为 "." 时直接解压到当前目录；否则先 mkdir -p 再解压到该子目录。
std::string buildRemoteExtractCommand(const std::string& workingDir,
                                      const std::string& archiveName,
                                      const std::string& targetDir);

/// 构造远程递归检索命令（调用服务器 `find`）：
///   cd -- <workingDir> && find . -maxdepth <maxDepth> -iname '*<escaped>*' 2>/dev/null | head -n <maxResults>
/// 对 pattern 中的 glob 通配符（\ * ? [ ]）做字面量转义，防止意外匹配或注入。
std::string buildRemoteFindCommand(const std::string& workingDir,
                                   const std::string& pattern,
                                   int maxDepth = 8,
                                   int maxResults = 300);

/// 在 SessionThread 循环线程上执行远程命令（不整体阻塞事件循环）。
RemoteExecResult runRemoteExec(SessionContext& ctx,
                               const std::string& command,
                               const std::atomic_bool* cancel = nullptr,
                               std::size_t maxOutputBytes = 64 * 1024);

} // namespace sshfm::core::ssh
