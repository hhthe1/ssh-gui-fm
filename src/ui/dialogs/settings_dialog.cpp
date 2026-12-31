#include "ui/dialogs/settings_dialog.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace sshfm::ui {

namespace {

void styleColorButton(QPushButton* btn, const QString& hex) {
    const QColor c(hex);
    const bool dark = (0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue()) < 128.0;
    btn->setText(c.name(QColor::HexRgb).toUpper());
    btn->setStyleSheet(
        QStringLiteral("QPushButton { background-color: %1; color: %2; "
                       "border: 1px solid #64748B; border-radius: 5px; padding: 4px 12px; }")
            .arg(c.name(QColor::HexRgb),
                 dark ? QStringLiteral("#FFFFFF") : QStringLiteral("#0F172A")));
}

} // namespace

SettingsDialog::SettingsDialog(const TerminalSettings& initial,
                               TransferMode initialTransferMode,
                               const ThemeSettings& initialTheme,
                               const AutoReconnectSettings& initialReconnect,
                               const ConnectParams& sampleParams,
                               QWidget* parent)
    : QDialog(parent), sampleParams_(sampleParams), theme_(initialTheme) {
    setWindowTitle(tr("设置"));
    setMinimumWidth(560);

    if (sampleParams_.host.empty() && sampleParams_.sshAlias.empty()) {
        sampleParams_.sshAlias = "my-server";
    }

    auto* vbox = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);

    auto* generalPage = new QWidget(tabs);
    setupGeneralTab(generalPage, initial, initialTransferMode, initialReconnect);
    tabs->addTab(generalPage, tr("常规"));

    auto* themePage = new QWidget(tabs);
    setupThemeTab(themePage, initialTheme);
    tabs->addTab(themePage, tr("主题"));

    vbox->addWidget(tabs, 1);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Apply)->setText(tr("应用"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    vbox->addWidget(buttons);

    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this] {
        emit applyRequested(settings(), transferMode(), themeSettings(), autoReconnectSettings());
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updateUiState();
}

void SettingsDialog::setupGeneralTab(QWidget* page, const TerminalSettings& initial,
                                     TransferMode initialTransferMode,
                                     const AutoReconnectSettings& initialReconnect) {
    auto* form = new QFormLayout(page);
    form->setContentsMargins(12, 12, 12, 12);

    transferModeCombo_ = new QComboBox(page);
    transferModeCombo_->addItem(transferModeDisplayName(TransferMode::Sftp),
                                transferModeKey(TransferMode::Sftp));
    transferModeCombo_->addItem(transferModeDisplayName(TransferMode::Scp),
                                transferModeKey(TransferMode::Scp));
    const int tmIdx = transferModeCombo_->findData(transferModeKey(initialTransferMode));
    transferModeCombo_->setCurrentIndex(tmIdx >= 0 ? tmIdx : 0);
    form->addRow(tr("传输方式(&F):"), transferModeCombo_);

    transferHint_ = new QLabel(page);
    transferHint_->setWordWrap(true);
    transferHint_->setStyleSheet(QStringLiteral("font-size: 11px; opacity: 0.78;"));
    form->addRow(QString(), transferHint_);

    // ---- 自动续连 ----
    auto* reconnectRow = new QHBoxLayout();
    autoReconnectCheck_ = new QCheckBox(tr("每隔固定秒数探测连接并自动重连"), page);
    autoReconnectCheck_->setChecked(initialReconnect.enabled);
    autoReconnectIntervalSpin_ = new QSpinBox(page);
    autoReconnectIntervalSpin_->setRange(5, 300);
    autoReconnectIntervalSpin_->setValue(std::clamp(initialReconnect.intervalSec, 5, 300));
    autoReconnectIntervalSpin_->setSuffix(tr(" 秒"));
    autoReconnectIntervalSpin_->setMinimumWidth(84);
    reconnectRow->addWidget(autoReconnectCheck_);
    reconnectRow->addSpacing(8);
    reconnectRow->addWidget(autoReconnectIntervalSpin_);
    reconnectRow->addStretch(1);
    form->addRow(tr("自动续连(&R):"), reconnectRow);

    autoReconnectHint_ = new QLabel(
        tr("检测到连接意外断开后自动重连并恢复当前远端目录；手动断开或点击「停止连接」不会触发重连。"),
        page);
    autoReconnectHint_->setWordWrap(true);
    autoReconnectHint_->setStyleSheet(QStringLiteral("font-size: 11px; opacity: 0.78;"));
    form->addRow(QString(), autoReconnectHint_);

    connect(autoReconnectCheck_, &QCheckBox::toggled, this, &SettingsDialog::updateUiState);

    presetCombo_ = new QComboBox(page);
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
    execEdit_ = new QLineEdit(initial.customExecutable, page);
    execEdit_->setPlaceholderText(tr("留空则自动探测系统路径"));
    browseBtn_ = new QPushButton(tr("浏览..."), page);
    execRow->addWidget(execEdit_, 1);
    execRow->addWidget(browseBtn_);
    form->addRow(tr("程序路径(&P):"), execRow);

    argsEdit_ = new QLineEdit(initial.argsTemplate, page);
    argsEdit_->setPlaceholderText(tr("留空使用默认安全启动参数（支持 {ssh_cmd} / {title}）"));
    form->addRow(tr("参数模板(&A):"), argsEdit_);

    argsHint_ = new QLabel(
        tr("可用占位符：{ssh_cmd}（SSH 连接命令）、{title}（窗口标题）"), page);
    argsHint_->setStyleSheet(QStringLiteral("font-size: 11px; opacity: 0.78;"));
    form->addRow(QString(), argsHint_);

    previewLabel_ = new QLabel(page);
    previewLabel_->setWordWrap(true);
    previewLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewLabel_->setStyleSheet(QStringLiteral(
        "border: 1px solid #64748B; border-radius: 4px; padding: 6px; "
        "font-family: Consolas, monospace; font-size: 11px;"));
    form->addRow(tr("启动预览:"), previewLabel_);

    connect(transferModeCombo_, &QComboBox::currentIndexChanged, this,
            &SettingsDialog::updateUiState);
    connect(presetCombo_, &QComboBox::currentIndexChanged, this, &SettingsDialog::updateUiState);
    connect(execEdit_, &QLineEdit::textChanged, this, &SettingsDialog::updateUiState);
    connect(argsEdit_, &QLineEdit::textChanged, this, &SettingsDialog::updateUiState);
    connect(browseBtn_, &QPushButton::clicked, this, &SettingsDialog::browseExecutable);
}

void SettingsDialog::setupThemeTab(QWidget* page, const ThemeSettings& initialTheme) {
    auto* vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(12, 12, 12, 12);
    vbox->setSpacing(10);

    // ---- 整体配色 ----
    auto* colorGroup = new QGroupBox(tr("全局配色"), page);
    auto* cf = new QFormLayout(colorGroup);

    themePresetCombo_ = new QComboBox(colorGroup);
    themePresetCombo_->addItem(themePresetDisplayName(ThemePreset::Light),
                               themePresetKey(ThemePreset::Light));
    themePresetCombo_->addItem(themePresetDisplayName(ThemePreset::Dark),
                               themePresetKey(ThemePreset::Dark));
    themePresetCombo_->addItem(themePresetDisplayName(ThemePreset::Custom),
                               themePresetKey(ThemePreset::Custom));
    const int pIdx = themePresetCombo_->findData(themePresetKey(initialTheme.preset));
    themePresetCombo_->setCurrentIndex(pIdx >= 0 ? pIdx : 0);
    cf->addRow(tr("主题预设:"), themePresetCombo_);

    languageCombo_ = new QComboBox(colorGroup);
    languageCombo_->addItem(uiLanguageDisplayName(UiLanguage::ZhCn),
                            uiLanguageKey(UiLanguage::ZhCn));
    languageCombo_->addItem(uiLanguageDisplayName(UiLanguage::EnUs),
                            uiLanguageKey(UiLanguage::EnUs));
    const int lIdx = languageCombo_->findData(uiLanguageKey(initialTheme.language));
    languageCombo_->setCurrentIndex(lIdx >= 0 ? lIdx : 0);
    cf->addRow(tr("界面语言 / Language:"), languageCombo_);

    auto* colorGrid = new QHBoxLayout();
    auto makeColorCell = [&](const QString& label, QPushButton*& btn) {
        auto* cell = new QVBoxLayout();
        cell->setSpacing(3);
        cell->addWidget(new QLabel(label, colorGroup));
        btn = new QPushButton(colorGroup);
        btn->setMinimumWidth(96);
        cell->addWidget(btn);
        colorGrid->addLayout(cell);
    };
    makeColorCell(tr("主色调"), btnAccentColor_);
    makeColorCell(tr("窗口背景"), btnWindowBgColor_);
    makeColorCell(tr("面板表面"), btnSurfaceBgColor_);
    makeColorCell(tr("文字颜色"), btnTextColor_);
    colorGrid->addStretch(1);
    cf->addRow(tr("自定义色:"), colorGrid);
    vbox->addWidget(colorGroup);

    // ---- 背景图片 ----
    auto* bgGroup = new QGroupBox(tr("背景图片与透明度"), page);
    auto* bf = new QFormLayout(bgGroup);

    auto makeImageRow = [&](const QString& initialPath, QLineEdit*& edit) {
        auto* row = new QHBoxLayout();
        edit = new QLineEdit(initialPath, bgGroup);
        edit->setPlaceholderText(tr("未设置背景图片（支持 png / jpg / webp / bmp）"));
        auto* btnPick = new QPushButton(tr("选择..."), bgGroup);
        auto* btnClear = new QPushButton(tr("清除"), bgGroup);
        row->addWidget(edit, 1);
        row->addWidget(btnPick);
        row->addWidget(btnClear);
        connect(btnPick, &QPushButton::clicked, this, [this, edit] { browseImage(edit); });
        connect(btnClear, &QPushButton::clicked, edit, &QLineEdit::clear);
        return row;
    };

    auto makeSliderRow = [&](int value, int lo, int hi, QSlider*& slider, QLabel*& label) {
        auto* row = new QHBoxLayout();
        slider = new QSlider(Qt::Horizontal, bgGroup);
        slider->setRange(lo, hi);
        slider->setValue(value);
        label = new QLabel(QStringLiteral("%1%").arg(value), bgGroup);
        label->setFixedWidth(42);
        row->addWidget(slider, 1);
        row->addWidget(label);
        connect(slider, &QSlider::valueChanged, label, [label](int v) {
            label->setText(QStringLiteral("%1%").arg(v));
        });
        return row;
    };

    bf->addRow(tr("编辑窗口背景:"), makeImageRow(initialTheme.editorBgImage, editorBgEdit_));
    bf->addRow(tr("编辑背景透明度:"),
               makeSliderRow(initialTheme.editorBgOpacity, 0, 100, editorBgOpacitySlider_,
                             editorBgOpacityLabel_));
    bf->addRow(tr("侧边栏背景:"), makeImageRow(initialTheme.sidebarBgImage, sidebarBgEdit_));
    bf->addRow(tr("侧边栏透明度:"),
               makeSliderRow(initialTheme.sidebarBgOpacity, 0, 100, sidebarBgOpacitySlider_,
                             sidebarBgOpacityLabel_));
    bf->addRow(tr("窗口整体透明度:"),
               makeSliderRow(initialTheme.windowOpacity, 40, 100, windowOpacitySlider_,
                             windowOpacityLabel_));
    vbox->addWidget(bgGroup);

    auto* btnReset = new QPushButton(tr("恢复默认浅色主题"), page);
    auto* resetRow = new QHBoxLayout();
    resetRow->addWidget(btnReset);
    resetRow->addStretch(1);
    vbox->addLayout(resetRow);
    vbox->addStretch(1);

    refreshColorButtons();

    connect(themePresetCombo_, &QComboBox::currentIndexChanged, this,
            &SettingsDialog::onThemePresetChanged);
    connect(btnAccentColor_, &QPushButton::clicked, this, [this] {
        pickColor(theme_.accentColor, btnAccentColor_);
    });
    connect(btnWindowBgColor_, &QPushButton::clicked, this, [this] {
        pickColor(theme_.windowBg, btnWindowBgColor_);
    });
    connect(btnSurfaceBgColor_, &QPushButton::clicked, this, [this] {
        pickColor(theme_.surfaceBg, btnSurfaceBgColor_);
    });
    connect(btnTextColor_, &QPushButton::clicked, this, [this] {
        pickColor(theme_.textColor, btnTextColor_);
    });
    connect(btnReset, &QPushButton::clicked, this, [this] {
        theme_ = lightThemePreset();
        const int idx = themePresetCombo_->findData(themePresetKey(ThemePreset::Light));
        themePresetCombo_->setCurrentIndex(idx >= 0 ? idx : 0);
        editorBgEdit_->clear();
        sidebarBgEdit_->clear();
        editorBgOpacitySlider_->setValue(18);
        sidebarBgOpacitySlider_->setValue(22);
        windowOpacitySlider_->setValue(100);
        refreshColorButtons();
    });
}

void SettingsDialog::onThemePresetChanged(int) {
    const ThemePreset preset = themePresetFromKey(themePresetCombo_->currentData().toString());
    if (preset == ThemePreset::Light) {
        const ThemeSettings base = lightThemePreset();
        theme_.preset = ThemePreset::Light;
        theme_.accentColor = base.accentColor;
        theme_.windowBg = base.windowBg;
        theme_.surfaceBg = base.surfaceBg;
        theme_.textColor = base.textColor;
    } else if (preset == ThemePreset::Dark) {
        const ThemeSettings base = darkThemePreset();
        theme_.preset = ThemePreset::Dark;
        theme_.accentColor = base.accentColor;
        theme_.windowBg = base.windowBg;
        theme_.surfaceBg = base.surfaceBg;
        theme_.textColor = base.textColor;
    } else {
        theme_.preset = ThemePreset::Custom;
    }
    refreshColorButtons();
}

void SettingsDialog::pickColor(QString& targetHex, QPushButton* btn) {
    const QColor chosen = QColorDialog::getColor(QColor(targetHex), this, tr("选择颜色"));
    if (!chosen.isValid()) {
        return;
    }
    targetHex = chosen.name(QColor::HexRgb);
    theme_.preset = ThemePreset::Custom;
    const int customIdx = themePresetCombo_->findData(themePresetKey(ThemePreset::Custom));
    if (customIdx >= 0 && themePresetCombo_->currentIndex() != customIdx) {
        themePresetCombo_->blockSignals(true);
        themePresetCombo_->setCurrentIndex(customIdx);
        themePresetCombo_->blockSignals(false);
    }
    styleColorButton(btn, targetHex);
}

void SettingsDialog::refreshColorButtons() {
    styleColorButton(btnAccentColor_, theme_.accentColor);
    styleColorButton(btnWindowBgColor_, theme_.windowBg);
    styleColorButton(btnSurfaceBgColor_, theme_.surfaceBg);
    styleColorButton(btnTextColor_, theme_.textColor);
}

void SettingsDialog::browseImage(QLineEdit* edit) {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("选择背景图片"), edit->text(),
        tr("图片文件 (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;所有文件 (*)"));
    if (!path.isEmpty()) {
        edit->setText(path);
    }
}

