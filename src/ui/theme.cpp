#include "ui/theme.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QPainter>
#include <QPalette>
#include <QTranslator>

#include <algorithm>
#include <cmath>

#include "core/profile/profile_store.hpp"

// 静态库链接防裁剪：显式引用 qInitResources_sshfm_i18n 确保内嵌 .qm 资源不被 MSVC 剥离
static void ensureSshfmI18nResource() {
    Q_INIT_RESOURCE(sshfm_i18n);
}

namespace sshfm::ui {

namespace {

constexpr const char* kKeyPreset = "theme_preset";
constexpr const char* kKeyLanguage = "ui_language";
constexpr const char* kKeyAccent = "theme_accent";
constexpr const char* kKeyWindowBg = "theme_window_bg";
constexpr const char* kKeySurfaceBg = "theme_surface_bg";
constexpr const char* kKeyText = "theme_text";
constexpr const char* kKeyEditorBgImg = "theme_editor_bg_img";
constexpr const char* kKeyEditorBgOpacity = "theme_editor_bg_opacity";
constexpr const char* kKeySidebarBgImg = "theme_sidebar_bg_img";
constexpr const char* kKeySidebarBgOpacity = "theme_sidebar_bg_opacity";
constexpr const char* kKeyWindowOpacity = "theme_window_opacity";
constexpr const char* kKeyLegacyEditorDark = "editor_dark_theme";

QColor safeColor(const QString& hex, const QColor& fallback) {
    QColor c(hex);
    return c.isValid() ? c : fallback;
}

QColor blend(const QColor& a, const QColor& b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    return QColor(
        static_cast<int>(std::round(a.red() + (b.red() - a.red()) * t)),
        static_cast<int>(std::round(a.green() + (b.green() - a.green()) * t)),
        static_cast<int>(std::round(a.blue() + (b.blue() - a.blue()) * t)));
}

double luminance(const QColor& c) {
    return 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue();
}

int parseClampedInt(const std::string& raw, int fallback, int lo, int hi) {
    if (raw.empty()) {
        return fallback;
    }
    bool ok = false;
    const int v = QString::fromStdString(raw).toInt(&ok);
    return ok ? std::clamp(v, lo, hi) : fallback;
}

QString qColorHex(const QColor& c) {
    return c.name(QColor::HexRgb);
}

} // namespace

QString themePresetKey(ThemePreset preset) {
    switch (preset) {
    case ThemePreset::Light:  return QStringLiteral("light");
    case ThemePreset::Dark:   return QStringLiteral("dark");
    case ThemePreset::Custom: return QStringLiteral("custom");
    }
    return QStringLiteral("light");
}

ThemePreset themePresetFromKey(const QString& key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("dark")) return ThemePreset::Dark;
    if (k == QLatin1String("custom")) return ThemePreset::Custom;
    return ThemePreset::Light;
}

QString themePresetDisplayName(ThemePreset preset) {
    switch (preset) {
    case ThemePreset::Light:  return QCoreApplication::translate("sshfm::ui", "浅色（One Light）");
    case ThemePreset::Dark:   return QCoreApplication::translate("sshfm::ui", "深色（One Dark）");
    case ThemePreset::Custom: return QCoreApplication::translate("sshfm::ui", "自定义");
    }
    return QCoreApplication::translate("sshfm::ui", "浅色（One Light）");
}

QString uiLanguageKey(UiLanguage lang) {
    return (lang == UiLanguage::EnUs) ? QStringLiteral("en_US") : QStringLiteral("zh_CN");
}

UiLanguage uiLanguageFromKey(const QString& key) {
    return (key.trimmed().toLower().startsWith(QLatin1String("en")))
               ? UiLanguage::EnUs
               : UiLanguage::ZhCn;
}

QString uiLanguageDisplayName(UiLanguage lang) {
    return (lang == UiLanguage::EnUs) ? QStringLiteral("English")
                                      : QStringLiteral("简体中文");
}

UiLanguage loadUiLanguage(const core::profile::ProfileStore* store) {
    if (store == nullptr) {
        return UiLanguage::ZhCn;
    }
    std::string err;
    return uiLanguageFromKey(QString::fromStdString(store->getSetting(kKeyLanguage, err)));
}

