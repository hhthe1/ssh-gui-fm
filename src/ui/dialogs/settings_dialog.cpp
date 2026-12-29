#include "ui/dialogs/settings_dialog.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace sshfm::ui {

SettingsDialog::SettingsDialog(const TerminalSettings& initial,
                               const ConnectParams& sampleParams,
                               QWidget* parent)
    : QDialog(parent), sampleParams_(sampleParams) {
    setWindowTitle(tr("设置"));
    setMinimumWidth(520);

    if (sampleParams_.host.empty() && sampleParams_.sshAlias.empty()) {
        sampleParams_.sshAlias = "my-server";
    }

    auto* vbox = new QVBoxLayout(this);
    auto* form = new QFormLayout();

    presetCombo_ = new QComboBox(this);
    presetCombo_->addItem(terminalPresetDisplayName(TerminalPreset::PowerShell),
                          terminalPresetKey(TerminalPreset::PowerShell));
    presetCombo_->addItem(terminalPresetDisplayName(TerminalPreset::WindowsTerminal),
                          terminalPresetKey(TerminalPreset::WindowsTerminal));
    presetCombo_->addItem(terminalPresetDisplayName(TerminalPreset::Cmd),
                          terminalPresetKey(TerminalPreset::Cmd));
    presetCombo_->addItem(terminalPresetDisplayName(TerminalPreset::Tabby),
                          terminalPresetKey(TerminalPreset::Tabby));
    presetCombo_->addItem(terminalPresetDisplayName(TerminalPreset::Custom),
                          terminalPresetKey(TerminalPreset::Custom));
    const int idx = presetCombo_->findData(terminalPresetKey(initial.preset));
    presetCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
    form->addRow(tr("外部终端(&T):"), presetCombo_);

    auto* execRow = new QHBoxLayout();
    execEdit_ = new QLineEdit(initial.customExecutable, this);
    execEdit_->setPlaceholderText(tr("留空则自动探测系统路径"));
    browseBtn_ = new QPushButton(tr("浏览..."), this);
    execRow->addWidget(execEdit_, 1);
    execRow->addWidget(browseBtn_);
    form->addRow(tr("程序路径(&P):"), execRow);

    argsEdit_ = new QLineEdit(initial.argsTemplate, this);
    argsEdit_->setPlaceholderText(tr("留空使用默认安全启动参数（支持 {ssh_cmd} / {title}）"));
    form->addRow(tr("参数模板(&A):"), argsEdit_);

    argsHint_ = new QLabel(
        tr("可用占位符：{ssh_cmd}（SSH 连接命令）、{title}（窗口标题）"), this);
    argsHint_->setStyleSheet(QStringLiteral("color: #6b7280; font-size: 11px;"));
    form->addRow(QString(), argsHint_);

    previewLabel_ = new QLabel(this);
    previewLabel_->setWordWrap(true);
    previewLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewLabel_->setStyleSheet(QStringLiteral(
        "background: #f3f4f6; border: 1px solid #d1d5db; border-radius: 4px; padding: 6px; "
        "font-family: Consolas, monospace; font-size: 11px;"));
    form->addRow(tr("启动预览:"), previewLabel_);

    vbox->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    vbox->addWidget(buttons);

    connect(presetCombo_, &QComboBox::currentIndexChanged, this, &SettingsDialog::updateUiState);
    connect(execEdit_, &QLineEdit::textChanged, this, &SettingsDialog::updateUiState);
    connect(argsEdit_, &QLineEdit::textChanged, this, &SettingsDialog::updateUiState);
    connect(browseBtn_, &QPushButton::clicked, this, &SettingsDialog::browseExecutable);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updateUiState();
}

TerminalSettings SettingsDialog::settings() const {
    TerminalSettings s;
    s.preset = terminalPresetFromKey(presetCombo_->currentData().toString());
    s.customExecutable = execEdit_->text().trimmed();
    s.argsTemplate = argsEdit_->text().trimmed();
    return s;
}

void SettingsDialog::browseExecutable() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("选择终端程序"), execEdit_->text(),
        tr("可执行文件 (*.exe);;所有文件 (*)"));
    if (!path.isEmpty()) {
        execEdit_->setText(path);
    }
}

void SettingsDialog::updateUiState() {
    const TerminalSettings s = settings();
    const bool showArgs =
        (s.preset == TerminalPreset::Tabby || s.preset == TerminalPreset::Custom);
    argsEdit_->setVisible(showArgs);
    argsHint_->setVisible(showArgs);
    if (s.preset == TerminalPreset::Tabby && argsEdit_->placeholderText().isEmpty()) {
        argsEdit_->setPlaceholderText(QStringLiteral("run -- {ssh_cmd}"));
    }

    const QString exe = resolveTerminalExecutable(s);
    const QString sshPreview = buildSshCommand(sampleParams_, QStringLiteral("/home/user/project"), false);
    if (exe.isEmpty()) {
        previewLabel_->setText(tr("（未找到可执行文件，请手动选择程序路径）"));
    } else {
        previewLabel_->setText(tr("程序：%1\nSSH：%2").arg(exe, sshPreview));
    }
}

} // namespace sshfm::ui
