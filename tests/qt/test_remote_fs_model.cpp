// ============================================================================
// Phase 1 T1.4 单元测试 — RemoteFsModel / RemoteFsProxyModel
//
// 覆盖（领导指定项）：
//   1. 10 万条目分批插入压测（100 批 × 1000，增量 rowsInserted 信号计数验证
//      非 reset 路径）；
//   2. 非法 UTF-8 rawName 往返保真（RawNameRole 字节级一致 + joinCurrentPath）；
//   3. ".." 置顶（升/降序均钉顶）与目录优先、大小/时间数值排序（非字符串序）；
//   4. 软链接/悬空链接展示属性（DecorationRole/IsSymlinkRole/LinkDanglingRole）；
//   5. 属主/属组 v3 空字符串回退 uid:gid、formatSize/formatPermissions、
//      名称过滤、列头。
//
// 纯 Qt6::Core 即可运行（模型无 QWidget/QApplication 依赖）。
// ============================================================================

#include "harness/test_harness.hpp"

#include <QByteArray>
#include <QModelIndex>
#include <QString>
#include <QVariant>
#include <QVector>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "core/sftp/sftp_client.hpp"
#include "ui/models/remote_fs_model.hpp"
#include "ui/models/remote_fs_proxy_model.hpp"

using namespace sshfm::ui;
using sshfm::core::sftp::RemoteFileEntry;