bool applyAppLanguage(QApplication& app, UiLanguage lang) {
    ensureSshfmI18nResource();
    static QTranslator* s_translator = nullptr;
    if (s_translator != nullptr) {
        app.removeTranslator(s_translator);
        delete s_translator;
        s_translator = nullptr;
    }
    if (lang == UiLanguage::EnUs) {
        auto* tr = new QTranslator(&app);
        if (tr->load(QStringLiteral(":/i18n/sshfm_en_US.qm"))) {
            app.installTranslator(tr);
            s_translator = tr;
            return true;
        }
        delete tr;
        return false;
    }
    return true;
}

ThemeSettings lightThemePreset() {
    ThemeSettings s;
    s.preset = ThemePreset::Light;
    s.accentColor = QStringLiteral("#2563EB");
    s.windowBg = QStringLiteral("#F8FAFC");
    s.surfaceBg = QStringLiteral("#FFFFFF");
    s.textColor = QStringLiteral("#0F172A");
    return s;
}

ThemeSettings darkThemePreset() {
    ThemeSettings s;
    s.preset = ThemePreset::Dark;
    s.accentColor = QStringLiteral("#60A5FA");
    s.windowBg = QStringLiteral("#181A1F");
    s.surfaceBg = QStringLiteral("#21252B");
    s.textColor = QStringLiteral("#E5E7EB");
    return s;
}

bool isThemeDark(const ThemeSettings& settings) {
    return luminance(safeColor(settings.surfaceBg, QColor(Qt::white))) < 128.0;
}

ThemeSettings loadThemeSettings(const core::profile::ProfileStore* store) {
    ThemeSettings s = lightThemePreset();
    if (store == nullptr) {
        return s;
    }
    std::string err;
    const std::string presetRaw = store->getSetting(kKeyPreset, err);
    if (!presetRaw.empty()) {
        s.preset = themePresetFromKey(QString::fromStdString(presetRaw));
        if (s.preset == ThemePreset::Dark) {
            s = darkThemePreset();
        }
    } else {
        // 兼容旧版 editor_dark_theme 开关
        const std::string legacy = store->getSetting(kKeyLegacyEditorDark, err);
        if (legacy == "1") {
            s = darkThemePreset();
        }
    }
    if (const std::string v = store->getSetting(kKeyAccent, err); !v.empty()) {
        s.accentColor = QString::fromStdString(v);
    }
    if (const std::string v = store->getSetting(kKeyWindowBg, err); !v.empty()) {
        s.windowBg = QString::fromStdString(v);
    }
    if (const std::string v = store->getSetting(kKeySurfaceBg, err); !v.empty()) {
        s.surfaceBg = QString::fromStdString(v);
    }
    if (const std::string v = store->getSetting(kKeyText, err); !v.empty()) {
        s.textColor = QString::fromStdString(v);
    }
    s.editorBgImage = QString::fromStdString(store->getSetting(kKeyEditorBgImg, err));
    s.editorBgOpacity = parseClampedInt(store->getSetting(kKeyEditorBgOpacity, err), 18, 0, 100);
    s.sidebarBgImage = QString::fromStdString(store->getSetting(kKeySidebarBgImg, err));
    s.sidebarBgOpacity = parseClampedInt(store->getSetting(kKeySidebarBgOpacity, err), 22, 0, 100);
    s.windowOpacity = parseClampedInt(store->getSetting(kKeyWindowOpacity, err), 100, 40, 100);
    s.language = loadUiLanguage(store);
    return s;
}

