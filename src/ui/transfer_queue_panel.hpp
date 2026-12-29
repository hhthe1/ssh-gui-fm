#pragma once

// ============================================================================
// Phase 1 T1.6 — 底部传输队列面板（可折叠）
//
// 领导 T1.6 指令：窗口底部增加可折叠的传输队列面板（文件名、上传/下载方向、
// 进度条、已传/总字节、状态与取消按钮）。
//
// 职责边界：纯展示 + 取消请求信号——任务编排/取消标志持有在 MainWindow
// （postTransferTask + shared_ptr<atomic_bool>）。进度更新由 MainWindow 节流
// （≥100ms）后经 QueuedConnection 调入本面板（仅主线程触碰 widget）。
// ============================================================================

#include <QWidget>

#include <cstdint>
#include <memory>
#include <vector>

class QProgressBar;
class QPushButton;
class QLabel;
class QScrollArea;
class QVBoxLayout;

namespace sshfm::ui {

class TransferQueuePanel : public QWidget {
    Q_OBJECT
public:
    enum class Direction { Upload, Download };
    enum class JobState { Queued, Running, Done, Cancelled, Failed };

    explicit TransferQueuePanel(QWidget* parent = nullptr);

    /// 添加任务行，返回任务 id（后续更新键）。totalBytes=0 → 总量未知（目录）。
    int addJob(const QString& name, Direction dir, std::uint64_t totalBytes);

    /// 进度更新（transferred 字节；total=0 时进度条显示忙碌指示）。
    void updateProgress(int jobId, std::uint64_t transferred);

    /// 状态落定 + 状态文本（失败原因/取消/完成）。
    void setJobState(int jobId, JobState state, const QString& detail = QString());

    /// 删除单条已结束的记录（Queued/Running 忽略，防止误删进行中任务）。
    void removeJob(int jobId);

    /// 清空所有已结束（Done/Cancelled/Failed）的记录（进行中的任务保留）。
    void clearFinishedJobs();

    /// 是否存在未落定（Queued/Running）任务。
    bool hasActiveJobs() const;

    /// 是否存在可清除的已结束记录。
    bool hasClearableJobs() const;

signals:
    void cancelRequested(int jobId);
    void retryRequested(int jobId);
    void jobRemoved(int jobId);

private:
    struct Row {
        int id = -1;
        QWidget* widget = nullptr;
        QLabel* nameLabel = nullptr;
        QLabel* dirLabel = nullptr;
        QProgressBar* bar = nullptr;
        QLabel* bytesLabel = nullptr;
        QLabel* statusLabel = nullptr;
        QPushButton* retryBtn = nullptr;
        QPushButton* cancelBtn = nullptr;
        QPushButton* removeBtn = nullptr;
        std::uint64_t totalBytes = 0;
        JobState state = JobState::Queued;
    };

    Row* findRow(int jobId);
    void toggleCollapsed();
    void updateHeaderTitle();
    void updateFooterState();
    void updateExpandedHeight();  // 展开态面板高度：随行数收缩、列表区封顶 160px（少量任务避免大段空白）

    QLabel* headerTitle_ = nullptr;
    QPushButton* collapseBtn_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QWidget* rowsContainer_ = nullptr;
    QVBoxLayout* rowsLayout_ = nullptr;
    QWidget* footer_ = nullptr;
    QPushButton* clearAllBtn_ = nullptr;
    std::vector<std::unique_ptr<Row>> rows_;
    int nextJobId_ = 0;  // 单调递增 ID：删除行后不复用/不移位
    bool collapsed_ = false;  // 构造末 toggleCollapsed() → 初始折叠（标题行保持可见）
};

} // namespace sshfm::ui
