#include "ui/theme.hpp"

#include <QApplication>
#include <QFont>

namespace sshfm::ui {

void applyAppTheme(QApplication& app) {
    app.setStyle(QStringLiteral("Fusion"));

    const QString qss = QStringLiteral(R"(
        QMainWindow, QDialog {
            background-color: #F8FAFC;
            color: #0F172A;
        }
        QWidget {
            color: #1E293B;
            font-size: 9pt;
        }

        /* 菜单栏与下拉菜单 */
        QMenuBar {
            background-color: #FFFFFF;
            border-bottom: 1px solid #E2E8F0;
            padding: 2px 4px;
        }
        QMenuBar::item {
            background: transparent;
            padding: 4px 10px;
            border-radius: 5px;
        }
        QMenuBar::item:selected {
            background-color: #EFF6FF;
            color: #1D4ED8;
        }
        QMenu {
            background-color: #FFFFFF;
            border: 1px solid #E2E8F0;
            border-radius: 8px;
            padding: 4px;
        }
        QMenu::item {
            padding: 6px 18px 6px 10px;
            border-radius: 5px;
        }
        QMenu::item:selected {
            background-color: #EFF6FF;
            color: #1D4ED8;
        }
        QMenu::item:disabled {
            color: #94A3B8;
        }
        QMenu::separator {
            height: 1px;
            background: #E2E8F0;
            margin: 4px 8px;
        }

        /* 主工具栏 */
        QToolBar {
            background-color: #FFFFFF;
            border: none;
            border-bottom: 1px solid #E2E8F0;
            padding: 4px 6px;
            spacing: 3px;
        }
        QToolBar::separator {
            width: 1px;
            background-color: #E2E8F0;
            margin: 4px 6px;
        }
        QToolButton {
            background: transparent;
            border: 1px solid transparent;
            border-radius: 6px;
            padding: 4px 8px;
            color: #334155;
        }
        QToolButton:hover {
            background-color: #F1F5F9;
            border-color: #E2E8F0;
            color: #0F172A;
        }
        QToolButton:pressed {
            background-color: #E2E8F0;
        }
        QToolButton:checked {
            background-color: #EFF6FF;
            border-color: #BFDBFE;
            color: #1D4ED8;
        }
        QToolButton:disabled {
            color: #94A3B8;
        }

        /* 面包屑栏（避免横向滑块与路径文字重叠） */
        QScrollArea#BreadcrumbScroll {
            background-color: #FFFFFF;
            border-bottom: 1px solid #E2E8F0;
        }
        QWidget#BreadcrumbBar {
            background-color: #FFFFFF;
        }
        QWidget#BreadcrumbBar QToolButton {
            padding: 2px 5px;
            border-radius: 4px;
            min-height: 20px;
        }
        QScrollArea#BreadcrumbScroll QScrollBar:horizontal {
            height: 6px;
            margin: 1px 4px 2px 4px;
        }

        /* 左侧整合标签页 */
        QTabWidget#LeftBrowserTabs::pane {
            background-color: #FFFFFF;
            border: none;
            border-right: 1px solid #E2E8F0;
        }
        QTabWidget#LeftBrowserTabs > QTabBar {
            background-color: #F8FAFC;
            border-bottom: 1px solid #E2E8F0;
        }
        QTabBar::tab {
            background: transparent;
            color: #64748B;
            padding: 7px 14px;
            margin-right: 2px;
            border-bottom: 2px solid transparent;
            font-weight: 500;
        }
        QTabBar::tab:hover {
            color: #0F172A;
            background-color: #F1F5F9;
        }
        QTabBar::tab:selected {
            color: #2563EB;
            border-bottom: 2px solid #2563EB;
            background-color: #FFFFFF;
            font-weight: 600;
        }

        /* 分割条 */
        QSplitter::handle {
            background-color: #E2E8F0;
            width: 2px;
        }
        QSplitter::handle:hover {
            background-color: #93C5FD;
        }

        /* 列表 / 树视图 */
        QTreeView, QTreeWidget {
            background-color: #FFFFFF;
            alternate-background-color: #F8FAFC;
            border: none;
            outline: 0;
            show-decoration-selected: 1;
        }
        QTreeView::item, QTreeWidget::item {
            padding: 3px 6px;
            min-height: 24px;
            border-radius: 4px;
        }
        QTreeView::item:hover, QTreeWidget::item:hover {
            background-color: #F1F5F9;
        }
        QTreeView::item:selected, QTreeWidget::item:selected {
            background-color: #DBEAFE;
            color: #0F172A;
        }
        QHeaderView::section {
            background-color: #F8FAFC;
            color: #475569;
            font-weight: 600;
            padding: 5px 8px;
            border: none;
            border-bottom: 1px solid #E2E8F0;
            border-right: 1px solid #F1F5F9;
        }
        QHeaderView::section:hover {
            background-color: #F1F5F9;
            color: #0F172A;
        }

        /* 按钮 & 输入框 */
        QPushButton {
            background-color: #FFFFFF;
            border: 1px solid #CBD5E1;
            border-radius: 6px;
            padding: 4px 12px;
            color: #1E293B;
        }
        QPushButton:hover {
            background-color: #F1F5F9;
            border-color: #94A3B8;
        }
        QPushButton:pressed {
            background-color: #E2E8F0;
        }
        QPushButton:disabled {
            background-color: #F8FAFC;
            color: #94A3B8;
            border-color: #E2E8F0;
        }
        QPushButton:flat {
            background: transparent;
            border: 1px solid transparent;
            padding: 3px 6px;
        }
        QPushButton:flat:hover {
            background-color: #F1F5F9;
            border-color: #E2E8F0;
        }

        QLineEdit, QComboBox, QSpinBox {
            background-color: #FFFFFF;
            border: 1px solid #CBD5E1;
            border-radius: 6px;
            padding: 4px 8px;
            selection-background-color: #BFDBFE;
            selection-color: #0F172A;
        }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus {
            border-color: #2563EB;
        }

        /* 右侧编辑器 */
        QWidget#PreviewEditorPanel {
            background-color: #FFFFFF;
        }
        QPlainTextEdit {
            background-color: #FFFFFF;
            color: #0F172A;
            border: none;
            selection-background-color: #BFDBFE;
            selection-color: #0F172A;
            padding: 6px;
        }

        /* 进度条 */
        QProgressBar {
            background-color: #E2E8F0;
            border: none;
            border-radius: 4px;
            text-align: center;
            height: 10px;
        }
        QProgressBar::chunk {
            background-color: #2563EB;
            border-radius: 4px;
        }

        /* 纤细现代滚动条 */
        QScrollBar:vertical {
            background: transparent;
            width: 8px;
            margin: 0;
        }
        QScrollBar::handle:vertical {
            background: #CBD5E1;
            border-radius: 4px;
            min-height: 28px;
        }
        QScrollBar::handle:vertical:hover {
            background: #94A3B8;
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
            background: transparent;
            height: 0;
        }
        QScrollBar:horizontal {
            background: transparent;
            height: 8px;
            margin: 0;
        }
        QScrollBar::handle:horizontal {
            background: #CBD5E1;
            border-radius: 4px;
            min-width: 28px;
        }
        QScrollBar::handle:horizontal:hover {
            background: #94A3B8;
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal,
        QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
            background: transparent;
            width: 0;
        }

        /* 状态栏 */
        QStatusBar {
            background-color: #FFFFFF;
            border-top: 1px solid #E2E8F0;
            color: #475569;
            padding: 1px 6px;
        }
        QStatusBar::item {
            border: none;
        }
        QToolTip {
            background-color: #0F172A;
            color: #F8FAFC;
            border: 1px solid #334155;
            border-radius: 6px;
            padding: 6px 10px;
        }
    )");

    app.setStyleSheet(qss);
}

} // namespace sshfm::ui
