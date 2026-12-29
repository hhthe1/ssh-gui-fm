#pragma once

// ============================================================================
// Phase 1 T1.5 — chmod 对话框：八进制输入与 rwx 九宫格勾选双向联动
// ============================================================================

#include <QDialog>

#include <cstdint>

class QCheckBox;
class QLineEdit;

namespace sshfm::ui {

class ChmodDialog : public QDialog {
    Q_OBJECT
public:
    /// currentMode：低 12 位 Unix 权限（0o7777）
    explicit ChmodDialog(std::uint32_t currentMode, QWidget* parent = nullptr);

    std::uint32_t selectedMode() const { return mode_; }

private:
    void syncFromBoxes();     // 勾选 → 八进制文本 + mode_
    void syncFromOctalText(); // 文本 → 勾选 + mode_（仅合法八进制 0-7777 时）
    void applyModeToBoxes();  // mode_ → 勾选（初始化/文本同步共用；bit 序见 .cpp）

    QLineEdit* octalEdit_ = nullptr;
    // boxes_[group*3 + bit]，group: 0=u 1=g 2=o；bit: 0=r 1=w 2=x
    QCheckBox* boxes_[9] = {};
    std::uint32_t mode_ = 0644;
    bool syncing_ = false;  // 防联动递归
};

} // namespace sshfm::ui
