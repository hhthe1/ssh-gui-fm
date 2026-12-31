#pragma once

// ============================================================================
// Phase 1 T1.5 — MainWindow：单栏文件视图 + 面包屑路径栏 + 连接流程接线 +
// 右键菜单/快捷键
//
// 领导 T1.5 指令（phase1 施工日志 §4.5）：
//   - 单栏文件视图：QTreeView + RemoteFsProxyModel + RemoteFsModel；
//   - 面包屑路径栏：点击跳转；展示文本 UTF-8 有损清洗（非法字节 → U+FFFD），
//     **导航一律用原始字节**（红线：RawNameRole/joinCurrentPath）；
//   - 连接流程接线：ConnectDialog → SessionController::connectToHost（TOFU/认证
//     弹窗经 QtAuthBridge）→ sftpReady → canonicalize(".") 初始目录 → listDir
//     分批投喂（批 1,000）；
//   - 右键菜单/快捷键：F5 刷新 / F2 重命名 / Delete 删除 / F7 新建文件夹 /
//     Ctrl+C 复制路径 / Ctrl+V（传输属 T2.5，状态栏提示）/ Backspace 上一级 /
//     双击或 Enter 进入目录（目录或 LinkTargetIsDir 软链接）；
//   - 表头排序**必须经 RemoteFsProxyModel::setSortColumn**（T1.4 红线：视图内建
//     sort() 直调代理基类会绕过 ".." 方向感知钉顶的排序跟踪——sortIndicatorChanged
//     经 QTimer::singleShot(0) 延迟到事件循环末尾补一次 setSortColumn，确保
//     跟踪与最终排序一致，无论视图内建排序先于或后于信号槽执行）；
//   - DecorationRole 主题图标名 → QIcon::fromTheme（委托 initStyleOption 映射；
//     Windows 无图标主题时回退 QStyle 标准图标）。
//
// rawName 保真红线（T1.4）：所有操作路径经 model_->joinCurrentPath(RawNameRole)
// 构造后**捕获进异步 body**（调用方线程局部，杜绝回调期模型状态漂移）；
// FullPathRole 仅展示（剪贴板/确认框），不承担操作语义。
//
// 断开竞态防护：异步 SFTP 任务的 onDone 先校验 controller 状态——断开时
// enterDisconnected 已 join 循环线程，但已运行完的任务其回投事件可能晚于
// connectionStateChanged 到达，须丢弃过期结果（防已断开的目录复活）。
// ============================================================================

#include <QMainWindow>
#include <QModelIndex>
#include <QPointer>
#include <QProcess>

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ssh/session_thread.hpp"  // TaskStatus（finishOperation 签名）
#include "core/profile/profile_store.hpp"

class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPropertyAnimation;
class QPushButton;
class QSplitter;
class QTabWidget;
class QTimer;
class QUrl;
class QScrollArea;
class QToolButton;
class QTreeView;
class QAction;
class QWidget;

namespace sshfm::ui {

class AutoUpdater;
class LocalFilePanel;
class PreviewEditorPanel;
class SiteSidebar;
class ThemedBgWidget;
class TransferQueuePanel;
class TunnelManager;
class RemoteFsModel;
class RemoteFsProxyModel;
class SessionController;
struct AutoReconnectSettings;
struct ConnectParams;
struct ThemeSettings;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    /// 状态查询（测试/未来插件用）：当前是否已连接且 SFTP 就绪。
    bool isConnected() const;

