// ============================================================================
// Phase 1 T1.5 — Qt UI 层测试（离屏）：主窗口可构造性 + ChmodDialog 联动逻辑。
//
// 与 test_remote_fs_model.cpp 同属 sshfm-qt-model-tests 目标（经 ssh_gui_fm::ui
// 传递 Qt6::Widgets + core）。本文件用例创建/销毁 QApplication（offscreen，
// ctest ENVIRONMENT 注入 QT_QPA_PLATFORM）；模型测试用例不依赖 QApplication，
// 两组用例可任意顺序混跑。
//
// ChmodDialog 回归背景：原实现构造函数直接 syncFromBoxes()——该函数是
// 「勾选 → mode_/文本」方向，初始全未勾选状态会把传入的 currentMode 清零
// （对话框永远以 0000 打开）。修复：先 applyModeToBoxes() 再 syncFromBoxes()。
// ============================================================================

#include "harness/test_harness.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QList>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSplitter>
#include <QTabWidget>
#include <QTreeView>
#include <QTreeWidget>

#include "core/profile/profile_store.hpp"
#include "core/sftp/sftp_client.hpp"
#include "ui/dialogs/chmod_dialog.hpp"
#include "ui/local_file_panel.hpp"
#include "ui/models/remote_fs_model.hpp"
#include "ui/main_window.hpp"
#include "ui/preview_editor_panel.hpp"
#include "ui/site_sidebar.hpp"

namespace {

QApplication& ensureApp() {
    static int argc = 1;
    static char arg0[] = "sshfm-qt-tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
    return app;
}

// 整行选中（QTreeView SelectRows 用户点击口径：选区覆盖全部列）
void selectWholeRow(QTreeView* view, int row) {
    const int lastCol = view->model()->columnCount(QModelIndex()) - 1;
    const QItemSelection rowSel(view->model()->index(row, 0),
                                view->model()->index(row, lastCol));
    view->selectionModel()->select(rowSel, QItemSelectionModel::ClearAndSelect);
}

} // namespace

TEST_CASE(main_window_initial_state) {
    QApplication& app = ensureApp();
    sshfm::ui::MainWindow window;
    window.show();
    app.processEvents();

    TH_CHECK(!window.windowTitle().isEmpty());
    TH_CHECK(!window.isConnected());  // 未连接：无会话
    TH_CHECK(window.findChild<QTreeView*>() != nullptr);       // 单栏文件视图
    TH_CHECK(window.findChild<QScrollArea*>() != nullptr);     // 面包屑栏
    // 析构安全：~MainWindow → ~SessionController → enterDisconnected（未连接态幂等）
}

TEST_CASE(chmod_dialog_init_preserves_mode) {
    ensureApp();
    // 回归：传入 currentMode 必须原样呈现（原实现被 syncFromBoxes 清零为 0000）
    sshfm::ui::ChmodDialog dlg(0644u);
    TH_CHECK_EQ(dlg.selectedMode(), 0644u);

    sshfm::ui::ChmodDialog dlg2(0755u);
    TH_CHECK_EQ(dlg2.selectedMode(), 0755u);
}

TEST_CASE(chmod_dialog_octal_text_syncs_boxes) {
    ensureApp();
    sshfm::ui::ChmodDialog dlg(0644u);
    QLineEdit* octal = dlg.findChild<QLineEdit*>();
    TH_CHECK(octal != nullptr);

    octal->setText(QStringLiteral("0755"));
    TH_CHECK_EQ(dlg.selectedMode(), 0755u);  // 文本 → 勾选 + mode_

    octal->setText(QStringLiteral("0"));
    TH_CHECK_EQ(dlg.selectedMode(), 0u);
}

TEST_CASE(chmod_dialog_box_toggle_updates_mode) {
    ensureApp();
    sshfm::ui::ChmodDialog dlg(0644u);  // u:rw- g:r-- o:r--
    const QList<QCheckBox*> boxes = dlg.findChildren<QCheckBox*>();
    TH_CHECK_EQ(boxes.size(), 9);

    boxes[0]->setChecked(false);  // 用户 r 关：0644 → 0244（u:-w- g:r-- o:r--）
    TH_CHECK_EQ(dlg.selectedMode(), 0244u);

    boxes[0]->setChecked(true);   // 还原
    TH_CHECK_EQ(dlg.selectedMode(), 0644u);

    boxes[8]->setChecked(true);   // 其他人 x 开：0644 → 0645
    TH_CHECK_EQ(dlg.selectedMode(), 0645u);
}

