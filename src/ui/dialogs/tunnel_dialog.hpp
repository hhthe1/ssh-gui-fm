#pragma once

// ============================================================================
// SSH 隧道管理对话框（入口：文件 → SSH 隧道...）
// ============================================================================

#include <QDialog>

class QPushButton;
class QTableWidget;

namespace sshfm::core::profile {
class ProfileStore;
struct SshTunnel;
}

namespace sshfm::ui {

class TunnelManager;

class TunnelDialog : public QDialog {
    Q_OBJECT
public:
    explicit TunnelDialog(core::profile::ProfileStore* store,
                          TunnelManager* manager,
                          QWidget* parent = nullptr);

private:
    void reloadTable();
    void updateButtonStates();
    int selectedTunnelId() const;
    bool editTunnel(core::profile::SshTunnel& tunnel, bool isNew);
    void onAdd();
    void onEdit();
    void onDelete();
    void onStart();
    void onStop();
    void onStartAll();

    core::profile::ProfileStore* store_ = nullptr;
    TunnelManager* manager_ = nullptr;

    QTableWidget* table_ = nullptr;
    QPushButton* btnEdit_ = nullptr;
    QPushButton* btnDelete_ = nullptr;
    QPushButton* btnStart_ = nullptr;
    QPushButton* btnStop_ = nullptr;
};

} // namespace sshfm::ui