    // ---- 测试接缝（仅 Qt 自动化回归用——实机缺陷：选区→动作状态同步；
    //      生产代码不得调用） ----
    /// 模拟「已连接 + SFTP 就绪」状态（回归测试无需真实 sshd）。
    void setSimulatedConnectionForTest(bool on);
    /// 回归断言访问器：model/view/四个文件动作 QAction。
    RemoteFsModel* modelForTest() const { return model_; }
    QTreeView* viewForTest() const { return view_; }
    QAction* downloadActionForTest() const { return actDownloadLocal_; }
    QAction* renameActionForTest() const { return actRename_; }
    QAction* deleteActionForTest() const { return actDelete_; }
    QAction* chmodActionForTest() const { return actChmod_; }
    QAction* zipActionForTest() const { return actZipSelected_; }
    QAction* extractActionForTest() const { return actExtractArchive_; }
    // Phase 2 T2.1 回归访问器
    QSplitter* splitterForTest() const { return mainSplitter_; }
    QTabWidget* leftTabsForTest() const { return leftTabs_; }
    SiteSidebar* siteSidebarForTest() const { return siteSidebar_; }
    LocalFilePanel* localPanelForTest() const { return localPanel_; }
    PreviewEditorPanel* previewPanelForTest() const { return previewPanel_; }
    QAction* toggleSidebarActionForTest() const { return actToggleSidebar_; }
    QAction* saveEditorActionForTest() const { return actSaveEditor_; }
    QAction* openPreviewActionForTest() const { return actOpenPreview_; }
    QAction* openTerminalActionForTest() const { return actOpenTerminal_; }
    QAction* downloadToLocalActionForTest() const { return actDownloadToLocalPanel_; }
    QAction* addBookmarkActionForTest() const { return actAddBookmark_; }
    core::profile::ProfileStore* profileStoreForTest() const { return profileStore_.get(); }
    /// 供 Qt 回归验证远端→本地 MIME 拖拽下载与书签持久化
    void handleRemoteItemsDroppedForTest(const QByteArray& payload, const QString& targetLocalDir);
    /// 供 Qt 回归验证本地/远端书签快捷入口刷新
    void reloadSidebarForTest();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void setupUi();
    void setupActions();
    void setupConnections();

    // ---- 连接流程 ----
    void onConnectRequested();
    void openConnectDialogWithSelection(const QString& profileName, const QString& sshAlias);
    void connectToProfile(const QString& profileName);
    void connectToSshHost(const QString& alias);
    void tryAutoConnect();
    void saveWorkspaceFolders();
    void restoreLocalFolder();
    std::string currentRemoteDirSettingKey() const;
    std::string currentCredentialKey() const;
    void loadJumpHopSecrets(ConnectParams& params);
    void onDisconnectRequested();
    void onConnectionStateChanged();
    void onSftpReady();
    /// 连接/认证/SFTP 初始化失败：spdlog 完整日志 + QMessageBox::warning 显式弹窗
    /// （T1.5 实机 Bug 修复：状态栏会被 Disconnected 分支覆盖为「未连接」，
    /// 失败原因禁止仅写状态栏）。
    void onSessionError(const QString& message);

    // ---- 导航 / 加载 ----
    void navigateTo(const std::string& pathRaw);
    void refreshCurrent();
    void goToParent();
    void onActivated(const QModelIndex& index);
    void rebuildBreadcrumb();

    // ---- 文件操作 ----
    void newFolder();
    void renameSelected();
    void deleteSelected();
    void chmodSelected();
    void zipSelected();
    void extractSelectedArchive();
    void copySelectedPath();
    void onPasteRequested();

    // ---- 右侧文本编辑 / 图片阅览 ----
    void openSelectedRemoteInEditor();
    void openLocalFileInEditor(const QString& localPath, bool forceReload = false);
    void openRemoteFileInEditor(const std::string& remotePath, const QString& displayName,
                                std::uint64_t expectedBytes, std::uint32_t remoteMode,
                                bool forceReload = false);
    void saveCurrentEditorFile();
    void reloadCurrentEditorFile();
    void runRemoteRecursiveSearch();
    void onRemoteSearchResultActivated(QListWidgetItem* item);

    // ---- 外部终端、设置、隧道、主题与自动更新 ----
    void openRemoteTerminal();
    void openSettingsDialog();
    void openTunnelDialog();
    void exportConfigBackup();
    void importConfigBackup();
    void applyGlobalTheme(const ThemeSettings& theme);
    void applyAutoReconnectSettings(const AutoReconnectSettings& settings);
    void resetAutoReconnectState();
    void onReconnectTimerTick();
    void handleUnexpectedDisconnect(const QString& reason);
    void attemptAutoReconnect();