TerminalSettings SettingsDialog::settings() const {
    TerminalSettings s;
    s.preset = terminalPresetFromKey(presetCombo_->currentData().toString());
    s.customExecutable = execEdit_->text().trimmed();
    s.argsTemplate = argsEdit_->text().trimmed();
    return s;
}

TransferMode SettingsDialog::transferMode() const {
    return transferModeFromKey(transferModeCombo_->currentData().toString());
}

AutoReconnectSettings SettingsDialog::autoReconnectSettings() const {
    AutoReconnectSettings s;
    s.enabled = autoReconnectCheck_ != nullptr && autoReconnectCheck_->isChecked();
    s.intervalSec = autoReconnectIntervalSpin_ != nullptr ? autoReconnectIntervalSpin_->value() : 15;
    return s;
}

ThemeSettings SettingsDialog::themeSettings() const {
    ThemeSettings s = theme_;
    s.preset = themePresetFromKey(themePresetCombo_->currentData().toString());
    s.language = uiLanguageFromKey(languageCombo_->currentData().toString());
    s.editorBgImage = editorBgEdit_->text().trimmed();
    s.editorBgOpacity = editorBgOpacitySlider_->value();
    s.sidebarBgImage = sidebarBgEdit_->text().trimmed();
    s.sidebarBgOpacity = sidebarBgOpacitySlider_->value();
    s.windowOpacity = windowOpacitySlider_->value();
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
    const TransferMode mode = transferMode();
    if (mode == TransferMode::Scp) {
        const QString scpExe = findScpExecutable();
        if (scpExe.isEmpty()) {
            transferHint_->setText(
                tr("未检测到系统 scp.exe，请安装 Windows OpenSSH 客户端或切回 libssh SFTP。"));
        } else {
            transferHint_->setText(
                tr("使用 %1 执行文件/目录传输（自动复用跳板与 sshfm-askpass 凭据）。").arg(scpExe));
        }
    } else {
        transferHint_->setText(
            tr("内置 libssh SFTP 异步滑窗管道，支持实时字节进度与并发控制。"));
    }

    const bool reconnectOn = autoReconnectCheck_ != nullptr && autoReconnectCheck_->isChecked();
    if (autoReconnectIntervalSpin_ != nullptr) {
        autoReconnectIntervalSpin_->setEnabled(reconnectOn);
    }

    const TerminalSettings s = settings();
    const bool showArgs =
        (s.preset == TerminalPreset::Tabby || s.preset == TerminalPreset::Custom);
    argsEdit_->setVisible(showArgs);
    argsHint_->setVisible(showArgs);

    const QString exe = resolveTerminalExecutable(s);
    const QString sshPreview = buildSshCommand(sampleParams_, QStringLiteral("/home/user/project"), false);
    if (exe.isEmpty()) {
        previewLabel_->setText(tr("（未找到可执行文件，请手动选择程序路径）"));
    } else {
        previewLabel_->setText(tr("程序：%1\nSSH：%2").arg(exe, sshPreview));
    }
}

} // namespace sshfm::ui