// ============================================================================
// 实机缺陷回归：选区 → 动作状态同步（此前 setupConnections 未接
// selectionModel 的 selectionChanged/currentChanged → 选中文件后 下载/重命名/
// 删除/chmod 恒灰显）。测试接缝 setSimulatedConnectionForTest 模拟连接态
// （无需真实 sshd）；".." 行选中时四个文件动作须保持禁用。
// ============================================================================
TEST_CASE(main_window_selection_enables_file_actions) {
    ensureApp().processEvents();
    sshfm::ui::MainWindow window;
    window.show();
    ensureApp().processEvents();

    sshfm::ui::RemoteFsModel* model = window.modelForTest();
    QTreeView* view = window.viewForTest();
    QAction* dl = window.downloadActionForTest();
    QAction* rn = window.renameActionForTest();
    QAction* del = window.deleteActionForTest();
    QAction* chmod = window.chmodActionForTest();
    TH_CHECK(model != nullptr && view != nullptr);
    TH_CHECK(dl != nullptr && rn != nullptr && del != nullptr && chmod != nullptr);

    // 模拟已连接 + SFTP 就绪（测试接缝）
    window.setSimulatedConnectionForTest(true);

    // 插入条目：非根目录（含 ".." 导航行）+ 1 个常规文件
    std::vector<sshfm::core::sftp::RemoteFileEntry> entries;
    sshfm::core::sftp::RemoteFileEntry e;
    e.rawName = "项目研究报告.md";
    e.displayName = e.rawName;
    e.type = SSH_FILEXFER_TYPE_REGULAR;
    e.size = 1024;
    entries.push_back(e);
    model->setPath("/it-dir", true);
    model->appendEntries(entries);

    // 未选中：文件动作禁用
    TH_CHECK(!dl->isEnabled() && !rn->isEnabled() && !del->isEnabled() &&
             !chmod->isEnabled());

    // 选中 ".." 行（行 0，整行选中——QTreeView 用户点击口径）：仍禁用
    QModelIndex upIdx = view->model()->index(0, sshfm::ui::RemoteFsModel::ColName);
    TH_CHECK(upIdx.isValid());
    TH_CHECK_EQ(upIdx.data(sshfm::ui::RemoteFsModel::RawNameRole).toByteArray(),
                QByteArray(".."));
    selectWholeRow(view, 0);
    TH_CHECK(!dl->isEnabled() && !rn->isEnabled() && !del->isEnabled() &&
             !chmod->isEnabled());

    // 选中文件行（行 1，单元格程序化选区）：四个动作全部启用
    // （selectionChanged → updateActionStates 回归；单元格选区亦为
    // selectedActionableIndices 须稳健的形态——Qt 6.11 实证 selectedRows
    // 对单元格选区返回空，故选区辅助一律走 selectedIndexes + 第 0 列去重）
    QModelIndex fileIdx = view->model()->index(1, sshfm::ui::RemoteFsModel::ColName);
    TH_CHECK(fileIdx.isValid());
    view->selectionModel()->select(fileIdx, QItemSelectionModel::ClearAndSelect);
    TH_CHECK(dl->isEnabled());
    TH_CHECK(rn->isEnabled());
    TH_CHECK(del->isEnabled());
    TH_CHECK(chmod->isEnabled());

    // 整行选中（生产口径）：仍全部启用
    selectWholeRow(view, 1);
    TH_CHECK(dl->isEnabled());
    TH_CHECK(rn->isEnabled());
    TH_CHECK(del->isEnabled());
    TH_CHECK(chmod->isEnabled());

    // 清空选区：回到禁用
    view->selectionModel()->clearSelection();
    TH_CHECK(!dl->isEnabled() && !rn->isEnabled() && !del->isEnabled() &&
             !chmod->isEnabled());
}

