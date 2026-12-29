#pragma once

// ============================================================================
// Phase 1 T1.2 — 认证对话框（密码 / 私钥口令 / Keyboard-Interactive 输入）
// ui/ 层：仅主线程。与 core 的交互只经 AuthRequest/AuthResponse（零 Qt 泄漏）。
// ============================================================================

#include <QDialog>

#include "core/ssh/session_thread.hpp"

class QLabel;
class QLineEdit;

namespace sshfm::ui {

/// 通用秘密输入对话框：标题/提示按 AuthKind 区分，secretEcho=false 时掩码输入。
class AuthDialog : public QDialog {
    Q_OBJECT
public:
    explicit AuthDialog(const core::ssh::AuthRequest& request, QWidget* parent = nullptr);

    /// 模态展示并返回用户选择（取消 → approved=false）。
    static core::ssh::AuthResponse ask(QWidget* parent, const core::ssh::AuthRequest& request);

private:
    QString titleFor(core::ssh::AuthKind kind) const;

    core::ssh::AuthRequest request_;
    QLineEdit* edit_ = nullptr;
};

} // namespace sshfm::ui