    // ---- T1.6 传输（上传/下载 + 传输队列面板 + 拖拽）----
    void actUploadFile();
    void actDownloadSelected();
    void actDownloadSelectedToLocalPanel();
    void startUploadLocal(const QString& localPath);
    void startUploadDirectory(const QString& localPath);
    void startDownloadFile(const std::string& remotePath, const QString& remoteName,
                           const QString& localPath, std::uint64_t expectedBytes = 0);
    void startDownloadDirectory(const std::string& remotePath, const QString& remoteName,
                                const QString& localDir);
    void runScpJob(int jobId, bool isUpload, bool isDirectory,
                   const QString& localPath, const std::string& remotePath,
                   const QString& displayLabel, std::uint64_t expectedBytes,
                   const std::shared_ptr<std::atomic_bool>& cancel);
    void handleDroppedUrls(const QList<QUrl>& urls);
    void handleLocalUploadRequested(const QStringList& localPaths);
    void handleRemoteItemsDropped(const QByteArray& mimePayload, const QString& targetLocalDir);
    QByteArray buildSelectedRemoteDragPayload() const;
    void addRemoteBookmark();
    void navigateToBookmarkPath(const QString& remotePath);
    void toggleSiteSidebar(bool visible);
    void onTransferCancelRequested(int jobId);
    void onTransferRetryRequested(int jobId);
    void onTransferJobRemoved(int jobId);
    void enqueueTransferJob(int jobId, std::function<void()> starter);
    void pumpTransferQueue();
    void showViewContextMenu(const QPoint& pos);

    /// 下载默认目录：上次选择目录（会话级记忆）→ DownloadLocation →
    /// DocumentsLocation 回退；QDir::toNativeSeparators 规范化。
    QString defaultDownloadDir() const;

    void finishOperation(const core::ssh::TaskStatus& st, const QString& actionText);
    void updateActionStates();
    QModelIndex firstSelectedIndex() const;
    /// 选中条目的完整原始字节路径集合（红线：RawNameRole + joinCurrentPath；
    /// ".." 导航行不计入）
    std::vector<std::string> selectedRawPaths() const;

    /// 选中且可操作的索引（剔除 ".." 导航行与无效行）——动作启用态的判定依据
    /// （实机缺陷回归：选中 ".." 不得触发下载/重命名/删除/chmod）。
    std::vector<QModelIndex> selectedActionableIndices() const;

    std::unique_ptr<SessionController> controller_;
    QSplitter* mainSplitter_ = nullptr;
    QTabWidget* leftTabs_ = nullptr;
    SiteSidebar* siteSidebar_ = nullptr;
    LocalFilePanel* localPanel_ = nullptr;
    ThemedBgWidget* remotePanel_ = nullptr;
    PreviewEditorPanel* previewPanel_ = nullptr;
    RemoteFsModel* model_ = nullptr;
    RemoteFsProxyModel* proxy_ = nullptr;
    QTreeView* view_ = nullptr;

    // 面包屑栏（QScrollArea 内横向按钮排；路径过长时水平滚动）
    QScrollArea* breadcrumbScroll_ = nullptr;
    QWidget* breadcrumbBar_ = nullptr;
    QHBoxLayout* breadcrumbLayout_ = nullptr;
    QLineEdit* remoteFilterEdit_ = nullptr;
    QPushButton* btnRemoteFind_ = nullptr;
    QWidget* remoteSearchPanel_ = nullptr;
    QLabel* remoteSearchHeader_ = nullptr;
    QListWidget* remoteSearchList_ = nullptr;
    std::string remoteSearchBaseDir_;
    std::uint64_t remoteSearchGen_ = 0;

    QLabel* stateLabel_ = nullptr;  // 状态栏常驻：连接状态
    QPropertyAnimation* sidebarAnim_ = nullptr;
    int lastLeftWidth_ = 440;
    bool sidebarTargetVisible_ = true;
    bool loading_ = false;          // 导航/加载在飞：禁用重复导航与操作
    bool simulatedConnected_ = false;  // 测试接缝：模拟连接态（Qt 自动化回归，见 setSimulatedConnectionForTest）

