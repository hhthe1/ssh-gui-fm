#pragma once

// ============================================================================
// 设置对话框（常规：传输方式 + 外部终端；主题：全局配色 + 背景图 + 透明度）
// ============================================================================

#include <QDialog>

#include "ui/scp_transfer.hpp"
#include "ui/terminal_launcher.hpp"
#include "ui/theme.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QSpinBox;

namespace sshfm::ui {

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(const TerminalSettings& initial,
                            TransferMode initialTransferMode,
                            const ThemeSettings& initialTheme,
                            const AutoReconnectSettings& initialReconnect,
                            const ConnectParams& sampleParams,
                            QWidget* parent = nullptr);

    TerminalSettings settings() const;
    TransferMode transferMode() const;
    ThemeSettings themeSettings() const;
    AutoReconnectSettings autoReconnectSettings() const;

signals:
    void applyRequested(const TerminalSettings& terminal,
                        TransferMode transferMode,
                        const ThemeSettings& theme,
                        const AutoReconnectSettings& reconnect);

private:
    void setupGeneralTab(QWidget* page, const TerminalSettings& initial,
                         TransferMode initialTransferMode,
                         const AutoReconnectSettings& initialReconnect);
    void setupThemeTab(QWidget* page, const ThemeSettings& initialTheme);
    void updateUiState();
    void browseExecutable();
    void onThemePresetChanged(int index);
    void pickColor(QString& targetHex, QPushButton* btn);
    void refreshColorButtons();
    void browseImage(QLineEdit* edit);

    ConnectParams sampleParams_;
    ThemeSettings theme_;

    // 常规页
    QComboBox* transferModeCombo_ = nullptr;
    QLabel* transferHint_ = nullptr;
    QCheckBox* autoReconnectCheck_ = nullptr;
    QSpinBox* autoReconnectIntervalSpin_ = nullptr;
    QLabel* autoReconnectHint_ = nullptr;
    QComboBox* presetCombo_ = nullptr;
    QLineEdit* execEdit_ = nullptr;
    QPushButton* browseBtn_ = nullptr;
    QLineEdit* argsEdit_ = nullptr;
    QLabel* argsHint_ = nullptr;
    QLabel* previewLabel_ = nullptr;

    // 主题页
    QComboBox* themePresetCombo_ = nullptr;
    QComboBox* languageCombo_ = nullptr;
    QPushButton* btnAccentColor_ = nullptr;
    QPushButton* btnWindowBgColor_ = nullptr;
    QPushButton* btnSurfaceBgColor_ = nullptr;
    QPushButton* btnTextColor_ = nullptr;
    QLineEdit* editorBgEdit_ = nullptr;
    QSlider* editorBgOpacitySlider_ = nullptr;
    QLabel* editorBgOpacityLabel_ = nullptr;
    QLineEdit* sidebarBgEdit_ = nullptr;
    QSlider* sidebarBgOpacitySlider_ = nullptr;
    QLabel* sidebarBgOpacityLabel_ = nullptr;
    QSlider* windowOpacitySlider_ = nullptr;
    QLabel* windowOpacityLabel_ = nullptr;
};

} // namespace sshfm::ui