bool saveThemeSettings(core::profile::ProfileStore* store,
                       const ThemeSettings& settings,
                       QString& errorOut) {
    if (store == nullptr) {
        errorOut = QCoreApplication::translate("sshfm::ui", "配置数据库不可用");
        return false;
    }
    std::string err;
    auto put = [&](const char* k, const std::string& v) -> bool {
        if (!store->setSetting(k, v, err).ok) {
            errorOut = QString::fromStdString(err);
            return false;
        }
        return true;
    };
    if (!put(kKeyPreset, themePresetKey(settings.preset).toStdString())) return false;
    if (!put(kKeyLanguage, uiLanguageKey(settings.language).toStdString())) return false;
    if (!put(kKeyAccent, settings.accentColor.trimmed().toStdString())) return false;
    if (!put(kKeyWindowBg, settings.windowBg.trimmed().toStdString())) return false;
    if (!put(kKeySurfaceBg, settings.surfaceBg.trimmed().toStdString())) return false;
    if (!put(kKeyText, settings.textColor.trimmed().toStdString())) return false;
    if (!put(kKeyEditorBgImg, settings.editorBgImage.trimmed().toStdString())) return false;
    if (!put(kKeyEditorBgOpacity, std::to_string(std::clamp(settings.editorBgOpacity, 0, 100)))) return false;
    if (!put(kKeySidebarBgImg, settings.sidebarBgImage.trimmed().toStdString())) return false;
    if (!put(kKeySidebarBgOpacity, std::to_string(std::clamp(settings.sidebarBgOpacity, 0, 100)))) return false;
    if (!put(kKeyWindowOpacity, std::to_string(std::clamp(settings.windowOpacity, 40, 100)))) return false;
    if (!put(kKeyLegacyEditorDark, isThemeDark(settings) ? "1" : "0")) return false;
    return true;
}

