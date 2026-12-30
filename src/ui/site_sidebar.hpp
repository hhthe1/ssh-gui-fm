#pragma once

// ============================================================================
// Phase 2 T2.1 — 常驻可折叠站点管理侧栏（SiteSidebar）
//
// 职责：
//   - 展示三组条目：已保存站点（ProfileStore）、常用远程书签（remote_bookmarks）、
//     ~/.ssh/config 导入主机；
//   - 双击直连已保存站点 / SSH Config 主机；双击书签跳转远端目录；
//   - 右键菜单：
//       已保存站点：连接 / 编辑... / 设为或取消启动自动连接 / 删除
//       SSH Config 主机：连接 / 编辑并连接...
//       书签：跳转到此路径 / 删除书签
//   - 不直接持有 SessionController：通过信号交给 MainWindow 编排。
// ============================================================================

#include <QColor>
#include <QPixmap>
#include <QWidget>

#include <string>
#include <vector>

#include "core/ssh/ssh_config.hpp"

class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace sshfm::core::profile {
class ProfileStore;
class WinCredStore;
}

namespace sshfm::ui {

class SiteSidebar : public QWidget {
    Q_OBJECT
public:
    explicit SiteSidebar(core::profile::ProfileStore* store,
                         core::profile::WinCredStore* creds,
                         QWidget* parent = nullptr);

    /// 刷新已保存站点、书签与 ~/.ssh/config 列表（保留分组展开态）。
    void reload(const std::vector<core::ssh::SshConfigHost>& sshHosts);
    /// 便捷刷新：使用上次传入的 sshHosts（无则重新扫描默认 ~/.ssh/config）。
    void reload();

    /// 设置侧边栏背景图与不透明度（0..100%，空路径清除）。
    void setBackgroundTheme(const QColor& baseColor, const QString& imagePath, int opacityPercent);

    /// 测试访问器
    QTreeWidget* treeForTest() const noexcept { return tree_; }

signals:
    void connectProfileRequested(const QString& profileName);
    void editProfileRequested(const QString& profileName);
    void newSiteRequested();
    void connectSshHostRequested(const QString& alias);
    void editSshHostRequested(const QString& alias);
    void navigateBookmarkRequested(const QString& remotePath);
    void collapseRequested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    enum class ItemKind : int { Group = 0, Profile, SshHost, Bookmark };

    void setupUi();
    void onItemActivated(QTreeWidgetItem* item, int column);
    void showContextMenu(const QPoint& pos);
    void deleteProfile(const QString& profileName);
    void toggleAutoConnect(const QString& profileName, bool enable);
    void deleteBookmark(int bookmarkId);

    core::profile::ProfileStore* store_ = nullptr;
    core::profile::WinCredStore* creds_ = nullptr;
    std::vector<core::ssh::SshConfigHost> sshHosts_;

    QTreeWidget* tree_ = nullptr;
    QPushButton* btnNew_ = nullptr;
    QPushButton* btnRefresh_ = nullptr;
    QPushButton* btnCollapse_ = nullptr;
    QColor bgColor_;
    QPixmap bgPixmap_;
    int bgOpacity_ = 0;
};

} // namespace sshfm::ui
