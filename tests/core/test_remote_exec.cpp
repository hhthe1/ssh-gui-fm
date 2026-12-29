// ============================================================================
// 单元测试 — 远程命令执行辅助（shellQuotePosix / buildRemoteZipCommand）
// ============================================================================

#include "harness/test_harness.hpp"

#include "core/ssh/remote_exec.hpp"

#include <string>
#include <vector>

using sshfm::core::ssh::buildRemoteExtractCommand;
using sshfm::core::ssh::buildRemoteFindCommand;
using sshfm::core::ssh::buildRemoteZipCommand;
using sshfm::core::ssh::defaultExtractDirName;
using sshfm::core::ssh::isExtractableArchiveName;
using sshfm::core::ssh::shellQuotePosix;

TEST_CASE(remote_exec_shell_quote_posix) {
    TH_CHECK_EQ(shellQuotePosix("simple.txt"), std::string("'simple.txt'"));
    TH_CHECK_EQ(shellQuotePosix("a b/中文.txt"), std::string("'a b/中文.txt'"));
    TH_CHECK_EQ(shellQuotePosix("it's $(rm -rf /)"), std::string("'it'\\''s $(rm -rf /)'"));
    TH_CHECK_EQ(shellQuotePosix(""), std::string("''"));
}

TEST_CASE(remote_exec_build_zip_command) {
    const std::string cmd = buildRemoteZipCommand(
        "/home/alice/my dir", "pack'1.zip", {"diagram.svg", "-weird", "中文目录"});
    TH_CHECK_EQ(cmd,
                std::string("cd -- '/home/alice/my dir' && zip -r 'pack'\\''1.zip' -- "
                            "'diagram.svg' '-weird' '中文目录'"));

    const std::string dashArchive =
        buildRemoteZipCommand("/tmp", "-out.zip", {"a.txt"});
    TH_CHECK_EQ(dashArchive,
                std::string("cd -- '/tmp' && zip -r './-out.zip' -- 'a.txt'"));

    TH_CHECK_EQ(buildRemoteZipCommand("", "a.zip", {"a.txt"}), std::string(""));
    TH_CHECK_EQ(buildRemoteZipCommand("/tmp", "", {"a.txt"}), std::string(""));
    TH_CHECK_EQ(buildRemoteZipCommand("/tmp", "a.zip", {}), std::string(""));
    TH_CHECK_EQ(buildRemoteZipCommand("/tmp", "a.zip", {""}), std::string(""));
}

TEST_CASE(remote_exec_extract_helpers) {
    TH_CHECK(isExtractableArchiveName("a.zip"));
    TH_CHECK(isExtractableArchiveName("ARCHIVE.TAR.GZ"));
    TH_CHECK(isExtractableArchiveName("pkg.tgz"));
    TH_CHECK(isExtractableArchiveName("src.tar.xz"));
    TH_CHECK(isExtractableArchiveName("dump.tar.bz2"));
    TH_CHECK(isExtractableArchiveName("data.tar"));
    TH_CHECK(!isExtractableArchiveName("notes.txt"));
    TH_CHECK(!isExtractableArchiveName(".zip"));

    TH_CHECK_EQ(defaultExtractDirName("data.tar.gz"), std::string("data"));
    TH_CHECK_EQ(defaultExtractDirName("中文.zip"), std::string("中文"));

    TH_CHECK_EQ(
        buildRemoteExtractCommand("/home/alice", "a.zip", "a"),
        std::string("cd -- '/home/alice' && mkdir -p -- 'a' && unzip -o 'a.zip' -d 'a'"));
    TH_CHECK_EQ(
        buildRemoteExtractCommand("/home/alice", "a.zip", "."),
        std::string("cd -- '/home/alice' && unzip -o 'a.zip'"));
    TH_CHECK_EQ(
        buildRemoteExtractCommand("/home/alice", "pkg.tar.gz", "pkg"),
        std::string("cd -- '/home/alice' && mkdir -p -- 'pkg' && tar -xzf 'pkg.tar.gz' -C 'pkg'"));
    TH_CHECK_EQ(
        buildRemoteExtractCommand("/home/alice", "pkg.tar.xz", "out"),
        std::string("cd -- '/home/alice' && mkdir -p -- 'out' && tar -xJf 'pkg.tar.xz' -C 'out'"));
    TH_CHECK_EQ(buildRemoteExtractCommand("/home/alice", "notes.txt", "out"), std::string(""));
}

TEST_CASE(remote_exec_build_find_command) {
    TH_CHECK_EQ(
        buildRemoteFindCommand("/home/alice/my dir", "diagram", 8, 300),
        std::string("cd -- '/home/alice/my dir' && find . -maxdepth 8 -iname '*diagram*' 2>/dev/null | head -n 300"));
    TH_CHECK_EQ(
        buildRemoteFindCommand("/home/alice", "a*b?c[1]'d", 6, 100),
        std::string("cd -- '/home/alice' && find . -maxdepth 6 -iname '*a\\*b\\?c\\[1\\]'\\''d*' 2>/dev/null | head -n 100"));
    TH_CHECK_EQ(buildRemoteFindCommand("", "foo"), std::string(""));
    TH_CHECK_EQ(buildRemoteFindCommand("/tmp", ""), std::string(""));
}