void applyAppTheme(QApplication& app, const ThemeSettings& settings) {
    app.setStyle(QStringLiteral("Fusion"));

    const QColor winBg = safeColor(settings.windowBg, QColor(QStringLiteral("#F8FAFC")));
    const QColor surfBg = safeColor(settings.surfaceBg, QColor(QStringLiteral("#FFFFFF")));
    const QColor textFg = safeColor(settings.textColor, QColor(QStringLiteral("#0F172A")));
    const QColor accent = safeColor(settings.accentColor, QColor(QStringLiteral("#2563EB")));
    const bool dark = luminance(surfBg) < 128.0;

    const QColor border = dark ? blend(surfBg, QColor(Qt::white), 0.14)
                               : blend(surfBg, QColor(QStringLiteral("#64748B")), 0.22);
    const QColor borderStrong = dark ? blend(surfBg, QColor(Qt::white), 0.24)
                                     : blend(surfBg, QColor(QStringLiteral("#64748B")), 0.35);
    const QColor hoverBg = dark ? blend(surfBg, QColor(Qt::white), 0.08)
                                : blend(surfBg, QColor(QStringLiteral("#0F172A")), 0.05);
    const QColor pressedBg = dark ? blend(surfBg, QColor(Qt::white), 0.15)
                                  : blend(surfBg, QColor(QStringLiteral("#0F172A")), 0.10);
    const QColor altBg = dark ? blend(surfBg, winBg, 0.45)
                              : blend(surfBg, winBg, 0.65);
    const QColor mutedFg = dark ? blend(textFg, surfBg, 0.42)
                                : blend(textFg, surfBg, 0.45);
    const QColor disabledFg = dark ? blend(textFg, surfBg, 0.58)
                                   : blend(textFg, surfBg, 0.58);
    const QColor accentSoft = dark ? blend(surfBg, accent, 0.24)
                                   : blend(QColor(Qt::white), accent, 0.12);
    const QColor accentBorder = dark ? blend(surfBg, accent, 0.45)
                                     : blend(QColor(Qt::white), accent, 0.35);
    const QColor selBg = dark ? blend(surfBg, accent, 0.32)
                              : blend(QColor(Qt::white), accent, 0.18);
    const QColor accentText = dark ? accent.lighter(115) : accent.darker(120);
    const QColor scrollHandle = dark ? blend(surfBg, QColor(Qt::white), 0.24)
                                     : blend(surfBg, QColor(QStringLiteral("#64748B")), 0.38);
    const QColor scrollHover = dark ? blend(surfBg, QColor(Qt::white), 0.38)
                                    : blend(surfBg, QColor(QStringLiteral("#475569")), 0.55);
    const QColor tipBg = dark ? QColor(QStringLiteral("#0B0D11"))
                              : QColor(QStringLiteral("#0F172A"));
    const QColor tipFg = QColor(QStringLiteral("#F8FAFC"));

    // 同步全局 QPalette（覆盖未写进 QSS 的原生控件与弹窗元素）
    QPalette pal = app.palette();
    pal.setColor(QPalette::Window, winBg);
    pal.setColor(QPalette::WindowText, textFg);
    pal.setColor(QPalette::Base, surfBg);
    pal.setColor(QPalette::AlternateBase, altBg);
    pal.setColor(QPalette::Text, textFg);
    pal.setColor(QPalette::Button, surfBg);
    pal.setColor(QPalette::ButtonText, textFg);
    pal.setColor(QPalette::Highlight, selBg);
    pal.setColor(QPalette::HighlightedText, textFg);
    pal.setColor(QPalette::ToolTipBase, tipBg);
    pal.setColor(QPalette::ToolTipText, tipFg);
    pal.setColor(QPalette::PlaceholderText, mutedFg);
    pal.setColor(QPalette::Disabled, QPalette::Text, disabledFg);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, disabledFg);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, disabledFg);
    app.setPalette(pal);

    // 半透明悬停/选中底色：当侧边栏设置了背景图时可隐约透出背景图
    const QString treeHoverRgba =
        QStringLiteral("rgba(%1,%2,%3,%4)")
            .arg(hoverBg.red()).arg(hoverBg.green()).arg(hoverBg.blue())
            .arg(dark ? 165 : 175);
    const QString treeSelRgba =
        QStringLiteral("rgba(%1,%2,%3,%4)")
            .arg(selBg.red()).arg(selBg.green()).arg(selBg.blue())
            .arg(dark ? 190 : 195);

    const QString qss = QStringLiteral(R"(
        QMainWindow, QDialog {
            background-color: %1;
            color: %3;
        }
        QWidget {
            color: %3;
            font-size: 9pt;
        }
        QGroupBox {
            border: 1px solid %5;
            border-radius: 6px;
            margin-top: 10px;
            padding: 10px 8px 8px 8px;
            font-weight: 600;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 10px;
            padding: 0 4px;
            color: %8;
        }

        /* 菜单栏与下拉菜单 */
        QMenuBar {
            background-color: %2;
            border-bottom: 1px solid %5;
            padding: 2px 4px;
        }
        QMenuBar::item {
            background: transparent;
            padding: 4px 10px;
            border-radius: 5px;
        }
        QMenuBar::item:selected {
            background-color: %10;
            color: %12;
        }
        QMenu {
            background-color: %2;
            border: 1px solid %5;
            border-radius: 8px;
            padding: 4px;
        }
        QMenu::item {
            padding: 6px 18px 6px 10px;
            border-radius: 5px;
        }
        QMenu::item:selected {
            background-color: %10;
            color: %12;
        }
        QMenu::item:disabled {
            color: %9;
        }
        QMenu::separator {
            height: 1px;
            background: %5;
            margin: 4px 8px;
        }

        /* 主工具栏 */
        QToolBar {
            background-color: %2;
            border: none;
            border-bottom: 1px solid %5;
            padding: 4px 6px;
            spacing: 3px;
        }
        QToolBar::separator {
            width: 1px;
            background-color: %5;
            margin: 4px 6px;
        }
        QToolButton {
            background: transparent;
            border: 1px solid transparent;
            border-radius: 6px;
            padding: 4px 8px;
            color: %3;
        }
        QToolButton:hover {
            background-color: %6;
            border-color: %5;
        }
        QToolButton:pressed {
            background-color: %7;
        }
        QToolButton:checked {
            background-color: %10;
            border-color: %11;
            color: %12;
        }
        QToolButton:disabled {
            color: %9;
        }

        /* 面包屑栏（避免横向滑块与路径文字重叠） */
        QScrollArea#BreadcrumbScroll {
            background-color: transparent;
            border: none;
            border-bottom: 1px solid %5;
        }
        QWidget#BreadcrumbBar {
            background-color: transparent;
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
            background-color: %2;
            border: none;
            border-right: 1px solid %5;
        }
        QTabWidget::pane {
            background-color: %2;
            border: 1px solid %5;
            border-radius: 6px;
        }
        QTabWidget#LeftBrowserTabs > QTabBar {
            background-color: %1;
            border-bottom: 1px solid %5;
        }
        QTabBar::tab {
            background: transparent;
            color: %8;
            padding: 7px 14px;
            margin-right: 2px;
            border-bottom: 2px solid transparent;
            font-weight: 500;
        }
        QTabBar::tab:hover {
            color: %3;
            background-color: %6;
        }
        QTabBar::tab:selected {
            color: %4;
            border-bottom: 2px solid %4;
            background-color: %2;
            font-weight: 600;
        }

        /* 分割条 */
        QSplitter::handle {
            background-color: %5;
            width: 2px;
        }
        QSplitter::handle:hover {
            background-color: %11;
        }

        /* 列表 / 树 / 表格视图 */
        QTreeView, QTreeWidget, QListWidget, QTableWidget {
            background-color: %2;
            alternate-background-color: %13;
            border: none;
            outline: 0;
            show-decoration-selected: 1;
        }
        QTreeView::item, QTreeWidget::item, QListWidget::item {
            padding: 3px 6px;
            min-height: 24px;
            border-radius: 4px;
        }
        QTreeView::item:hover, QTreeWidget::item:hover, QListWidget::item:hover {
            background-color: %16;
        }
        QTreeView::item:selected, QTreeWidget::item:selected, QListWidget::item:selected,
        QTableWidget::item:selected {
            background-color: %17;
            color: %3;
        }
        QHeaderView::section {
            background-color: %1;
            color: %8;
            font-weight: 600;
            padding: 5px 8px;
            border: none;
            border-bottom: 1px solid %5;
            border-right: 1px solid %5;
        }
        QHeaderView::section:hover {
            background-color: %6;
            color: %3;
        }

        /* 按钮 & 输入框 */
        QPushButton {
            background-color: %2;
            border: 1px solid %14;
            border-radius: 6px;
            padding: 4px 12px;
            color: %3;
        }
        QPushButton:hover {
            background-color: %6;
            border-color: %4;
        }
        QPushButton:pressed {
            background-color: %7;
        }
        QPushButton:disabled {
            background-color: %1;
            color: %9;
            border-color: %5;
        }
        QPushButton:flat {
            background: transparent;
            border: 1px solid transparent;
            padding: 3px 6px;
        }
        QPushButton:flat:hover {
            background-color: %6;
            border-color: %5;
        }

        QLineEdit, QComboBox, QSpinBox {
            background-color: %2;
            border: 1px solid %14;
            border-radius: 6px;
            padding: 4px 8px;
            color: %3;
            selection-background-color: %17;
            selection-color: %3;
        }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus {
            border-color: %4;
        }
        QComboBox QAbstractItemView {
            background-color: %2;
            color: %3;
            border: 1px solid %5;
            selection-background-color: %10;
            selection-color: %12;
        }

        /* 滑块 */
        QSlider::groove:horizontal {
            height: 4px;
            background: %5;
            border-radius: 2px;
        }
        QSlider::sub-page:horizontal {
            background: %4;
            border-radius: 2px;
        }
        QSlider::handle:horizontal {
            background: %2;
            border: 2px solid %4;
            width: 14px;
            height: 14px;
            margin: -6px 0;
            border-radius: 8px;
        }

        /* 右侧编辑器与传输队列 */
        QWidget#PreviewEditorPanel, QWidget#TransferQueuePanel {
            background-color: %2;
        }
        QPlainTextEdit {
            background-color: %2;
            color: %3;
            border: none;
            selection-background-color: %17;
            selection-color: %3;
            padding: 6px;
        }

        /* 进度条 */
        QProgressBar {
            background-color: %5;
            border: none;
            border-radius: 4px;
            text-align: center;
            height: 10px;
            color: %3;
        }
        QProgressBar::chunk {
            background-color: %4;
            border-radius: 4px;
        }

        /* 纤细现代滚动条 */
        QScrollBar:vertical {
            background: transparent;
            width: 8px;
            margin: 0;
        }
        QScrollBar::handle:vertical {
            background: %15;
            border-radius: 4px;
            min-height: 28px;
        }
        QScrollBar::handle:vertical:hover {
            background: %18;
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
            background: %15;
            border-radius: 4px;
            min-width: 28px;
        }
        QScrollBar::handle:horizontal:hover {
            background: %18;
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal,
        QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
            background: transparent;
            width: 0;
        }

        /* 状态栏 */
        QStatusBar {
            background-color: %2;
            border-top: 1px solid %5;
            color: %8;
            padding: 1px 6px;
        }
        QStatusBar::item {
            border: none;
        }
        QToolTip {
            background-color: %19;
            color: %20;
            border: 1px solid %5;
            border-radius: 6px;
            padding: 6px 10px;
        }
    )")
                              .arg(qColorHex(winBg))         // %1
                              .arg(qColorHex(surfBg))        // %2
                              .arg(qColorHex(textFg))        // %3
                              .arg(qColorHex(accent))        // %4
                              .arg(qColorHex(border))        // %5
                              .arg(qColorHex(hoverBg))       // %6
                              .arg(qColorHex(pressedBg))     // %7
                              .arg(qColorHex(mutedFg))       // %8
                              .arg(qColorHex(disabledFg))    // %9
                              .arg(qColorHex(accentSoft))    // %10
                              .arg(qColorHex(accentBorder))  // %11
                              .arg(qColorHex(accentText))    // %12
                              .arg(qColorHex(altBg))         // %13
                              .arg(qColorHex(borderStrong))  // %14
                              .arg(qColorHex(scrollHandle))  // %15
                              .arg(treeHoverRgba)            // %16
                              .arg(treeSelRgba)              // %17
                              .arg(qColorHex(scrollHover))   // %18
                              .arg(qColorHex(tipBg))         // %19
                              .arg(qColorHex(tipFg));        // %20

    app.setStyleSheet(qss);
}

