#pragma once

// ============================================================================
// 全局主题引擎（ThemeSettings + 动态 QSS + QPalette + 背景图渲染）
//
// 覆盖整个程序：主窗口、菜单、工具栏、标签栏、侧边栏、本地/远端文件列表、
// 传输队列、对话框、代码编辑器，并支持编辑窗口与侧边栏背景图与透明度设置。
// ============================================================================

#include <QColor>
#include <QPixmap>
#include <QString>
#include <QWidget>

class QApplication;
class QPainter;
class QRect;

namespace sshfm::core::profile {
class ProfileStore;
}

namespace sshfm::ui {

enum class ThemePreset {
    Light,
    Dark,
    Custom,
};

enum class UiLanguage {
    ZhCn,
    EnUs,
};

struct ThemeSettings {
    ThemePreset preset = ThemePreset::Light;
    UiLanguage language = UiLanguage::ZhCn;
    QString accentColor = QStringLiteral("#2563EB");
    QString windowBg = QStringLiteral("#F8FAFC");
    QString surfaceBg = QStringLiteral("#FFFFFF");
    QString textColor = QStringLiteral("#0F172A");

    QString editorBgImage;        // 文本编辑窗口背景图路径（空 = 无）
    int editorBgOpacity = 18;     // 0..100（背景图叠加不透明度 %）
    QString sidebarBgImage;       // 侧边栏背景图路径（空 = 无）
    int sidebarBgOpacity = 22;    // 0..100（背景图叠加不透明度 %）
    int windowOpacity = 100;      // 40..100（窗口整体不透明度 %）
};

QString themePresetKey(ThemePreset preset);
ThemePreset themePresetFromKey(const QString& key);
QString themePresetDisplayName(ThemePreset preset);

QString uiLanguageKey(UiLanguage lang);
UiLanguage uiLanguageFromKey(const QString& key);
QString uiLanguageDisplayName(UiLanguage lang);
UiLanguage loadUiLanguage(const core::profile::ProfileStore* store);
/// 安装/卸载语言翻译器；返回是否成功就绪。
bool applyAppLanguage(QApplication& app, UiLanguage lang);

ThemeSettings lightThemePreset();
ThemeSettings darkThemePreset();
bool isThemeDark(const ThemeSettings& settings);

ThemeSettings loadThemeSettings(const core::profile::ProfileStore* store);
bool saveThemeSettings(core::profile::ProfileStore* store,
                       const ThemeSettings& settings,
                       QString& errorOut);

/// 应用全局 QPalette + 动态 QSS 至整个 QApplication。
void applyAppTheme(QApplication& app, const ThemeSettings& settings = lightThemePreset());

/// 按 cover（等比铺满裁剪居中）方式在 baseColor 之上按 opacityPercent% 绘制背景图。
void paintCoverBackground(QPainter& painter, const QRect& rect,
                          const QColor& baseColor, const QPixmap& pixmap,
                          int opacityPercent);

/// 轻量背景图容器（用于包裹远端文件列表等非自定义子类的面板）。
class ThemedBgWidget : public QWidget {
public:
    explicit ThemedBgWidget(QWidget* parent = nullptr);

    void setBackground(const QColor& baseColor, const QString& imagePath, int opacityPercent);
    bool hasBackgroundImage() const noexcept { return !pixmap_.isNull() && opacity_ > 0; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QColor baseColor_ = QColor(QStringLiteral("#FFFFFF"));
    QPixmap pixmap_;
    int opacity_ = 0;
};

} // namespace sshfm::ui
