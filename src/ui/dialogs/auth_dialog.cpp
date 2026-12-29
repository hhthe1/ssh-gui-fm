#include "ui/dialogs/auth_dialog.hpp"

#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

namespace sshfm::ui {

using core::ssh::AuthKind;
using core::ssh::AuthRequest;
using core::ssh::AuthResponse;

AuthDialog::AuthDialog(const AuthRequest& request, QWidget* parent)
    : QDialog(parent), request_(request) {
    setWindowTitle(titleFor(request.kind));
    setMinimumWidth(420);

    auto* layout = new QVBoxLayout(this);

    auto* promptLabel = new QLabel(QString::fromStdString(request_.prompt), this);
    promptLabel->setWordWrap(true);
    layout->addWidget(promptLabel);

    if (!request_.username.empty()) {
        auto* userLabel =
            new QLabel(QStringLiteral("用户: %1").arg(QString::fromStdString(request_.username)), this);
        layout->addWidget(userLabel);
    }

    edit_ = new QLineEdit(this);
    if (!request_.secretEcho) {
        edit_->setEchoMode(QLineEdit::Password);
    }
    layout->addWidget(edit_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    edit_->setFocus();
}

QString AuthDialog::titleFor(AuthKind kind) const {
    switch (kind) {
    case AuthKind::Password:              return QStringLiteral("密码认证");
    case AuthKind::Passphrase:            return QStringLiteral("私钥口令");
    case AuthKind::KeyboardInteractive:   return QStringLiteral("键盘交互认证 (2FA)");
    default:                              return QStringLiteral("认证");
    }
}

// static
AuthResponse AuthDialog::ask(QWidget* parent, const AuthRequest& request) {
    AuthDialog dialog(request, parent);
    if (dialog.exec() == QDialog::Accepted) {
        AuthResponse response;
        response.approved = true;
        response.secret = dialog.edit_->text().toStdString();
        return response;
    }
    return AuthResponse{false, {}};  // 用户取消
}

} // namespace sshfm::ui