    // ---- T1.6 / T2.5 传输队列（aio 滑窗 + 并发受控调度 + 失败/取消重试）----
    struct TransferJobSpec {
        bool isUpload = true;
        bool isDir = false;
        std::string remotePath;
        QString remoteName;
        QString localPath;      // 文件完整路径 或 目录源/父路径
        std::uint64_t expectedBytes = 0;
    };
    struct PendingTransfer {
        int jobId = -1;
        std::function<void()> start;
    };
    TransferQueuePanel* transferPanel_ = nullptr;
    /// 任务 id → 取消标志（body 捕获 shared_ptr；面板取消按钮 → 置位）。
    std::unordered_map<int, std::shared_ptr<std::atomic_bool>> transferCancelFlags_;
    /// 任务 id → 在飞的 scp.exe 子进程（用于取消/断开时终止）。
    std::unordered_map<int, QPointer<QProcess>> activeScpProcesses_;
    /// 任务 id → 原始传输参数（供失败/取消后点击「重试」按原路径重新入队）。
    std::unordered_map<int, TransferJobSpec> transferSpecs_;
    std::deque<PendingTransfer> pendingTransfers_;
    int activeTransferCount_ = 0;
    static constexpr int kMaxConcurrentTransfers = 2;
    QString lastDownloadDir_;  // 记住上次下载目录（空 → DownloadLocation；实机对话框修复轮）

    // ---- T1.6 站点配置（SQLite 元数据 + Credential Manager 秘密 + ~/.ssh 导入）----
    std::unique_ptr<core::profile::ProfileStore> profileStore_;
    core::profile::WinCredStore winCredStore_;
    QString activeProfileName_;

    // ---- 隧道管理 & 自动更新 ----
    TunnelManager* tunnelManager_ = nullptr;
    AutoUpdater* autoUpdater_ = nullptr;

    // ---- 自动续连（定期探测 + 意外断线自动重连）----
    QTimer* reconnectTimer_ = nullptr;
    bool autoReconnectEnabled_ = true;
    int autoReconnectIntervalSec_ = 15;
    bool manualDisconnect_ = false;
    bool autoReconnectPending_ = false;
    bool autoReconnectingAttempt_ = false;
    int reconnectAttempts_ = 0;
    std::unique_ptr<ConnectParams> lastConnectParams_;
    QString lastConnectProfileName_;
    std::string lastKnownRemoteDir_;

    QAction* actConnect_ = nullptr;
    QAction* actCancelConnect_ = nullptr;
    QAction* actDisconnect_ = nullptr;
    QAction* actQuit_ = nullptr;
    QAction* actToggleSidebar_ = nullptr;
    QAction* actOpenPreview_ = nullptr;
    QAction* actSaveEditor_ = nullptr;
    QAction* actOpenTerminal_ = nullptr;
    QAction* actTunnels_ = nullptr;
    QAction* actExportBackup_ = nullptr;
    QAction* actImportBackup_ = nullptr;
    QAction* actCheckUpdate_ = nullptr;
    QAction* actSettings_ = nullptr;
    QAction* actRefresh_ = nullptr;
    QAction* actNewFolder_ = nullptr;
    QAction* actRename_ = nullptr;
    QAction* actDelete_ = nullptr;
    QAction* actChmod_ = nullptr;
    QAction* actZipSelected_ = nullptr;
    QAction* actExtractArchive_ = nullptr;
    QAction* actCopyPath_ = nullptr;
    QAction* actPaste_ = nullptr;
    QAction* actGoParent_ = nullptr;
    QAction* actUploadFile_ = nullptr;
    QAction* actDownloadToLocalPanel_ = nullptr;
    QAction* actDownloadLocal_ = nullptr;
    QAction* actAddBookmark_ = nullptr;
};

} // namespace sshfm::ui
