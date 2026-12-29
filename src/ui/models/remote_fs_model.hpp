#pragma once

// ============================================================================
// Phase 1 T1.4 — RemoteFsModel：远程文件列表数据模型（扁平高性能）
//
// 架构红线（规格书 §3/§4）：继承 QAbstractItemModel 的模型类必须位于 src/ui/
// （core/ 零 Qt 护栏不动）。本模型：
//   - 禁用 QStandardItemModel；内部连续 std::vector<RemoteFileEntry> 存储；
//   - 分批增量插入（beginInsertRows/endInsertRows，调用方按批 1,000~2,000 条
//     驱动 appendEntries），十万级大目录加载主线程零卡顿；
//   - 可选父目录导航项 ".."（currentPath 非根 "/" 时置首行）。
//
// rawName 原始字节保真红线（规格书 §6.2）：
//   所有后续 UI 操作（进入目录/重命名/删除/改权限）必须经 RawNameRole 取回
//   原始字节传给 SftpClient（或用 model.joinCurrentPath(rawName)），
//   **严禁使用有损清洗后的 displayName 拼路径**。FullPathRole 仅为展示便利
//   （QString 无法承载任意字节），不承担操作语义。
//
// 图标：模型只产 Qt6::Core（测试目标仅链接 Core+core 的约束）→ DecorationRole
// 返回主题图标名（go-up/folder/file/symlink/symlink-dangling），由视图层
// （T1.5）映射 QIcon::fromTheme。
// ============================================================================

#include <QAbstractItemModel>
#include <QByteArray>
#include <QString>

#include <cstdint>
#include <string>
#include <vector>

#include "core/sftp/sftp_client.hpp"

namespace sshfm::ui {

class RemoteFsModel : public QAbstractItemModel {
    Q_OBJECT
public:
    // ---- 自定义 Role（rawName 保真红线的数据出口）----
    enum CustomRole : int {
        RawNameRole = Qt::UserRole + 1,  // QByteArray：原始字节名（操作唯一合法来源）
        FullPathRole,                    // QString：当前目录 + rawName 拼接（仅展示）
        IsDirRole,                       // bool
        IsSymlinkRole,                   // bool（lstat 语义：链接本身）
        LinkDanglingRole,                // bool（软链接目标不存在）
        LinkTargetIsDirRole,             // bool（软链接目标为目录——T1.5 进入目录判定）
        SizeBytesRole,                   // qint64：字节数（目录为 0，数值排序安全）
        MtimeRole,                       // qint64：epoch 秒（数值排序安全）
        PermissionsRole,                 // uint：Unix 权限位（0o7777，屏蔽 S_IF*）
    };

    // 列定义（5 列）
    enum Column : int { ColName = 0, ColSize, ColMtime, ColPermissions, ColOwnerGroup, ColCount };

    explicit RemoteFsModel(QObject* parent = nullptr);

    // ---- 数据装载（调用方驱动：导航/加载流程属 T1.5）----

    /// 重置模型到新目录（beginResetModel/endResetModel）。
    /// pathRaw：目录原始字节路径（SftpClient 请求直接用）；
    /// showParentNav：true → 首行插入 ".." 导航项（pathRaw != "/" 时由调用方置 true）。
    void setPath(const std::string& pathRaw, bool showParentNav);

    /// 分批增量追加（beginInsertRows/endInsertRows 单次包裹整批；
    /// 建议批大小 1,000~2,000）。空批直接返回。
    void appendEntries(const std::vector<core::sftp::RemoteFileEntry>& batch);

    // ---- 查询 ----

    const std::string& currentPathRaw() const noexcept { return pathRaw_; }
    bool hasParentNav() const noexcept { return hasParentNav_; }
    const std::vector<core::sftp::RemoteFileEntry>& entries() const noexcept { return entries_; }

    /// 操作路径拼接的唯一合法入口：当前目录原始字节 + 条目 rawName（红线要求）。
    std::string joinCurrentPath(const std::string& rawName) const {
        return core::sftp::joinRemotePath(pathRaw_, rawName);
    }

    // ---- QAbstractItemModel 接口 ----

    QModelIndex index(int row, int column,
                      const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

    // ---- 纯格式化函数（可单测）----

    /// 可读大小：0 → "0 B"；1234 → "1.2 KB"；1024^2 → "1.0 MB"（1024 进制，1 位小数；
    /// 字节档不带小数）。
    static QString formatSize(std::uint64_t bytes);

    /// 权限串：类型字符（d/l/-）+ rwxrwxrwx（取 bits 低 9 位）。
    /// 例：formatPermissions(true, false, 0755) == "drwxr-xr-x"。
    static QString formatPermissions(bool isDir, bool isSymlink, std::uint32_t bits);

private:
    QVariant dataForRow(std::size_t row, int column, int role) const;
    QVariant dataForParentNav(int column, int role) const;

    std::string pathRaw_;
    bool hasParentNav_ = false;
    std::vector<core::sftp::RemoteFileEntry> entries_;  // 连续存储（红线要求）
};

} // namespace sshfm::ui
