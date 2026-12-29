#pragma once

// ============================================================================
// 内置高分矢量图标集（SVG → 多倍率 QIcon，零外部资源依赖）
//
// 统一替换 Windows 默认 QStyle 系统图标，在 100%~200% DPI 缩放下保持锐利清晰。
// ============================================================================

#include <QIcon>
#include <QString>

namespace sshfm::ui {

/// 按逻辑名称返回缓存的矢量 QIcon（支持 16/20/24/32 px @1x/@2x）。
QIcon appIcon(const QString& name);

/// 根据文件名扩展名推断图标名（用于远端与本地文件列表统一着色图标）。
QString fileIconNameForFileName(const QString& fileName);

} // namespace sshfm::ui