namespace {

RemoteFileEntry makeEntry(const std::string& rawName, uint8_t type, std::uint64_t size,
                          std::uint32_t permissions = 0644, std::uint64_t mtime = 1700000000,
                          std::uint32_t uid = 1000, std::uint32_t gid = 100,
                          const std::string& owner = {}, const std::string& group = {}) {
    RemoteFileEntry e;
    e.rawName = rawName;
    e.displayName = rawName;  // 测试内默认合法 ASCII；非法 UTF-8 用例单独覆盖
    e.type = type;
    e.size = size;
    e.permissions = permissions;
    e.mtimeSec = mtime;
    e.uid = uid;
    e.gid = gid;
    e.ownerName = owner;
    e.groupName = group;
    return e;
}

// 按代理行取某列的 Role 值
QVariant proxyData(const RemoteFsProxyModel& proxy, int row, int column, int role) {
    return proxy.index(row, column).data(role);
}

std::string proxyRawName(const RemoteFsProxyModel& proxy, int row) {
    const QByteArray raw = proxyData(proxy, row, 0, RemoteFsModel::RawNameRole).toByteArray();
    return std::string(raw.begin(), raw.end());
}

// ------------------------------ 1. 十万条目分批插入压测 ------------------------------

TEST_CASE(hundred_thousand_batched_insert) {
    RemoteFsModel model;
    model.setPath("/bigdir", true);  // 带 ".." 导航

    int insertBatches = 0;
    QObject::connect(&model, &QAbstractItemModel::rowsInserted,
                     [&insertBatches](const QModelIndex&, int, int) { ++insertBatches; });

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<RemoteFileEntry> batch(1000);
    for (int b = 0; b < 100; ++b) {
        for (int i = 0; i < 1000; ++i) {
            batch[i] = makeEntry("file_" + std::to_string(b * 1000 + i),
                                 SSH_FILEXFER_TYPE_REGULAR, 100 + i);
        }
        model.appendEntries(batch);
    }
    const auto elapsed = std::chrono::steady_clock::now() - t0;

    TH_CHECK_EQ(model.rowCount(), 100001);  // 100000 条目 + ".."
    TH_CHECK_EQ(insertBatches, 100);        // 增量插入 100 次（非 reset）
    TH_CHECK(model.entries().size() == 100000u);
    // 末条可达且内容正确
    const QModelIndex last = model.index(100000, 0);
    TH_CHECK(last.isValid());
    TH_CHECK_EQ(last.data(RemoteFsModel::RawNameRole).toByteArray(),
                QByteArray("file_99999"));
    // 100 批 × 1000 条应在秒级内完成（宽松上限，仅防退化到 O(n²) 全量搬移）
    TH_CHECK(elapsed < std::chrono::seconds(10));
    std::cout << "  (100k insert elapsed: "
              << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
              << " ms)" << std::flush;
}

// ------------------------------ 2. 非法 UTF-8 rawName 往返保真 ------------------------------

TEST_CASE(invalid_utf8_rawname_roundtrip) {
    // 非法字节：孤立续字节 0x80 混在 ASCII 中
    const std::string badName("bad\x80name");
    RemoteFileEntry e = makeEntry(badName, SSH_FILEXFER_TYPE_REGULAR, 7);
    e.displayName = sshfm::core::sftp::toDisplayUtf8(badName);  // 有损清洗展示名

    RemoteFsModel model;
    model.setPath("/dir", false);
    model.appendEntries({e});

    const QModelIndex idx = model.index(0, 0);
    // RawNameRole：字节级保真（红线核心）
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    TH_CHECK(raw.size() == static_cast<qsizetype>(badName.size()));
    TH_CHECK(raw.at(3) == '\x80');  // 孤立续字节原样保留
    TH_CHECK(std::string(raw.begin(), raw.end()) == badName);
    // 展示名为清洗后文本（U+FFFD 替换，不含原始非法字节）
    const QString display = idx.data(Qt::DisplayRole).toString();
    TH_CHECK(!display.toUtf8().contains('\x80'));
    // joinCurrentPath：操作路径用原始字节拼接（非 displayName）
    TH_CHECK(model.joinCurrentPath(raw.toStdString()) == "/dir/" + badName);
    // FullPathRole 仅展示用途（QString 有损），不承担操作语义
    const QString fullPath = idx.data(RemoteFsModel::FullPathRole).toString();
    TH_CHECK(fullPath.startsWith(QStringLiteral("/dir/")));
}

// ------------------------------ 3. ".." 置顶 + 目录优先 + 数值排序 ------------------------------

TEST_CASE(proxy_parentnav_pinned_and_dirs_first_numeric) {
    RemoteFsModel model;
    model.setPath("/work", true);  // ".." 首行

    std::vector<RemoteFileEntry> entries = {
        makeEntry("zebra.txt", SSH_FILEXFER_TYPE_REGULAR, 2),        // 小文件
        makeEntry("alpha.txt", SSH_FILEXFER_TYPE_REGULAR, 100),
        makeEntry("mid.txt", SSH_FILEXFER_TYPE_REGULAR, 10),
        makeEntry("Zdir", SSH_FILEXFER_TYPE_DIRECTORY, 0, 0755),
        makeEntry("adir", SSH_FILEXFER_TYPE_DIRECTORY, 0, 0755),
    };
    entries[3].mtimeSec = 1600000000;  // Zdir 时间早于其他（1700000000）
    model.appendEntries(entries);

    // 每个场景新建代理（从源模型顺序开始排序，避免基类 filterResult 状态叠加）
    auto sortedNames = [&](int column, Qt::SortOrder order) {
        auto proxy = std::make_unique<RemoteFsProxyModel>();
        proxy->setSourceModel(&model);
        proxy->setSortColumn(column, order);
        std::vector<std::string> names;
        names.reserve(static_cast<size_t>(proxy->rowCount()));
        for (int r = 0; r < proxy->rowCount(); ++r) {
            names.push_back(proxyRawName(*proxy, r));
        }
        return names;
    };
    auto checkNames = [](const std::vector<std::string>& got,
                         const std::vector<std::string>& want) {
        TH_CHECK_EQ(got.size(), want.size());
        for (size_t i = 0; i < want.size() && i < got.size(); ++i) {
            TH_CHECK_EQ(got[i], want[i]);
        }
    };

    // ---- 默认名称排序（升序）：.. → 目录(字节序 Zdir<adir) → 文件(字节序) ----
    checkNames(sortedNames(RemoteFsModel::ColName, Qt::AscendingOrder),
               {"..", "Zdir", "adir", "alpha.txt", "mid.txt", "zebra.txt"});

    // ---- 降序：".." 仍钉顶（不参与翻转）；文件组翻转在前，目录组翻转在后 ----
    checkNames(sortedNames(RemoteFsModel::ColName, Qt::DescendingOrder),
               {"..", "zebra.txt", "mid.txt", "alpha.txt", "adir", "Zdir"});

    // ---- 大小数值排序：2 < 10 < 100（字符串序会误排 100 < 10 < 2）----
    checkNames(sortedNames(RemoteFsModel::ColSize, Qt::AscendingOrder),
               {"..", "Zdir", "adir", "zebra.txt", "mid.txt", "alpha.txt"});

    // ---- 时间数值排序：Zdir(1600000000) 在目录组首 ----
    checkNames(sortedNames(RemoteFsModel::ColMtime, Qt::AscendingOrder),
               {"..", "Zdir", "adir", "alpha.txt", "mid.txt", "zebra.txt"});
}

// ------------------------------ 4. 软链接/悬空链接展示属性 ------------------------------

TEST_CASE(symlink_and_dangling_display_attributes) {
    RemoteFileEntry link = makeEntry("link_ok", SSH_FILEXFER_TYPE_SYMLINK, 5, 0777);
    link.linkTarget = "target.txt";
    link.linkTargetRead = true;
    RemoteFileEntry dangling = makeEntry("link_dangling", SSH_FILEXFER_TYPE_SYMLINK, 12, 0777);
    dangling.linkTarget = "gone.txt";
    dangling.linkDangling = true;
    RemoteFileEntry dir = makeEntry("some_dir", SSH_FILEXFER_TYPE_DIRECTORY, 0, 0755);
    RemoteFileEntry regular = makeEntry("plain.txt", SSH_FILEXFER_TYPE_REGULAR, 42);

    RemoteFsModel model;
    model.setPath("/lnk", false);
    model.appendEntries({link, dangling, dir, regular});

    const auto checkRow = [&model](int row, const char* deco, bool isSymlink, bool dangling_,
                                   bool isDir) {
        const QModelIndex idx = model.index(row, 0);
        TH_CHECK_EQ(idx.data(Qt::DecorationRole).toString().toStdString(),
                    std::string(deco));
        TH_CHECK_EQ(idx.data(RemoteFsModel::IsSymlinkRole).toBool(), isSymlink);
        TH_CHECK_EQ(idx.data(RemoteFsModel::LinkDanglingRole).toBool(), dangling_);
        TH_CHECK_EQ(idx.data(RemoteFsModel::IsDirRole).toBool(), isDir);
    };
    checkRow(0, "symlink", true, false, false);
    checkRow(1, "symlink-dangling", true, true, false);  // 悬空：不报错，标识展示
    checkRow(2, "folder", false, false, true);
    checkRow(3, "file", false, false, false);

    // ".." 导航行（setPath 带 nav 时）
    model.setPath("/lnk", true);
    const QModelIndex up = model.index(0, 0);
    TH_CHECK_EQ(up.data(Qt::DecorationRole).toString().toStdString(),
                std::string("go-up"));
    TH_CHECK_EQ(up.data(RemoteFsModel::IsDirRole).toBool(), true);
    TH_CHECK_EQ(up.data(RemoteFsModel::RawNameRole).toByteArray(), QByteArray(".."));
}

// ------------------------------ 5. 属主回退 / 格式化 / 过滤 / 列头 ------------------------------

TEST_CASE(owner_fallback_and_formatting) {
    // SFTP v3：owner/group 字符串为空 → 回退 "uid:gid"
    RemoteFileEntry noNames = makeEntry("a.txt", SSH_FILEXFER_TYPE_REGULAR, 1, 0644,
                                        1700000000, 1000, 100);
    RemoteFileEntry withNames = makeEntry("b.txt", SSH_FILEXFER_TYPE_REGULAR, 1, 0644,
                                          1700000000, 0, 0, "alice", "devs");
    RemoteFsModel model;
    model.setPath("/own", false);
    model.appendEntries({noNames, withNames});

    TH_CHECK_EQ(model.index(0, RemoteFsModel::ColOwnerGroup).data(Qt::DisplayRole).toString()
                    .toStdString(),
                std::string("1000:100"));
    TH_CHECK_EQ(model.index(1, RemoteFsModel::ColOwnerGroup).data(Qt::DisplayRole).toString()
                    .toStdString(),
                std::string("alice:devs"));

    // formatSize
    TH_CHECK_EQ(RemoteFsModel::formatSize(0).toStdString(), std::string("0 B"));
    TH_CHECK_EQ(RemoteFsModel::formatSize(512).toStdString(), std::string("512 B"));
    TH_CHECK_EQ(RemoteFsModel::formatSize(1234).toStdString(), std::string("1.2 KB"));
    TH_CHECK_EQ(RemoteFsModel::formatSize(1024 * 1024).toStdString(), std::string("1.0 MB"));
    TH_CHECK_EQ(RemoteFsModel::formatSize(1234567).toStdString(), std::string("1.2 MB"));

    // formatPermissions
    TH_CHECK_EQ(RemoteFsModel::formatPermissions(true, false, 0755).toStdString(),
                std::string("drwxr-xr-x"));
    TH_CHECK_EQ(RemoteFsModel::formatPermissions(false, true, 0777).toStdString(),
                std::string("lrwxrwxrwx"));
    TH_CHECK_EQ(RemoteFsModel::formatPermissions(false, false, 0600).toStdString(),
                std::string("-rw-------"));
    // 目录大小列显示 "-"（红线）
    RemoteFileEntry d = makeEntry("d", SSH_FILEXFER_TYPE_DIRECTORY, 0, 0755);
    model.appendEntries({d});
    TH_CHECK_EQ(model.index(2, RemoteFsModel::ColSize).data(Qt::DisplayRole).toString()
                    .toStdString(),
                std::string("-"));

    // 列头
    TH_CHECK_EQ(model.columnCount(), RemoteFsModel::ColCount);
    TH_CHECK(model.headerData(0, Qt::Horizontal).isValid());
    TH_CHECK(model.headerData(RemoteFsModel::ColCount, Qt::Horizontal).isNull());
}

TEST_CASE(proxy_name_filter) {
    RemoteFsModel model;
    model.setPath("/flt", true);
    model.appendEntries({
        makeEntry("report.txt", SSH_FILEXFER_TYPE_REGULAR, 1),
        makeEntry("REPORT_2.TXT", SSH_FILEXFER_TYPE_REGULAR, 2),
        makeEntry("notes.md", SSH_FILEXFER_TYPE_REGULAR, 3),
        makeEntry("sub", SSH_FILEXFER_TYPE_DIRECTORY, 0, 0755),
    });

    RemoteFsProxyModel proxy;
    proxy.setSourceModel(&model);
    proxy.setSortColumn(RemoteFsModel::ColName, Qt::AscendingOrder);

    // 无过滤：全部 4 条 + ".."
    TH_CHECK_EQ(proxy.rowCount(), 5);

    // "report" 大小写不敏感 → report.txt + REPORT_2.TXT + ".."（永保留）
    proxy.setFilterText(QStringLiteral("report"));
    TH_CHECK_EQ(proxy.rowCount(), 3);
    TH_CHECK_EQ(proxyRawName(proxy, 0), std::string(".."));
    TH_CHECK_EQ(proxyRawName(proxy, 1), std::string("REPORT_2.TXT"));  // 字节序大写在前
    TH_CHECK_EQ(proxyRawName(proxy, 2), std::string("report.txt"));

    // 清空过滤 → 恢复
    proxy.setFilterText(QString());
    TH_CHECK_EQ(proxy.rowCount(), 5);
}

} // namespace

int main() { return testharness::runAll(); }
