# third_party — Vendoring 目录

按规格书 §2，以下依赖以 vendoring 方式引入（锁定上游 commit/tag，不随 vcpkg 升级漂移）：

| 依赖 | 来源 | 引入阶段 | 原因 |
| --- | --- | --- | --- |
| qtkeychain | frankosterfeld/qtkeychain（上游默认 Qt6：`BUILD_WITH_QT5=OFF`、目标 `qt6keychain`） | Phase 3 | vcpkg port（master 0.18.0）钉死 qt5-base/qt5-tools，与外部 Qt6 二进制冲突 |
| libvterm | neovim/libvterm fork（带 CMake，可在 Windows 构建） | Phase 3 | 上游无官方 CMake；QTermWidget 无 Windows 支持；fork 三端一致 |
| KSyntaxHighlighting（可选） | KDE syntax-highlighting（仅依赖 ecm+qtbase，排除 Win ARM64） | Phase 3 待定型 | 若 Qt 用官方二进制则需 vendoring |

## Vendoring 规则

1. 锁定上游 commit/tag 并登记于上表；
2. 尽量不修改上游代码，必要补丁存放于 `third_party/patches/` 并在此登记；
3. 上游许可证文件随源码一并保留。
