#pragma once

// ============================================================================
// 设置对话框（外部终端选择：PowerShell / Windows Terminal / CMD / Tabby / 自定义）
// ============================================================================

#include <QDialog>

#include "ui/terminal_launcher.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace sshfm::ui {

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(const TerminalSettings& initial,
                            const ConnectParams& sampleParams,
                            QWidget* parent = nullptr);

    TerminalSettings settings() const;

private:
    void updateUiState();
    void browseExecutable();

    ConnectParams sampleParams_;
    QComboBox* presetCombo_ = nullptr;
    QLineEdit* execEdit_ = nullptr;
    QPushButton* browseBtn_ = nullptr;
    QLineEdit* argsEdit_ = nullptr;
    QLabel* argsHint_ = nullptr;
    QLabel* previewLabel_ = nullptr;
};

} // namespace sshfm::ui
