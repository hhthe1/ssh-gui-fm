#include "ui/models/remote_fs_model.hpp"

#include <QDateTime>
#include <QStringList>

#include <cmath>

namespace sshfm::ui {

using core::sftp::RemoteFileEntry;

RemoteFsModel::RemoteFsModel(QObject* parent) : QAbstractItemModel(parent) {}

void RemoteFsModel::setPath(const std::string& pathRaw, bool showParentNav) {
    beginResetModel();
    pathRaw_ = pathRaw;
    hasParentNav_ = showParentNav;
    entries_.clear();
    endResetModel();
}

void RemoteFsModel::appendEntries(const std::vector<RemoteFileEntry>& batch) {
    if (batch.empty()) {
        return;
    }
    // 行偏移：hasParentNav 时首行为 ".."（条目行 = 索引 + 1）
    const int first = static_cast<int>(entries_.size()) + (hasParentNav_ ? 1 : 0);
    const int last = first + static_cast<int>(batch.size()) - 1;
    // Qt6 的 beginInsertRows 返回 void（Qt5 的 bool 检查已移除）
    beginInsertRows(QModelIndex(), first, last);
    entries_.insert(entries_.end(), batch.begin(), batch.end());
    endInsertRows();
}

// ------------------------------ 索引接口 ------------------------------

QModelIndex RemoteFsModel::index(int row, int column, const QModelIndex& parent) const {
    if (!hasIndex(row, column, parent) || column < 0 || column >= ColCount) {
        return {};
    }
    // 扁平模型：parent 必须无效
    if (parent.isValid()) {
        return {};
    }
    const int entryRow = row - (hasParentNav_ ? 1 : 0);
    if (hasParentNav_ && row == 0) {
        return createIndex(row, column);  // ".." 导航行
    }
    if (entryRow < 0 || entryRow >= static_cast<int>(entries_.size())) {
        return {};
    }
    return createIndex(row, column);
}

QModelIndex RemoteFsModel::parent(const QModelIndex& child) const {
    (void)child;
    return {};  // 扁平模型：无父级
}

int RemoteFsModel::rowCount(const QModelIndex& parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return static_cast<int>(entries_.size()) + (hasParentNav_ ? 1 : 0);
}

int RemoteFsModel::columnCount(const QModelIndex& parent) const {
    (void)parent;
    return ColCount;
}

// ------------------------------ 数据 ------------------------------

QVariant RemoteFsModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid()) {
        return {};
    }
    const int row = index.row();
    if (hasParentNav_ && row == 0) {
        return dataForParentNav(index.column(), role);
    }
    const int entryRow = row - (hasParentNav_ ? 1 : 0);
    if (entryRow < 0 || entryRow >= static_cast<int>(entries_.size())) {
        return {};
    }
    return dataForRow(static_cast<std::size_t>(entryRow), index.column(), role);
}

QVariant RemoteFsModel::dataForParentNav(int column, int role) const {
    const QString upName = QStringLiteral("..");
    const std::string parentRaw = core::sftp::parentPathOf(pathRaw_);
    switch (role) {
    case Qt::DisplayRole:
        return column == ColName ? upName : QVariant();
    case Qt::DecorationRole:
        return column == ColName ? QStringLiteral("go-up") : QVariant();
    case RawNameRole:
        return QByteArray("..");
    case FullPathRole:
        return column == ColName ? QString::fromStdString(parentRaw) : QVariant();
    case IsDirRole:
        return true;
    case IsSymlinkRole:
        return false;
    case LinkDanglingRole:
        return false;
    case LinkTargetIsDirRole:
        return false;
    case SizeBytesRole:
    case MtimeRole:
    case PermissionsRole:
        // 数值 Role 按条目返回（与列无关）——代理模型以任意列索引（如列 0）
        // 查询也能取到正确数值；".."/目录无大小语义 → 0
        return qint64(0);
    case Qt::TextAlignmentRole:
        if (column == ColSize || column == ColMtime) {
            return int(Qt::AlignRight | Qt::AlignVCenter);
        }
        return QVariant();
    case Qt::ToolTipRole:
        return QStringLiteral("返回上一级目录");
    default:
        return QVariant();
    }
}

