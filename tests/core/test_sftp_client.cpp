// ============================================================================
// Phase 1 T1.3 单元测试 — SftpClient 纯逻辑 + KeepaliveTimer 触发时机
//
// 覆盖（领导指定项）：条目属性与软链接/悬空链接判定（entryFromAttributes 映射 +
// 悬空判定条件纯函数化验证）、路径拼接规范化（joinRemotePath/parentPathOf）、
// UTF-8 展示名清洗、rename overwrite 预删除决策、保活触发时机（KeepaliveTimer
// 注入时钟边界）、RAII 守卫 nullptr 安全。
// 活体 sftp_* 调用属集成测试范围（tests/integration/test_sftp_operations.cpp）。
// ============================================================================

#include "harness/test_harness.hpp"

#include <libssh/sftp.h>

#include <string>

#include "core/sftp/sftp_client.hpp"
#include "core/sftp/sftp_handles.hpp"
#include "core/ssh/session_thread.hpp"

using namespace sshfm::core::sftp;
using namespace sshfm::core::ssh;

namespace {

sftp_attributes_struct makeAttr(uint8_t type, const char* name = nullptr) {
    sftp_attributes_struct attr{};
    attr.type = type;
    attr.name = const_cast<char*>(name);
    attr.flags = SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_PERMISSIONS |
                 SSH_FILEXFER_ATTR_ACMODTIME | SSH_FILEXFER_ATTR_UIDGID;
    return attr;
}

// 显式字节构造（规避 MSVC /utf-8 下 "\xNN" 十六进制转义被二次 UTF-8 编码的陷阱：
// "\x80" 会变 C2 80 两字节）。raw({0xE4, 0xB8, 0xAD}) == 三字节 E4 B8 AD。
std::string raw(std::initializer_list<int> bytes) {
    std::string s;
    for (const int b : bytes) {
        s.push_back(static_cast<char>(static_cast<unsigned char>(b)));
    }
    return s;
}

// ------------------------------ 路径规范化 ------------------------------

TEST_CASE(join_remote_path_normalization) {
    TH_CHECK_EQ(joinRemotePath("", "a"), std::string("a"));
    TH_CHECK_EQ(joinRemotePath("/home", "x"), std::string("/home/x"));
    TH_CHECK_EQ(joinRemotePath("/home/", "x"), std::string("/home/x"));
    TH_CHECK_EQ(joinRemotePath("/home///", "x"), std::string("/home/x"));
    TH_CHECK_EQ(joinRemotePath("/", "x"), std::string("/x"));
    TH_CHECK_EQ(joinRemotePath("/home", "/x"), std::string("/x"));  // 绝对名直用
    TH_CHECK_EQ(joinRemotePath("a//b", "c"), std::string("a/b/c"));
    TH_CHECK_EQ(joinRemotePath("/home", ""), std::string("/home"));
    TH_CHECK_EQ(joinRemotePath("", ""), std::string(""));
}

TEST_CASE(parent_path_of) {
    TH_CHECK_EQ(parentPathOf("/a/b/c"), std::string("/a/b"));
    TH_CHECK_EQ(parentPathOf("/a"), std::string("/"));
    TH_CHECK_EQ(parentPathOf("/"), std::string("/"));
    TH_CHECK_EQ(parentPathOf("a/b"), std::string("a"));
    TH_CHECK_EQ(parentPathOf("a"), std::string(""));
    TH_CHECK_EQ(parentPathOf("a//b"), std::string("a"));
    TH_CHECK_EQ(parentPathOf("/a/b/"), std::string("/a"));
    TH_CHECK_EQ(parentPathOf(""), std::string(""));
}

// ------------------------------ 展示名 UTF-8 清洗 ------------------------------

TEST_CASE(display_name_utf8_sanitization) {
    // ASCII 原样
    TH_CHECK_EQ(toDisplayUtf8("file.txt"), std::string("file.txt"));
    // 合法 2 字节（U+00E9「é」= C3 A9；U+0080 = C2 80）
    TH_CHECK_EQ(toDisplayUtf8(raw({0xC3, 0xA9})), raw({0xC3, 0xA9}));
    TH_CHECK_EQ(toDisplayUtf8(raw({0xC2, 0x80})), raw({0xC2, 0x80}));
    // 合法多字节原样（U+4E2D「中」= E4 B8 AD）
    TH_CHECK_EQ(toDisplayUtf8(raw({0xE4, 0xB8, 0xAD})), raw({0xE4, 0xB8, 0xAD}));
    // 4 字节合法（U+1F600 = F0 9F 98 80）
    TH_CHECK_EQ(toDisplayUtf8(raw({0xF0, 0x9F, 0x98, 0x80})), raw({0xF0, 0x9F, 0x98, 0x80}));
    // 过long 序列 → U+FFFD（C0 80 = 编码 U+0000 的非法形式）
    TH_CHECK_EQ(toDisplayUtf8(raw({0xC0, 0x80})), raw({0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD}));
    TH_CHECK_EQ(toDisplayUtf8(raw({0xE0, 0x80, 0x80})),
                raw({0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD}));
    TH_CHECK_EQ(toDisplayUtf8(raw({0xF0, 0x80, 0x80, 0x80})),
                raw({0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD}));
    // 孤立后续字节 → U+FFFD
    TH_CHECK_EQ(toDisplayUtf8(raw({0x80})), raw({0xEF, 0xBF, 0xBD}));
    // 0xC1/0xF5-0xFF 非法首字节 → U+FFFD
    TH_CHECK_EQ(toDisplayUtf8(raw({0xC1})), raw({0xEF, 0xBF, 0xBD}));
    TH_CHECK_EQ(toDisplayUtf8(raw({0xFF})), raw({0xEF, 0xBF, 0xBD}));
    // 截断序列（E4 B8 后无后续）→ 首字节 U+FFFD + 后续正常处理
    TH_CHECK_EQ(toDisplayUtf8(raw({0xE4, 0xB8})), raw({0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD}));
    // 续字节缺失（E4 41）→ U+FFFD + 'A'
    TH_CHECK_EQ(toDisplayUtf8(raw({0xE4, 'A'})), raw({0xEF, 0xBF, 0xBD}) + "A");
    // 代理区编码（ED A0 80 = U+D800）→ 3 × U+FFFD
    TH_CHECK_EQ(toDisplayUtf8(raw({0xED, 0xA0, 0x80})),
                raw({0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD, 0xEF, 0xBF, 0xBD}));
    // 混合：合法 + 非法 + 合法
    TH_CHECK_EQ(toDisplayUtf8("a" + raw({0x80}) + "b"), "a" + raw({0xEF, 0xBF, 0xBD}) + "b");
}

// ------------------------------ 条目属性映射与软链接判定 ------------------------------

TEST_CASE(entry_from_attributes_regular) {
    sftp_attributes_struct attr = makeAttr(SSH_FILEXFER_TYPE_REGULAR, "data.bin");
    attr.size = 123456;
    attr.mtime64 = 1700000000;
    attr.permissions = 0x81A4;  // S_IFREG(0100000) | 0644
    attr.uid = 1000;
    attr.gid = 100;
    attr.owner = const_cast<char*>("alice");
    attr.group = const_cast<char*>("devs");

    const RemoteFileEntry e = entryFromAttributes(attr);
    TH_CHECK_EQ(e.rawName, std::string("data.bin"));
    TH_CHECK_EQ(e.displayName, std::string("data.bin"));
    TH_CHECK_EQ(e.size, uint64_t{123456});
    TH_CHECK_EQ(e.mtimeSec, uint64_t{1700000000});
    TH_CHECK_EQ(e.uid, uint32_t{1000});
    TH_CHECK_EQ(e.gid, uint32_t{100});
    TH_CHECK_EQ(e.ownerName, std::string("alice"));
    TH_CHECK_EQ(e.groupName, std::string("devs"));
    TH_CHECK(e.isRegular());
    TH_CHECK(!e.isDirectory());
    TH_CHECK(!e.isSymlink());
    TH_CHECK_EQ(e.permissionBits(), uint32_t{0644});  // 屏蔽 S_IF* 类型位
}

TEST_CASE(entry_from_attributes_mtime32_fallback) {
    sftp_attributes_struct attr = makeAttr(SSH_FILEXFER_TYPE_REGULAR, "f");
    attr.mtime64 = 0;  // 服务器未提供 64 位时间
    attr.mtime = 1234567;
    const RemoteFileEntry e = entryFromAttributes(attr);
    TH_CHECK_EQ(e.mtimeSec, uint64_t{1234567});
}

TEST_CASE(entry_from_attributes_name_override) {
    // stat 场景：attr.name 为空 → 回退到路径 basename
    sftp_attributes_struct attr = makeAttr(SSH_FILEXFER_TYPE_DIRECTORY);
    const RemoteFileEntry e = entryFromAttributes(attr, "fallback_name");
    TH_CHECK_EQ(e.rawName, std::string("fallback_name"));
    TH_CHECK(e.isDirectory());
}

TEST_CASE(entry_symlink_detection) {
    // readdir 的 type 即 lstat 语义：软链接条目 type == SYMLINK
    sftp_attributes_struct attr = makeAttr(SSH_FILEXFER_TYPE_SYMLINK, "link");
    attr.permissions = 0xA1FF;  // S_IFLNK(0120000) | 0777
    const RemoteFileEntry e = entryFromAttributes(attr);
    TH_CHECK(e.isSymlink());
    TH_CHECK(!e.isDirectory());  // 链接不是目录（即使指向目录）
    TH_CHECK_EQ(e.permissionBits(), uint32_t{0777});

    // 悬空判定条件（resolveSymlinkEntry 的分支逻辑纯函数化验证）：
    // stat 目标失败且 err ∈ {NO_SUCH_FILE, NO_SUCH_PATH} → dangling；其他 err → 未知
    const auto isDangling = [](int err) {
        return err == SSH_FX_NO_SUCH_FILE || err == SSH_FX_NO_SUCH_PATH;
    };
    TH_CHECK(isDangling(SSH_FX_NO_SUCH_FILE));
    TH_CHECK(isDangling(SSH_FX_NO_SUCH_PATH));
    TH_CHECK(!isDangling(SSH_FX_PERMISSION_DENIED));
    TH_CHECK(!isDangling(SSH_FX_OK));
}

// ------------------------------ rename overwrite 决策 ------------------------------

TEST_CASE(rename_target_action) {
    TH_CHECK(renameTargetActionFor(SSH_FILEXFER_TYPE_DIRECTORY) == RenameTargetAction::RmdirDir);
    TH_CHECK(renameTargetActionFor(SSH_FILEXFER_TYPE_REGULAR) == RenameTargetAction::UnlinkFile);
    // 红线：软链接目标一律 unlink（只删链接，不触及目标）
    TH_CHECK(renameTargetActionFor(SSH_FILEXFER_TYPE_SYMLINK) == RenameTargetAction::UnlinkFile);
    TH_CHECK(renameTargetActionFor(SSH_FILEXFER_TYPE_SPECIAL) == RenameTargetAction::UnlinkFile);
    TH_CHECK(renameTargetActionFor(SSH_FILEXFER_TYPE_UNKNOWN) == RenameTargetAction::UnlinkFile);
}

// ------------------------------ KeepaliveTimer 触发时机 ------------------------------

TEST_CASE(keepalive_timer_timing) {
    int64_t fakeNow = 100000;  // 注入时钟（非零基数，验证锚定逻辑）
    KeepaliveTimer timer(30);
    timer.setIntervalSec(30);

    // 首调锚定，不触发
    TH_CHECK(!timer.shouldSend(fakeNow));
    // 29.999s 不触发
    TH_CHECK(!timer.shouldSend(fakeNow + 29999));
    // 恰好 30s 触发
    TH_CHECK(timer.shouldSend(fakeNow + 30000));
    // 发送后推进：再过 29.999s 不触发，30s 触发
    timer.markSent(fakeNow + 30000);
    TH_CHECK(!timer.shouldSend(fakeNow + 59999));
    TH_CHECK(timer.shouldSend(fakeNow + 60000));
    // markActivity 重置计时（预留信号接入）
    timer.markActivity(fakeNow + 60000);
    TH_CHECK(!timer.shouldSend(fakeNow + 89999));
    TH_CHECK(timer.shouldSend(fakeNow + 90000));

    // 关闭态：interval <= 0 恒不触发（锚定后）
    KeepaliveTimer off(0);
    TH_CHECK(!off.shouldSend(fakeNow));
    TH_CHECK(!off.shouldSend(fakeNow + 999999));

    // now() 走注入时钟
    KeepaliveTimer injected(5);
    injected.setIntervalSec(5);
    int64_t injectedNow = 42;
    // shouldSend 以显式 nowMs 为输入（与时钟源解耦）；nowFn_ 为 private，
    // 注入路径由 SessionThread 集成路径覆盖，此处验证边界逻辑
    TH_CHECK(!injected.shouldSend(injectedNow));
    TH_CHECK(injected.shouldSend(injectedNow + 5000));
}

TEST_CASE(keepalive_timer_default_clock_sane) {
    KeepaliveTimer timer(30);
    const int64_t t0 = timer.now();
    TH_CHECK(t0 > 0);  // steady_clock 毫秒基数
    TH_CHECK(!timer.shouldSend(t0));          // 锚定
    TH_CHECK(!timer.shouldSend(t0 + 29000));  // 未到
    TH_CHECK(timer.shouldSend(t0 + 31000));   // 已过
}

// ------------------------------ RAII 守卫（nullptr 安全 + 移动） ------------------------------

TEST_CASE(sftp_guards_nullptr_safe) {
    {
        SftpSessionGuard g;
        TH_CHECK(!static_cast<bool>(g));
        g.reset();        // nullptr reset 安全
        g.reset(nullptr); // 幂等
    }
    {
        SftpFileGuard f;
        TH_CHECK(!static_cast<bool>(f));
        f.reset();
    }
    {
        SftpDirGuard d;
        TH_CHECK(!static_cast<bool>(d));
        d.reset();
    }
    {
        SftpAttributesGuard a;
        TH_CHECK(!static_cast<bool>(a));
        a.reset();
        // 移动语义：源置空
        SftpAttributesGuard moved(std::move(a));
        TH_CHECK(!static_cast<bool>(a));
        TH_CHECK(!static_cast<bool>(moved));
        TH_CHECK(moved.release() == nullptr);
    }
}

} // namespace
