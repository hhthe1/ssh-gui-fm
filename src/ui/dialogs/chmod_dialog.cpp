#include "ui/dialogs/chmod_dialog.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>

namespace sshfm::ui {

ChmodDialog::ChmodDialog(std::uint32_t currentMode, QWidget* parent)
    : QDialog(parent), mode_(currentMode & 07777u) {
    setWindowTitle(tr("修改权限 (chmod)"));
    setMinimumWidth(360);

    auto* layout = new QVBoxLayout(this);

    // 八进制输入
    auto* form = new QFormLayout;
    octalEdit_ = new QLineEdit(this);
    octalEdit_->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("^[0-7]{0,4}$")), this));
    form->addRow(tr("八进制 (0-777):"), octalEdit_);
    layout->addLayout(form);

    // rwx 九宫格（行 = u/g/o，列 = r/w/x）
    auto* grid = new QGridLayout;
    grid->addWidget(new QLabel(QString(), this), 0, 0);  // 角格留空
    const char* colTitles[] = {"r", "w", "x"};
    for (int col = 0; col < 3; ++col) {
        auto* title = new QLabel(QLatin1String(colTitles[col]), this);
        title->setAlignment(Qt::AlignCenter);
        grid->addWidget(title, 0, col + 1);
    }
    const QString rowTitles[] = {tr("用户 (u)"), tr("属组 (g)"), tr("其他人 (o)")};
    for (int row = 0; row < 3; ++row) {
        auto* rowTitle = new QLabel(rowTitles[row], this);
        grid->addWidget(rowTitle, row + 1, 0);
        for (int bit = 0; bit < 3; ++bit) {
            boxes_[row * 3 + bit] = new QCheckBox(this);
            connect(boxes_[row * 3 + bit], &QCheckBox::toggled, this,
                    [this](bool) { syncFromBoxes(); });
            grid->addWidget(boxes_[row * 3 + bit], row + 1, bit + 1, Qt::AlignCenter);
        }
    }
    layout->addLayout(grid);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    // 初始状态：mode_ → 勾选 → 文本。
    // 注意顺序：syncFromBoxes 是「勾选 → mode_/文本」方向——必须先 applyModeToBoxes
    // 把 currentMode 写入勾选，再 syncFromBoxes 同步文本；若直接 syncFromBoxes，
    // 全未勾选的初始状态会把传入的 currentMode 清零（原实现 bug，tests/qt 有回归用例）。
    applyModeToBoxes();
    syncFromBoxes();

    connect(octalEdit_, &QLineEdit::textChanged, this, [this](const QString&) {
        syncFromOctalText();
    });
}

void ChmodDialog::applyModeToBoxes() {
    // bit 序：boxes_[row*3+bit]，row: 0=u 1=g 2=o；bit: 0=r(4) 1=w(2) 2=x(1)；
    // 组偏移：u=<<6, g=<<3, o=<<0
    // 重入红线：setChecked 会同步触发 toggled → syncFromBoxes **重写 mode_**
    // （调试实证：i=0 后 mode_ 被嵌套调用从 644 覆写为 400，循环后续迭代全部
    // 按被覆写值计算 → 勾选被错误清除）。循环内必须使用局部快照。
    const std::uint32_t snapshot = mode_;
    for (int i = 0; i < 9; ++i) {
        const int bitValue = (i % 3 == 0) ? 4 : ((i % 3 == 1) ? 2 : 1);
        boxes_[i]->setChecked(
            (snapshot >> (3 * (2 - i / 3))) & static_cast<std::uint32_t>(bitValue));
    }
}

void ChmodDialog::syncFromBoxes() {
    // 保存/恢复而非无条件置 false：本函数会被 toggled 嵌套调用（applyModeToBoxes
    // 期间），无条件置 false 会解除外层 syncFromOctalText 的防重入守卫，
    // 导致 setText → textChanged 级联重入（调试实证）。
    const bool wasSyncing = syncing_;
    syncing_ = true;
    mode_ = 0;
    for (int i = 0; i < 9; ++i) {
        if (boxes_[i]->isChecked()) {
            const int bitValue = (i % 3 == 0) ? 4 : ((i % 3 == 1) ? 2 : 1);
            mode_ |= static_cast<std::uint32_t>(bitValue) << (3 * (2 - i / 3));
        }
    }
    octalEdit_->setText(QString::number(mode_, 8));
    syncing_ = wasSyncing;
}

void ChmodDialog::syncFromOctalText() {
    if (syncing_) {
        return;
    }
    const QString text = octalEdit_->text();
    if (text.isEmpty()) {
        return;
    }
    bool ok = false;
    const std::uint32_t value = text.toUInt(&ok, 8);
    if (!ok || value > 07777u) {
        return;  // 非法输入：保持勾选现状
    }
    syncing_ = true;
    mode_ = value & 07777u;
    applyModeToBoxes();
    syncing_ = false;
}

} // namespace sshfm::ui