void paintCoverBackground(QPainter& painter, const QRect& rect,
                          const QColor& baseColor, const QPixmap& pixmap,
                          int opacityPercent) {
    painter.fillRect(rect, baseColor);
    if (pixmap.isNull() || opacityPercent <= 0 || rect.isEmpty()) {
        return;
    }
    const double alpha = std::clamp(opacityPercent, 0, 100) / 100.0;
    const QSize imgSize = pixmap.size();
    if (imgSize.isEmpty()) {
        return;
    }
    // 等比铺满裁剪居中（CSS background-size: cover）
    const double scaleX = static_cast<double>(rect.width()) / imgSize.width();
    const double scaleY = static_cast<double>(rect.height()) / imgSize.height();
    const double scale = std::max(scaleX, scaleY);
    const int drawW = static_cast<int>(std::ceil(imgSize.width() * scale));
    const int drawH = static_cast<int>(std::ceil(imgSize.height() * scale));
    const int drawX = rect.x() + (rect.width() - drawW) / 2;
    const int drawY = rect.y() + (rect.height() - drawH) / 2;

    painter.save();
    painter.setClipRect(rect);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setOpacity(alpha);
    painter.drawPixmap(QRect(drawX, drawY, drawW, drawH), pixmap);
    painter.restore();
}

ThemedBgWidget::ThemedBgWidget(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_StyledBackground, false);
}

void ThemedBgWidget::setBackground(const QColor& baseColor, const QString& imagePath,
                                   int opacityPercent) {
    baseColor_ = baseColor.isValid() ? baseColor : QColor(QStringLiteral("#FFFFFF"));
    opacity_ = std::clamp(opacityPercent, 0, 100);
    if (imagePath.trimmed().isEmpty()) {
        pixmap_ = QPixmap();
    } else {
        pixmap_ = QPixmap(imagePath.trimmed());
    }
    update();
}

void ThemedBgWidget::paintEvent(QPaintEvent* event) {
    QWidget::paintEvent(event);
    QPainter p(this);
    paintCoverBackground(p, rect(), baseColor_, pixmap_, opacity_);
}

} // namespace sshfm::ui
