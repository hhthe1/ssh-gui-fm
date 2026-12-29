#pragma once

// ============================================================================
// Phase 1 T1.2 — 主机密钥（HostKey）对话框
//   confirmUnknownHostKey：TOFU 确认（展示 SHA256 指纹，接受/拒绝）
//   warnHostKeyMismatch  ：CHANGED/OTHER 红色高危阻断展示（仅展示，核心已强制中止）
// 规格依据：v2.1 §5.2 + 复审 N4（官方 examples/knownhosts.c 同构流程）。
// ============================================================================

#include <QDialog>

#include "core/ssh/session_opener.hpp"

class QLabel;

namespace sshfm::ui {

class HostKeyDialog : public QDialog {
    Q_OBJECT
public:
    explicit HostKeyDialog(const core::ssh::HostKeyInfo& info, QWidget* parent = nullptr);

    /// TOFU 确认：true=接受（核心随后写 known_hosts）/ false=拒绝并中止连接。
    static bool confirmUnknownHostKey(QWidget* parent, const core::ssh::HostKeyInfo& info);

    /// CHANGED/OTHER 红色高危警告：单「阻断并断开」按钮，纯展示（核心无条件中止）。
    static void warnHostKeyMismatch(QWidget* parent, const core::ssh::HostKeyInfo& info);

private:
    core::ssh::HostKeyInfo info_;
    QLabel* fingerprintLabel_ = nullptr;
};

} // namespace sshfm::ui