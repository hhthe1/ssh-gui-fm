#pragma once

// ============================================================================
// Phase 1 T1.4 — RemoteFsProxyModel：RemoteFsModel 的排序/过滤代理
//
// 规格（领导 T1.4 指令）：
//   - 目录优先（Directories First）；
//   - ".." 导航项永远置顶，不参与升降序翻转——实现要点：配对比较中「一方为
//     '..'」时恒返回 true（up 元素对任何元素恒为"更小"），升序/降序（基类对
//     lessThan 结果做对称翻转）下都钉在首行；
//   - 大小（SizeBytesRole）/时间（MtimeRole）/权限（PermissionsRole）按数值
//     排序而非字符串；名称按原始字节（RawNameRole QByteArray 无符号字典序）；
//   - 按名称即时过滤（setFilterText，空 = 不过滤；".." 永保留）。
//
// 排序列跟踪：QSortFilterProxyModel 不公开当前排序列，视图层（T1.5）应把表头
// 排序信号接入本类 setSortColumn（内部记录列号并转调基类 sort）。
// ============================================================================

#include <QSortFilterProxyModel>

#include <QString>

namespace sshfm::ui {

class RemoteFsProxyModel : public QSortFilterProxyModel {
    Q_OBJECT
public:
    explicit RemoteFsProxyModel(QObject* parent = nullptr);

    /// 设置排序列并触发基类排序（视图层表头排序的唯一接入口）。
    /// column 语义同 RemoteFsModel::Column（0 名称 / 1 大小 / 2 时间 / 3 权限 / 4 属主）。
    void setSortColumn(int column, Qt::SortOrder order = Qt::AscendingOrder);

    /// 即时名称过滤（大小写不敏感包含匹配；空串 = 关闭过滤；".." 行永保留）。
    void setFilterText(const QString& text);
    QString filterText() const { return filterText_; }

protected:
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;

private:
    int sortColumn_ = 0;      // 跟踪的排序列（默认名称）
    // ".." 钉顶规则的方向感知所需（setSortColumn 是视图层唯一排序接入口，
    // 直接调基类 sort() 会绕过跟踪——T1.5 表头排序必须经本类 setSortColumn）
    Qt::SortOrder sortOrder_ = Qt::AscendingOrder;
    QString filterText_;      // 当前过滤文本
};

} // namespace sshfm::ui