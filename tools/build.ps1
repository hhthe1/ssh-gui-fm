# Compatible with Windows PowerShell 5.1+ and PowerShell 7+ (no PS7-only syntax used).
<#
  ssh-gui-fm Windows dev build script (Phase 0+).

  - Enters the VS 2022 BuildTools x64 developer environment
  - Removes the misleading VCPKG_ROOT injected by vcvars (VS-bundled legacy vcpkg)
    and points it at C:\vcpkg instead
  - Configures (vcpkg manifest toolchain + Qt 6.11.3 prefix) and builds with Ninja
  - Runs the offscreen smoke test (SSH_GUI_FM_SMOKE=1, QT_QPA_PLATFORM=offscreen)

  Usage:
    pwsh -File tools\build.ps1             # incremental build + smoke
    pwsh -File tools\build.ps1 -Configure  # force full reconfigure (after vcpkg.json changes)
    pwsh -File tools\build.ps1 -NoSmoke    # build only
    pwsh -File tools\build.ps1 -ItTests    # also build real-sshd IT targets (-DSSHFM_IT_TESTS=ON)
#>
param(
    [switch]$Configure,
    [switch]$NoSmoke,
    [switch]$ItTests
)

$ErrorActionPreference = 'Stop'

# MSVC 消息语言 → 英文：ninja 依赖解析 cl.exe /showIncludes 输出（"Note: including
# file:"）生成头文件依赖（depfiles）；中文区域设置下输出为「注意: 包含文件:」无法
# 被解析 → 仅头文件变化的消费方 obj 永不重编（陈旧 obj 栈布局失配，phase1 日志
# §3.4/§5.3-7/§6.3-5/§6.7/§6.8 五例实证的根因）。VSLANG=1033 永久修复。
$env:VSLANG = '1033'

$RepoRoot  = Split-Path -Parent $PSScriptRoot
$VcVars    = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$VcpkgRoot = 'C:\vcpkg'
$QtPrefix  = 'C:\Qt\6.11.3\msvc2022_64'
$BuildDir  = Join-Path $RepoRoot 'build'

if (-not (Test-Path $VcVars)) { throw "vcvars64.bat not found: $VcVars" }
if (-not (Test-Path $QtPrefix)) { throw "Qt prefix not found: $QtPrefix" }

# --- Import the MSVC x64 developer environment into this process ---
$envDump = & cmd /c "call `"$VcVars`" >nul 2>&1 && set"
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path ("Env:" + $Matches[1]) -Value $Matches[2]
    }
}

# vcvars sets VCPKG_ROOT to the VS-bundled legacy vcpkg path; drop it and use C:\vcpkg
Remove-Item Env:VCPKG_ROOT -ErrorAction SilentlyContinue
$env:VCPKG_ROOT = $VcpkgRoot

$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links\cmake.exe' }
if (-not (Test-Path $cmake)) { throw "cmake not found" }

# --- Configure ---
$needConfigure = $Configure -or -not (Test-Path (Join-Path $BuildDir 'build.ninja'))
if ($needConfigure) {
    $extraArgs = @()
    if ($ItTests) { $extraArgs += '-DSSHFM_IT_TESTS=ON' }
    & $cmake -S $RepoRoot -B $BuildDir -G Ninja `
        "-DCMAKE_TOOLCHAIN_FILE=$VcpkgRoot/scripts/buildsystems/vcpkg.cmake" `
        "-DCMAKE_PREFIX_PATH=$QtPrefix" `
        -DCMAKE_BUILD_TYPE=Release @extraArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed (exit $LASTEXITCODE)" }
}

# --- Build ---
& $cmake --build $BuildDir
if ($LASTEXITCODE -ne 0) { throw "Build failed (exit $LASTEXITCODE)" }
Write-Host 'BUILD OK'

# --- Smoke run (offscreen) ---
if (-not $NoSmoke) {
    $exe = Join-Path $BuildDir 'ssh-gui-fm.exe'
    if (-not (Test-Path $exe)) { throw "executable not found: $exe" }

    # Qt DLLs must be reachable; vcpkg applocal-deps already copied spdlog/fmt DLLs next to the exe
    $env:PATH = (Join-Path $QtPrefix 'bin') + ';' + $env:PATH
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:SSH_GUI_FM_SMOKE = '1'

    $proc = Start-Process -FilePath $exe -Wait -PassThru
    Write-Host "smoke exit code: $($proc.ExitCode)"

    $logFile = Join-Path $env:APPDATA 'ssh-gui-fm\ssh-gui-fm.log'
    if (Test-Path $logFile) {
        Write-Host '--- last log lines ---'
        Get-Content $logFile -Tail 12
    }
    if ($proc.ExitCode -ne 0) { throw "smoke run failed (exit $($proc.ExitCode))" }
    Write-Host 'SMOKE OK'
}
