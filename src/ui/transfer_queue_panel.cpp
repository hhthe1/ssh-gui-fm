#include "ui/transfer_queue_panel.hpp"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QFrame>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>

namespace sshfm::ui {

namespace {

QString dirText(TransferQueuePanel::Direction d) {
    return d == TransferQueuePanel::Direction::Upload
               ? QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "↑ 上传")
               : QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "↓ 下载");
}

QString stateText(TransferQueuePanel::JobState s) {
    switch (s) {
    case TransferQueuePanel::JobState::Queued:   return QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "排队中");
    case TransferQueuePanel::JobState::Running:  return QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "传输中");
    case TransferQueuePanel::JobState::Done:     return QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "完成");
    case TransferQueuePanel::JobState::Cancelled:return QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "已取消");
    case TransferQueuePanel::JobState::Failed:   return QCoreApplication::translate("sshfm::ui::TransferQueuePanel", "失败");
    }
    return {};
}

QString formatBytes(std::uint64_t n) {
    // 与 RemoteFsModel::formatSize 同口径（1024 进制）——独立实现避免 UI 组件互依
    static const char* kUnits[] = {"B", "KB", "MB", "GB", "TB"};
    if (n < 1024ULL) {
        return QString::number(n) + QLatin1String(" B");
    }
    double v = static_cast<double>(n);
    int unit = 0;
    while (v >= 1024.0 && unit < 4) {
        v /= 1024.0;
        ++unit;
    }
    return QString::number(v, 'f', 1) + QLatin1Char(' ') + QLatin1String(kUnits[unit]);
}

} // namespace

TransferQueuePanel::TransferQueuePanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("TransferQueuePanel"));

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // ---- 标题行（折叠开关）----
    auto* header = new QWidget(this);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(8, 4, 8, 4);
    headerTitle_ = new QLabel(header);
    headerTitle_->setText(tr("传输队列"));
    collapseBtn_ = new QPushButton(QStringLiteral("▲"), header);  // 展开态符号
    collapseBtn_->setFlat(true);
    collapseBtn_->setToolTip(tr("折叠/展开传输队列"));
    collapseBtn_->setFixedWidth(28);
    headerLayout->addWidget(headerTitle_, 1);
    headerLayout->addWidget(collapseBtn_);
    outer->addWidget(header);

    connect(collapseBtn_, &QPushButton::clicked, this, &TransferQueuePanel::toggleCollapsed);

    // ---- 任务行容器（滚动）----
    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setFrameShape(QFrame::NoFrame);
    rowsContainer_ = new QWidget(scroll_);
    rowsLayout_ = new QVBoxLayout(rowsContainer_);
    rowsLayout_->setContentsMargins(8, 2, 8, 2);
    rowsLayout_->setSpacing(4);
    scroll_->setWidget(rowsContainer_);
    outer->addWidget(scroll_, 1);

    // ---- 底部操作栏（清空所有记录）----
    footer_ = new QWidget(this);
    auto* footerLayout = new QHBoxLayout(footer_);
    footerLayout->setContentsMargins(8, 2, 8, 4);
    footerLayout->addStretch(1);
    clearAllBtn_ = new QPushButton(tr("清空所有记录"), footer_);
    clearAllBtn_->setFlat(true);
    clearAllBtn_->setToolTip(tr("清空已结束的传输记录（进行中的任务保留）"));
    footerLayout->addWidget(clearAllBtn_);
    outer->addWidget(footer_);

    connect(clearAllBtn_, &QPushButton::clicked, this, &TransferQueuePanel::clearFinishedJobs);

    updateHeaderTitle();
    updateFooterState();
    toggleCollapsed();  // 初始折叠
}

