#include "ui/dialogs/hostkey_dialog.hpp"

#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace sshfm::ui {

using core::ssh::HostKeyInfo;
using core::ssh::HostKeyState;

HostKeyDialog::HostKeyDialog(const HostKeyInfo& info, QWidget* parent)
    : QDialog(parent), info_(info) {
    auto* layout = new QVBoxLayout(this);
    setMinimumWidth(520);

    fingerprintLabel_ = new QLabel(this);
    fingerprintLabel_->setTextFormat(Qt::PlainText);
    fingerprintLabel_->setWordWrap(true);
    fingerprintLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(fingerprintLabel_);
}

// static
bool HostKeyDialog::confirmUnknownHostKey(QWidget* parent, const HostKeyInfo& info) {
    HostKeyDialog dialog(info, parent);
    dialog.setWindowTitle(QStringLiteral("未知主机密钥 — TOFU 确认"));
    dialog.fingerprintLabel_->setText(QStringLiteral(
        "无法验证目标服务器的密钥：known_hosts 中没有该主机的记录。\n\n"
        "服务器主机密钥指纹 (SHA256)：\n%1\n\n"
        "请通过可信渠道核对指纹后决定是否接受。接受后将写入 known_hosts。")
        .arg(QString::fromStdString(info.fingerprintSha256)));

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("接受并继续"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("拒绝并断开"));
    dialog.layout()->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    return dialog.exec() == QDialog::Accepted;
}

// static
void HostKeyDialog::warnHostKeyMismatch(QWidget* parent, const HostKeyInfo& info) {
    HostKeyDialog dialog(info, parent);
    const bool changed = (info.state == HostKeyState::Changed);
    dialog.setWindowTitle(QStringLiteral("高危：主机密钥不匹配 — 连接已阻断"));

    // 红色高危样式（规格书 §5.2：指纹变更红色 MITM 警告）
    dialog.fingerprintLabel_->setStyleSheet(QStringLiteral(
        "QLabel { color: #ffffff; background-color: #c0392b; font-weight: bold;"
        " padding: 12px; border-radius: 4px; }"));
    dialog.fingerprintLabel_->setText(QStringLiteral(
        "%1\n\n"
        "服务器主机密钥指纹 (SHA256)：\n%2\n\n"
        "这可能是中间人攻击（MITM），也可能是服务器管理员更换了密钥。\n"
        "出于安全考虑，连接已被强制阻断，且无法通过任何操作解锁。\n"
        "如确认是服务器密钥变更，请人工核对后更新 known_hosts 再重试。")
        .arg(changed ? QStringLiteral("⚠ 主机密钥已变更 (CHANGED) —— 可能遭受中间人攻击！")
                     : QStringLiteral("⚠ 主机密钥类型不符 (OTHER) —— 可能遭受中间人攻击！"))
        .arg(QString::fromStdString(info.fingerprintSha256)));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    buttons->button(QDialogButtonBox::Close)->setText(QStringLiteral("阻断并断开"));
    dialog.layout()->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::reject);

    dialog.exec();  // 仅展示；核心层已无条件中止（防 MITM 硬阻断）
}

} // namespace sshfm::ui