#pragma once

// ============================================================================
// Phase 2 T2.1 — 本地文件系统面板（LocalFilePanel）
//
// 组成：路径导航栏（上一级 / 可编辑路径栏 / 刷新 / 桌面 / 下载 / 主目录）+
//       QFileSystemModel + 支持双向拖拽的 QTreeView。
// 拖拽协议：
//   - 拖出（本地 → 远端）：Qt 原生 file:// URLs（与外部资源管理器同通道）；
//   - 拖入（远端 → 本地）：自定义 MIME kRemoteItemsMimeType（JSON 数组，含 Base64
//     rawName / remotePath / isDir / sizeBytes，严守 rawName 原始字节保真红线）。
// ============================================================================

#include <QByteArray>
#include <QColor>
#include <QPixmap>
#include <QStringList>
#include <QWidget>

class QFileSystemModel;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QTreeView;

namespace sshfm::ui {

inline constexpr const char* kRemoteItemsMimeType = "application/x-sshfm-remote-items";

class LocalFilePanel : public QWidget {
    Q_OBJECT
public:
    explicit LocalFilePanel(QWidget* parent = nullptr);

    QString currentPath() const;
    void setCurrentPath(const QString& path);
    void goUp();
    void refresh();

    /// 返回选中的本地文件/文件夹绝对路径（去重第 0 列）。
    QStringList selectedPaths() const;

    /// 设置面板背景图与不透明度（0..100%，空路径清除）。
    void setBackgroundTheme(const QColor& baseColor, const QString& imagePath, int opacityPercent);

    /// 测试访问器
    QTreeView* viewForTest() const noexcept { return view_; }
    QLineEdit* pathEditForTest() const noexcept { return pathEdit_; }
    QFileSystemModel* modelForTest() const noexcept { return model_; }

signals:
    void fileActivated(const QString& localPath);
    void uploadRequested(const QStringList& localPaths);
    void remoteItemsDropped(const QByteArray& mimePayload, const QString& targetLocalDir);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void setupUi();
    void applyNameFilter();
    void runRecursiveSearch();
    void onSearchResultActivated(QListWidgetItem* item);
    void onActivated(const QModelIndex& index);
    void onPathEntered();
    void showContextMenu(const QPoint& pos);

    QFileSystemModel* model_ = nullptr;
    QTreeView* view_ = nullptr;
    QLineEdit* pathEdit_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QPushButton* btnFind_ = nullptr;
    QWidget* searchPanel_ = nullptr;
    QLabel* searchHeader_ = nullptr;
    QListWidget* searchList_ = nullptr;
    QPushButton* btnUp_ = nullptr;
    QPushButton* btnRefresh_ = nullptr;
    QString currentPath_;
    QColor bgColor_;
    QPixmap bgPixmap_;
    int bgOpacity_ = 0;
};

} // namespace sshfm::ui