int TransferQueuePanel::addJob(const QString& name, Direction dir, std::uint64_t totalBytes) {
    auto row = std::make_unique<Row>();
    Row* r = row.get();
    const int jobId = nextJobId_++;
    r->id = jobId;
    r->totalBytes = totalBytes;

    auto* rowWidget = new QWidget(rowsContainer_);
    r->widget = rowWidget;
    auto* h = new QHBoxLayout(rowWidget);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(8);

    r->nameLabel = new QLabel(name, rowWidget);
    r->dirLabel = new QLabel(dirText(dir), rowWidget);
    r->bar = new QProgressBar(rowWidget);
    r->bar->setFixedWidth(160);
    r->bar->setRange(0, 1000);
    if (totalBytes == 0) {
        r->bar->setRange(0, 0);  // 总量未知 → 忙碌指示
    }
    r->bytesLabel = new QLabel(rowWidget);
    r->bytesLabel->setMinimumWidth(110);
    r->statusLabel = new QLabel(stateText(r->state), rowWidget);
    r->retryBtn = new QPushButton(tr("重试"), rowWidget);
    r->retryBtn->setFixedWidth(48);
    r->retryBtn->setVisible(false);
    r->retryBtn->setEnabled(false);
    r->retryBtn->setToolTip(tr("按原源路径与目标路径重新入队传输"));
    r->cancelBtn = new QPushButton(tr("取消"), rowWidget);
    r->cancelBtn->setFixedWidth(56);
    r->removeBtn = new QPushButton(QStringLiteral("×"), rowWidget);
    r->removeBtn->setFixedWidth(24);
    r->removeBtn->setFlat(true);
    r->removeBtn->setEnabled(false);  // 任务进行中禁用，避免误删
    r->removeBtn->setToolTip(tr("删除此记录（传输中请先取消）"));

    connect(r->retryBtn, &QPushButton::clicked, this, [this, jobId] {
        emit retryRequested(jobId);
    });
    connect(r->cancelBtn, &QPushButton::clicked, this, [this, jobId] {
        emit cancelRequested(jobId);
    });
    connect(r->removeBtn, &QPushButton::clicked, this, [this, jobId] {
        removeJob(jobId);
    });

    h->addWidget(r->nameLabel, 1);
    h->addWidget(r->dirLabel);
    h->addWidget(r->bar);
    h->addWidget(r->bytesLabel);
    h->addWidget(r->statusLabel);
    h->addWidget(r->retryBtn);
    h->addWidget(r->cancelBtn);
    h->addWidget(r->removeBtn);
    rowsLayout_->addWidget(rowWidget);
    rows_.push_back(std::move(row));

    updateHeaderTitle();
    updateFooterState();
    if (collapsed_) {
        toggleCollapsed();  // 新任务自动展开（领导口径：可见进度）→ 内部按行数刷新高度
    } else {
        updateExpandedHeight();  // 已展开：随行数收缩/增长
    }
    return jobId;
}

TransferQueuePanel::Row* TransferQueuePanel::findRow(int jobId) {
    for (const auto& r : rows_) {
        if (r->id == jobId) {
            return r.get();
        }
    }
    return nullptr;
}

void TransferQueuePanel::updateProgress(int jobId, std::uint64_t transferred) {
    Row* r = findRow(jobId);
    if (r == nullptr) {
        return;
    }
    if (r->state == JobState::Done || r->state == JobState::Failed ||
        r->state == JobState::Cancelled) {
        return;  // 终态不再更新
    }
    if (r->state != JobState::Running) {
        r->state = JobState::Running;
        r->statusLabel->setText(stateText(JobState::Running));
    }
    if (r->totalBytes > 0) {
        if (r->bar->maximum() != 1000) {
            r->bar->setRange(0, 1000);
        }
        const int permille = static_cast<int>(
            std::min<std::uint64_t>(1000, transferred * 1000 / r->totalBytes));
        r->bar->setValue(permille);
        r->bytesLabel->setText(formatBytes(transferred) + QLatin1String(" / ") +
                               formatBytes(r->totalBytes));
    } else {
        r->bytesLabel->setText(formatBytes(transferred));
    }
}

void TransferQueuePanel::setJobState(int jobId, JobState state, const QString& detail) {
    Row* r = findRow(jobId);
    if (r == nullptr) {
        return;
    }
    r->state = state;
    const bool active = (state == JobState::Queued || state == JobState::Running);
    const bool retryable = (state == JobState::Failed || state == JobState::Cancelled);
    r->retryBtn->setVisible(retryable);
    r->retryBtn->setEnabled(retryable);
    r->cancelBtn->setEnabled(active);
    r->removeBtn->setEnabled(!active);
    r->removeBtn->setToolTip(active ? tr("删除此记录（传输中请先取消）") : tr("删除此记录"));
    QString text = stateText(state);
    if (!detail.isEmpty()) {
        text += QLatin1Char(' ');
        text += detail;
    }
    r->statusLabel->setText(text);
    if (state == JobState::Running) {
        if (r->totalBytes == 0 || r->bar->value() == 0) {
            r->bar->setRange(0, 0);  // 尚无字节进度时显示忙碌动画（如 SCP 握手/目录传输）
        }
    } else if (state == JobState::Done) {
        r->bar->setRange(0, 1000);  // 从忙碌指示（totalBytes==0：目录/0 字节）切回满格
        r->bar->setValue(1000);
        if (r->totalBytes > 0) {
            r->bytesLabel->setText(formatBytes(r->totalBytes) + QLatin1String(" / ") +
                                   formatBytes(r->totalBytes));
        }
    } else if (state == JobState::Failed || state == JobState::Cancelled) {
        r->bar->setRange(0, 1000);  // 从忙碌指示恢复
    }
    updateHeaderTitle();
    updateFooterState();
}