QVariant RemoteFsModel::dataForRow(std::size_t row, int column, int role) const {
    const RemoteFileEntry& e = entries_[row];
    switch (role) {
    case Qt::DisplayRole: {
        switch (column) {
        case ColName:
            return QString::fromStdString(e.displayName);
        case ColSize:
            if (e.isDirectory()) {
                return QStringLiteral("-");  // 目录大小显示 "-"（红线要求）
            }
            return formatSize(e.size);
        case ColMtime:
            if (e.mtimeSec == 0) {
                return QVariant();
            }
            return QDateTime::fromSecsSinceEpoch(static_cast<qint64>(e.mtimeSec))
                .toString(QStringLiteral("yyyy-MM-dd hh:mm"));
        case ColPermissions:
            return formatPermissions(e.isDirectory(), e.isSymlink(), e.permissions);
        case ColOwnerGroup: {
            // SFTP v3 常无 owner/group 字符串 → 回退 uid:gid
            if (!e.ownerName.empty() || !e.groupName.empty()) {
                return QString::fromStdString(e.ownerName) + QLatin1Char(':') +
                       QString::fromStdString(e.groupName);
            }
            return QString::fromLatin1("%1:%2")
                .arg(e.uid)
                .arg(e.gid);
            }
        default:
            return QVariant();
        }
    }
    case Qt::DecorationRole: {
        if (column != ColName) {
            return QVariant();
        }
        if (e.isSymlink()) {
            return e.linkDangling ? QStringLiteral("symlink-dangling")
                                  : QStringLiteral("symlink");
        }
        return e.isDirectory() ? QStringLiteral("folder") : QStringLiteral("file");
    }
    case RawNameRole:
        return QByteArray(e.rawName.data(), static_cast<qsizetype>(e.rawName.size()));
    case FullPathRole:
        return QString::fromStdString(core::sftp::joinRemotePath(pathRaw_, e.rawName));
    case IsDirRole:
        return e.isDirectory();
    case IsSymlinkRole:
        return e.isSymlink();
    case LinkDanglingRole:
        return e.linkDangling;
    case LinkTargetIsDirRole:
        return e.linkTargetIsDir;
    case SizeBytesRole:
        return qint64(e.isDirectory() ? 0 : e.size);
    case MtimeRole:
        return qint64(e.mtimeSec);
    case PermissionsRole:
        return uint(e.permissionBits());
    case Qt::TextAlignmentRole:
        if (column == ColSize || column == ColMtime) {
            return int(Qt::AlignRight | Qt::AlignVCenter);
        }
        return QVariant();
    case Qt::ToolTipRole: {
        QStringList lines;
        lines << (QStringLiteral("名称：") + QString::fromStdString(e.displayName));
        if (e.isSymlink()) {
            QString kind = e.linkDangling ? QStringLiteral("软链接（悬空）")
                                          : QStringLiteral("软链接");
            if (e.linkTargetRead) {
                kind += QStringLiteral(" → ") + QString::fromStdString(e.linkTarget);
            }
            lines << (QStringLiteral("类型：") + kind);
        } else if (e.isDirectory()) {
            lines << QStringLiteral("类型：目录");
        } else {
            lines << (QStringLiteral("大小：%1（%2 字节）")
                          .arg(formatSize(e.size))
                          .arg(e.size));
        }
        if (e.mtimeSec > 0) {
            lines << (QStringLiteral("修改时间：") +
                      QDateTime::fromSecsSinceEpoch(static_cast<qint64>(e.mtimeSec))
                          .toString(QStringLiteral("yyyy-MM-dd hh:mm")));
        }
        const QString permText = formatPermissions(e.isDirectory(), e.isSymlink(), e.permissions);
        const QString oct = QString::number(e.permissionBits(), 8).rightJustified(3, QLatin1Char('0'));
        lines << QStringLiteral("权限：%1 (%2)").arg(permText, oct);
        QString owner;
        if (!e.ownerName.empty() || !e.groupName.empty()) {
            owner = QString::fromStdString(e.ownerName) + QLatin1Char(':') +
                    QString::fromStdString(e.groupName);
        } else {
            owner = QStringLiteral("%1:%2").arg(e.uid).arg(e.gid);
        }
        lines << (QStringLiteral("属主/属组：") + owner);
        return lines.join(QLatin1Char('\n'));
    }
    default:
        return QVariant();
    }
}

QVariant RemoteFsModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return QVariant();
    }
    switch (section) {
    case ColName:         return QStringLiteral("名称");
    case ColSize:         return QStringLiteral("大小");
    case ColMtime:        return QStringLiteral("修改时间");
    case ColPermissions:  return QStringLiteral("权限");
    case ColOwnerGroup:   return QStringLiteral("属主/属组");
    default:              return QVariant();
    }
}

// ------------------------------ 纯格式化 ------------------------------

// static
QString RemoteFsModel::formatSize(std::uint64_t bytes) {
    static const char* kUnits[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    if (bytes < 1024ULL) {
        return QString::number(bytes) + QLatin1String(" B");
    }
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', 1) + QLatin1Char(' ') + QLatin1String(kUnits[unit]);
}

// static
QString RemoteFsModel::formatPermissions(bool isDir, bool isSymlink, std::uint32_t bits) {
    const char typeChar = isDir ? 'd' : (isSymlink ? 'l' : '-');
    QString out(1, QChar::fromLatin1(typeChar));
    out.reserve(10);
    for (int shift = 6; shift >= 0; shift -= 3) {
        const std::uint32_t tri = (bits >> shift) & 0x7u;
        out.push_back((tri & 0x4u) ? 'r' : '-');
        out.push_back((tri & 0x2u) ? 'w' : '-');
        out.push_back((tri & 0x1u) ? 'x' : '-');
    }
    return out;
}

} // namespace sshfm::ui