// ============================================================================
// 布局测试 — 左折叠浏览栏（站点管理 / 本地 / 远端）+ 右文本编辑/图片预览栏
// ============================================================================
TEST_CASE(main_window_t21_dual_pane_layout_and_sidebar) {
    QApplication& app = ensureApp();
    sshfm::ui::MainWindow window;
    window.show();
    app.processEvents();

    QSplitter* splitter = window.splitterForTest();
    QTabWidget* leftTabs = window.leftTabsForTest();
    sshfm::ui::SiteSidebar* sidebar = window.siteSidebarForTest();
    sshfm::ui::LocalFilePanel* local = window.localPanelForTest();
    sshfm::ui::PreviewEditorPanel* preview = window.previewPanelForTest();
    QTreeView* remoteView = window.viewForTest();
    QAction* toggleSb = window.toggleSidebarActionForTest();

    TH_CHECK(splitter != nullptr && leftTabs != nullptr && preview != nullptr);
    TH_CHECK_EQ(splitter->count(), 2);
    TH_CHECK_EQ(leftTabs->count(), 3);
    TH_CHECK(sidebar != nullptr && local != nullptr && remoteView != nullptr);
    TH_CHECK(toggleSb != nullptr && toggleSb->isCheckable() && toggleSb->isChecked());
    TH_CHECK(leftTabs->isVisible());

    // 折叠/展开左侧整合浏览栏
    toggleSb->setChecked(false);
    app.processEvents();
    TH_CHECK(!leftTabs->isVisible());
    toggleSb->setChecked(true);
    app.processEvents();
    TH_CHECK(leftTabs->isVisible());

    // 双向拖拽能力检查
    TH_CHECK(local->viewForTest() != nullptr);
    TH_CHECK(local->viewForTest()->dragEnabled());
    TH_CHECK(local->viewForTest()->acceptDrops());
    TH_CHECK(remoteView->dragEnabled());
    TH_CHECK(remoteView->acceptDrops());
    TH_CHECK(!local->currentPath().isEmpty());

    // 右侧编辑器：类型识别、BOM/CRLF 保留、dirty 状态与保存动作联动
    TH_CHECK(sshfm::ui::PreviewEditorPanel::isImageFileName(QStringLiteral("LAMBERT.svg")));
    TH_CHECK(sshfm::ui::PreviewEditorPanel::isImageFileName(QStringLiteral("photo.PNG")));
    TH_CHECK(!sshfm::ui::PreviewEditorPanel::isImageFileName(QStringLiteral("notes.md")));
    TH_CHECK(sshfm::ui::PreviewEditorPanel::looksBinary(QByteArray("ab\0cd", 5)));
    TH_CHECK(!sshfm::ui::PreviewEditorPanel::looksBinary(QByteArray("hello\nworld")));

    QAction* saveAct = window.saveEditorActionForTest();
    TH_CHECK(saveAct != nullptr && !saveAct->isEnabled());
    sshfm::ui::PreviewTarget target;
    target.source = sshfm::ui::PreviewSource::Local;
    target.displayPath = QStringLiteral("C:/tmp/demo.txt");
    target.localPath = target.displayPath;
    QString err;
    TH_CHECK(preview->openText(target, QByteArray("\xEF\xBB\xBFline1\r\nline2"), err));
    TH_CHECK(!preview->isDirty());
    TH_CHECK(saveAct->isEnabled());
    preview->textEditForTest()->appendPlainText(QStringLiteral("line3"));
    TH_CHECK(preview->isDirty());
    TH_CHECK_EQ(preview->encodedTextBytes(), QByteArray("\xEF\xBB\xBFline1\r\nline2\r\nline3"));
    preview->markSaved();
    TH_CHECK(!preview->isDirty());
}

TEST_CASE(main_window_t21_actions_and_bookmarks) {
    QApplication& app = ensureApp();
    sshfm::ui::MainWindow window;
    window.show();
    app.processEvents();

    QAction* dlPanel = window.downloadToLocalActionForTest();
    QAction* addBm = window.addBookmarkActionForTest();
    TH_CHECK(dlPanel != nullptr && addBm != nullptr);
    TH_CHECK(!dlPanel->isEnabled() && !addBm->isEnabled());

    window.setSimulatedConnectionForTest(true);
    sshfm::ui::RemoteFsModel* model = window.modelForTest();
    QTreeView* view = window.viewForTest();
    sshfm::core::sftp::RemoteFileEntry e;
    e.rawName = "notes.txt";
    e.displayName = e.rawName;
    e.type = SSH_FILEXFER_TYPE_REGULAR;
    e.size = 42;
    model->setPath("/data", true);
    model->appendEntries({e});

    // 无选区时「加入书签」可用（指向当前目录），「下载到左栏」禁用
    TH_CHECK(addBm->isEnabled());
    TH_CHECK(!dlPanel->isEnabled());

    QModelIndex fileIdx = view->model()->index(1, sshfm::ui::RemoteFsModel::ColName);
    view->selectionModel()->select(fileIdx, QItemSelectionModel::ClearAndSelect);
    TH_CHECK(dlPanel->isEnabled());

    // 书签 CRUD 与侧栏展示同步
    sshfm::core::profile::ProfileStore* store = window.profileStoreForTest();
    if (store != nullptr) {
        sshfm::core::profile::RemoteBookmark bm;
        bm.profileName = "__t21_qt_test__";
        bm.label = "T21 测试书签";
        bm.remotePath = "/opt/t21-test-dir";
        std::string err;
        TH_CHECK(store->addBookmark(bm, err).ok);
        TH_CHECK(bm.id > 0);

        window.reloadSidebarForTest();
        QTreeWidget* tree = window.siteSidebarForTest()->treeForTest();
        TH_CHECK(tree != nullptr);
        bool found = false;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem* grp = tree->topLevelItem(i);
            for (int j = 0; j < grp->childCount(); ++j) {
                if (grp->child(j)->text(0) == QStringLiteral("T21 测试书签")) {
                    found = true;
                }
            }
        }
        TH_CHECK(found);
        TH_CHECK(store->removeBookmarkById(bm.id, err).ok);
    }
}

// 注：本文件与 test_remote_fs_model.cpp 同属 sshfm-qt-model-tests 目标，
// main() 统一由 test_remote_fs_model.cpp 提供（避免 LNK2005 多重定义）。