void TransferQueuePanel::removeJob(int jobId) {
    const auto it = std::find_if(rows_.begin(), rows_.end(), [jobId](const auto& r) {
        return r->id == jobId;
    });
    if (it == rows_.end()) {
        return;
    }
    const JobState st = (*it)->state;
    if (st == JobState::Queued || st == JobState::Running) {
        return;  // 进行中不允许直接删除
    }
    QWidget* w = (*it)->widget;
    rowsLayout_->removeWidget(w);
    rows_.erase(it);
    if (w != nullptr) {
        w->deleteLater();  // 按钮 clicked 槽内异步销毁，防止悬垂指针
    }
    emit jobRemoved(jobId);
    updateHeaderTitle();
    updateFooterState();
    if (rows_.empty() && !collapsed_) {
        toggleCollapsed();  // 全部删空后自动折叠
    } else if (!collapsed_) {
        updateExpandedHeight();
    }
}

void TransferQueuePanel::clearFinishedJobs() {
    std::vector<int> removedIds;
    for (auto it = rows_.begin(); it != rows_.end();) {
        const JobState st = (*it)->state;
        if (st == JobState::Queued || st == JobState::Running) {
            ++it;
            continue;
        }
        removedIds.push_back((*it)->id);
        QWidget* w = (*it)->widget;
        rowsLayout_->removeWidget(w);
        it = rows_.erase(it);
        if (w != nullptr) {
            w->deleteLater();
        }
    }
    if (removedIds.empty()) {
        return;
    }
    for (int id : removedIds) {
        emit jobRemoved(id);
    }
    updateHeaderTitle();
    updateFooterState();
    if (rows_.empty() && !collapsed_) {
        toggleCollapsed();
    } else if (!collapsed_) {
        updateExpandedHeight();
    }
}

bool TransferQueuePanel::hasActiveJobs() const {
    for (const auto& r : rows_) {
        if (r->state == JobState::Queued || r->state == JobState::Running) {
            return true;
        }
    }
    return false;
}

bool TransferQueuePanel::hasClearableJobs() const {
    for (const auto& r : rows_) {
        if (r->state != JobState::Queued && r->state != JobState::Running) {
            return true;
        }
    }
    return false;
}

void TransferQueuePanel::toggleCollapsed() {
    collapsed_ = !collapsed_;
    scroll_->setVisible(!collapsed_);
    footer_->setVisible(!collapsed_ && !rows_.empty());
    // 折叠态保留标题行（≈30px）——否则展开按钮不可见、无法再展开
    if (collapsed_) {
        setFixedHeight(30);
    } else {
        updateExpandedHeight();
    }
    collapseBtn_->setText(collapsed_ ? QStringLiteral("▼") : QStringLiteral("▲"));
}

void TransferQueuePanel::updateFooterState() {
    const bool hasRows = !rows_.empty();
    clearAllBtn_->setEnabled(hasClearableJobs());
    if (!collapsed_) {
        footer_->setVisible(hasRows);
    }
}

void TransferQueuePanel::updateExpandedHeight() {
    // 列表区高度 = 行数 × 行高 + 边距/间距，封顶 160px（超出滚动）：少量任务时面板
    // 收缩，避免仅 1 条任务时底部大段空白（实机反馈）。
    constexpr int kRowHeight = 30;       // 单行近似高度（按钮/进度条主导）
    constexpr int kMaxListHeight = 160;  // 列表区上限
    constexpr int kFooterHeight = 28;    // 底部「清空所有记录」栏高度
    const int n = static_cast<int>(rows_.size());
    const int contentH =
        (n > 0) ? (4 + (n - 1) * 4 + n * kRowHeight) : 0;  // 边距(2+2) + 行距(4)
    const int footerH = (n > 0) ? kFooterHeight : 0;
    setFixedHeight(30 + std::min(contentH, kMaxListHeight) + footerH);
}

void TransferQueuePanel::updateHeaderTitle() {
    int active = 0;
    for (const auto& r : rows_) {
        if (r->state == JobState::Queued || r->state == JobState::Running) {
            ++active;
        }
    }
    headerTitle_->setText(active > 0 ? tr("传输队列（%1 个进行中）").arg(active)
                                     : tr("传输队列"));
}

} // namespace sshfm::ui
