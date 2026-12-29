# ssh-gui-fm

跨平台（Windows / macOS / Linux）**原生 SSH 远程文件管理器**——纯 C++20 + Qt 6 Widgets + libssh，
定位 WinSCP / Transmit / ForkLift 的现代开源替代品。纯本地运行，严禁在远程服务器安装任何 agent。

- **状态**：Phase 0（工程骨架与构建链验证）
- **规格与调研**：见 `docs/`（项目研究报告、v2.0 复审报告；规格书 v2.1 结论已合入）
- **许可证**：GPL-3.0（发布阶段补充 LICENSE 全文）

## 构建（Windows）

前置：VS 2022 BuildTools（VCTools + Win11 SDK）、CMake ≥ 3.22、Ninja、vcpkg（`C:\vcpkg`）、Qt 6.10/6.11（aqtinstall，装于 `C:\Qt`）

```powershell
# 1) 安装非 Qt 依赖（vcpkg manifest 模式）
C:\vcpkg\vcpkg.exe install

# 2) 配置 + 构建（需在 VS 开发者环境中，或先 call vcvars64.bat）
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=C:\vcpkg\scripts\buildsystems\vcpkg.cmake -DCMAKE_PREFIX_PATH=C:\Qt\<版本>\msvc2022_64
cmake --build build

# 3) 离屏冒烟运行
$env:QT_QPA_PLATFORM = "offscreen"; $env:SSH_GUI_FM_SMOKE = "1"
.\build\ssh-gui-fm.exe
```

## 目录结构

见规格书 §3：`src/core`（纯 C++ 业务层，禁 Qt Widgets）、`src/ui`（Qt 表现层，仅主线程）、
`third_party/`（vendoring：qtkeychain / libvterm，见其 README）、`resources/`（图标/主题/翻译）、`.github/workflows/`（三平台 CI 冒烟）。
