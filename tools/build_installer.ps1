param(
    [string]$Version = "",
    [string]$DistDir = "",
    [string]$OutDir = ""
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot

if ([string]::IsNullOrWhiteSpace($Version)) {
    $appInfo = Get-Content (Join-Path $repoRoot 'src\core\app_info.hpp') -Raw
    if ($appInfo -match 'kAppVersion\s*=\s*"([^"]+)"') {
        $Version = $Matches[1]
    } else {
        throw "Failed to parse kAppVersion from src\core\app_info.hpp"
    }
}

if ([string]::IsNullOrWhiteSpace($DistDir)) {
    $DistDir = Join-Path $repoRoot 'dist'
}
$DistDir = (Resolve-Path $DistDir).Path

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $repoRoot 'dist-installer'
}
if (-not (Test-Path $OutDir)) {
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
}
$OutDir = (Resolve-Path $OutDir).Path

# 安全校验：禁止将本地数据库/日志/临时文件打包进安装包
$junk = Get-ChildItem -Path $DistDir -Recurse -Include '*.db','*.log','*.cmd','*.pdb' -ErrorAction SilentlyContinue
if ($junk.Count -gt 0) {
    throw ("Refusing to pack junk/user files into installer: " + ($junk.FullName -join ', '))
}

# 查找 ISCC.exe（Inno Setup 6）
$iscc = (Get-Command 'ISCC.exe' -ErrorAction SilentlyContinue).Source
if (-not $iscc) {
    $candidates = @(
        'C:\Program Files (x86)\Inno Setup 6\ISCC.exe',
        'C:\Program Files\Inno Setup 6\ISCC.exe',
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { $iscc = $c; break }
    }
}
if (-not $iscc) {
    throw "ISCC.exe not found. Install via: winget install --id JRSoftware.InnoSetup -e"
}

$innoDir = Split-Path -Parent $iscc
$zhIsl = Join-Path $innoDir 'Languages\ChineseSimplified.isl'
$argsList = @(
    "/DAppVersion=$Version",
    "/DDistDir=$DistDir",
    "/DOutDir=$OutDir"
)
if (Test-Path $zhIsl) {
    $argsList += '/DHasZhCn=1'
}

$iss = Join-Path $PSScriptRoot 'installer\ssh-gui-fm.iss'
Write-Host "[setup] iscc: $iscc"
Write-Host "[setup] version: $Version"
Write-Host "[setup] dist: $DistDir"
Write-Host "[setup] outDir: $OutDir"
Write-Host "[setup] zh_CN wizard: $(Test-Path $zhIsl)"

& $iscc @argsList $iss
if ($LASTEXITCODE -ne 0) {
    throw "ISCC failed (exit $LASTEXITCODE)"
}

$outFile = Join-Path $OutDir ("ssh-gui-fm-v{0}-win64-setup.exe" -f $Version)
$item = Get-Item $outFile
$sha = (Get-FileHash $outFile -Algorithm SHA256).Hash
Write-Host ("[setup] OK: {0} ({1} bytes) SHA256={2}" -f $item.FullName, $item.Length, $sha)
