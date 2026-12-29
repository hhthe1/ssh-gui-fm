#include "ui/models/remote_fs_proxy_model.hpp"

#include <QByteArray>

#include "ui/models/remote_fs_model.hpp"

namespace sshfm::ui {

RemoteFsProxyModel::RemoteFsProxyModel(QObject* parent) : QSortFilterProxyModel(parent) {
    // 静态过滤即可：模型数据由 appendEntries/setPath 显式驱动（T1.5 导航流程）
    setDynamicSortFilter(false);
}

void RemoteFsProxyModel::setSortColumn(int column, Qt::SortOrder order) {
    sortColumn_ = column;
    sortOrder_ = order;
    sort(column, order);  // 基类排序（内部用本类 lessThan；降序翻转由基类处理）
}

void RemoteFsProxyModel::setFilterText(const QString& text) {
    if (filterText_ == text) {
        return;
    }
    // Qt 6.11：invalidateFilter() 已弃用（C4996）→ begin/endFilterChange 包裹变更
    beginFilterChange();
    filterText_ = text;
    endFilterChange();  // 默认 Direction::Both：重估过滤（invalidateFilter 的替代）
}

// ------------------------------ 排序 ------------------------------

namespace {

// lessThan 收到的索引坐标可能是源模型或代理模型（Qt 版本间行为差异）——
// 以 model() 判别并显式映射到源模型，双保险。
QModelIndex toSourceIndex(const QSortFilterProxyModel* proxy, const QModelIndex& idx) {
    if (idx.isValid() && idx.model() == proxy) {
        return proxy->mapToSource(idx);
    }
    return idx;
}

bool isParentNavRow(const QModelIndex& sourceIndex) {
    return sourceIndex.data(RemoteFsModel::RawNameRole).toByteArray() == QByteArray("..");
}

} // namespace

bool RemoteFsProxyModel::lessThan(const QModelIndex& left, const QModelIndex& right) const {
    const QModelIndex l = toSourceIndex(this, left);
    const QModelIndex r = toSourceIndex(this, right);
    if (!l.isValid() || !r.isValid()) {
        return l.isValid();
    }

    const bool lUp = isParentNavRow(l);
    const bool rUp = isParentNavRow(r);
    // ".." 钉顶红线（方向感知）：
    //   基类升序比较 cmp(a,b)=lessThan(a,b)；降序为参数交换或结果取反（两种机制
    //   推导结论一致）——钉顶规则必须随跟踪的排序方向返回：
    //     升序：lessThan(up,n)=true（up 在前）；
    //     降序：lessThan(n,up)=true（交换机制下 cmp(up,n)=lessThan(n,up)=true）。
    //   注意：不可用「一方为 up 恒 true」——那会同时使 lessThan(up,n) 与
    //   lessThan(n,up) 为 true，破坏严格弱序，stable_sort 结果不定（T1.4 调试
    //   实证：'..' 随机落位）。
    if (lUp != rUp) {
        return (sortOrder_ == Qt::AscendingOrder) ? lUp : rUp;
    }
    if (lUp && rUp) {
        return false;
    }

    // 目录优先（升序目录在前；降序由基类翻转 → 文件在前，规格仅钉 ".."）
    const bool lDir = l.data(RemoteFsModel::IsDirRole).toBool();
    const bool rDir = r.data(RemoteFsModel::IsDirRole).toBool();
    if (lDir != rDir) {
        return lDir;
    }

    // 同类（同目录性）后按排序列的键比较（升序语义；降序翻转由基类负责）。
    // 数值键相等时落入末尾的名称字节序 tie-break —— 保证全序与确定性
    // （否则 stable_sort 保持源序，同秒 mtime/同大小条目的顺序随 readdir 漂移）。
    switch (sortColumn_) {
    case RemoteFsModel::ColSize: {
        const qint64 lSize = l.data(RemoteFsModel::SizeBytesRole).toLongLong();
        const qint64 rSize = r.data(RemoteFsModel::SizeBytesRole).toLongLong();
        if (lSize != rSize) {
            return lSize < rSize;
        }
        break;  // 相等 → 名称 tie-break
    }
    case RemoteFsModel::ColMtime: {
        const qint64 lMtime = l.data(RemoteFsModel::MtimeRole).toLongLong();
        const qint64 rMtime = r.data(RemoteFsModel::MtimeRole).toLongLong();
        if (lMtime != rMtime) {
            return lMtime < rMtime;
        }
        break;
    }
    case RemoteFsModel::ColPermissions: {
        const uint lPerm = l.data(RemoteFsModel::PermissionsRole).toUInt();
        const uint rPerm = r.data(RemoteFsModel::PermissionsRole).toUInt();
        if (lPerm != rPerm) {
            return lPerm < rPerm;
        }
        break;
    }
    case RemoteFsModel::ColOwnerGroup: {
        const QString lOwner = l.data(Qt::DisplayRole).toString();
        const QString rOwner = r.data(Qt::DisplayRole).toString();
        if (lOwner != rOwner) {
            return lOwner < rOwner;
        }
        break;
    }
    case RemoteFsModel::ColName:
    default:
        break;
    }

    // 名称：原始字节无符号字典序（红线：非字符串/区域设置排序；亦为数值排序的 tie-break）
    const QByteArray lRaw = l.data(RemoteFsModel::RawNameRole).toByteArray();
    const QByteArray rRaw = r.data(RemoteFsModel::RawNameRole).toByteArray();
    return lRaw < rRaw;  // QByteArray operator<：无符号字典序
}

// ------------------------------ 过滤 ------------------------------

bool RemoteFsProxyModel::filterAcceptsRow(int sourceRow,
                                          const QModelIndex& sourceParent) const {
    if (filterText_.isEmpty()) {
        return true;
    }
    const QModelIndex idx = sourceModel()->index(sourceRow, 0, sourceParent);
    const QByteArray raw = idx.data(RemoteFsModel::RawNameRole).toByteArray();
    if (raw == QByteArray("..")) {
        return true;  // 导航项永保留
    }
    // 过滤按展示名文本匹配（QString 无法承载任意字节；操作路径不走过滤结果，
    // 走 RawNameRole——红线不受影响）
    const QString name = QString::fromUtf8(raw);
    return name.contains(filterText_, Qt::CaseInsensitive);
}

} // namespace sshfm::ui
