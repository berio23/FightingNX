# FightingNX installer bootstrap: finds or installs everything the local build needs, then starts the installer window.
# Run by "Install FightingNX.cmd". Every tool comes from its official source (winget packages, devkitPro's own
# installer and pacman); nothing of the game is downloaded. Safe to run again: whatever is present is kept.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\bootstrap.ps1 [-CheckOnly]
param([switch]$CheckOnly)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$devkit = if ($env:DEVKITPRO -and (Test-Path $env:DEVKITPRO)) { $env:DEVKITPRO } else { 'C:\devkitPro' }
$llvmVersion = '20.1.8'  # the clang this port is verified with
$switchPackages = 'switch-dev deko3d switch-libexpat switch-libzstd switch-zlib make zstd'
$missing = New-Object System.Collections.Generic.List[string]

function Say($text) { Write-Host "  $text" }
function Step($text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }

function Update-PathFromRegistry {
    $machine = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $user = [Environment]::GetEnvironmentVariable('Path', 'User')
    $env:Path = "$machine;$user"
}

function Install-Winget($id, [string[]]$extra = @()) {
    if ($CheckOnly) { $missing.Add($id); return }
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        throw "winget is missing. Install 'App Installer' from the Microsoft Store, then run this again."
    }
    Say "Installing $id (Windows may ask for permission)..."
    & winget install --exact --id $id --silent --accept-package-agreements --accept-source-agreements @extra
    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne -1978335189) {  # -1978335189: already installed
        throw "winget could not install $id (exit code $LASTEXITCODE)."
    }
    Update-PathFromRegistry
}

function Find-Python {
    foreach ($candidate in @(@('py', '-3'), @('python'))) {
        $exe = $candidate[0]
        if (-not (Get-Command $exe -ErrorAction SilentlyContinue)) { continue }
        $out = & $exe @($candidate[1..9] | Where-Object { $_ }) -c "import sys, tkinter; assert sys.version_info >= (3, 10); print(sys.executable)" 2>$null
        if ($LASTEXITCODE -eq 0 -and $out) { return ($out | Select-Object -Last 1).Trim() }
    }
    return $null
}

function Find-VsBuildTools {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($path) { return $path.Trim() }
    return $null
}

# Only a clang for Windows' MSVC target builds the port. MSYS2's clang64 (often on PATH next to devkitPro) targets
# MinGW and does not link with the Visual Studio libraries, so it is skipped.
function Test-MsvcClang($dir) {
    $exe = Join-Path $dir 'bin\clang++.exe'
    if (-not (Test-Path $exe)) { return $false }
    $target = & $exe -dumpmachine 2>$null
    return ($LASTEXITCODE -eq 0 -and "$target" -match 'msvc')
}

function Find-Clang {
    if ($env:SA2_LLVM -and (Test-MsvcClang $env:SA2_LLVM)) { return $env:SA2_LLVM }
    $local = Join-Path $root 'tools\win\env.local.ps1'
    foreach ($dir in @("$env:ProgramFiles\LLVM")) {
        if (Test-MsvcClang $dir) { return $dir }
    }
    foreach ($clang in @(Get-Command clang++.exe -All -ErrorAction SilentlyContinue)) {
        $dir = Split-Path (Split-Path $clang.Source)
        if (Test-MsvcClang $dir) { return $dir }
    }
    if (Test-Path $local) { return 'env.local.ps1' }
    return $null
}

Write-Host "FightingNX setup: checking the tools the build needs." -ForegroundColor White

Step "Python 3.10+ with Tk (the installer window)"
$python = Find-Python
if (-not $python) { Install-Winget 'Python.Python.3.12'; $python = Find-Python }
if ($python) { Say "OK: $python" } elseif (-not $CheckOnly) { throw "Python was installed but is not usable yet. Sign out and in, then run this again." }

Step "Git"
if (Get-Command git -ErrorAction SilentlyContinue) { Say "OK: $((git --version) -join '')" } else { Install-Winget 'Git.Git' }

Step "Visual Studio Build Tools (C++ libraries, Windows SDK, CMake and Ninja)"
$vs = Find-VsBuildTools
if ($vs) { Say "OK: $vs" } else {
    Install-Winget 'Microsoft.VisualStudio.2022.BuildTools' @('--override',
        '--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended')
    $vs = Find-VsBuildTools
}

Step "LLVM clang $llvmVersion"
$llvm = Find-Clang
if ($llvm) { Say "OK: $llvm" } else {
    Install-Winget 'LLVM.LLVM' @('--version', $llvmVersion)
    $llvm = Find-Clang
    if (-not $llvm -and -not $CheckOnly) { throw "LLVM was installed but its clang was not found. Run this again." }
}

Step "devkitPro (the Switch toolchain)"
if (-not (Test-Path (Join-Path $devkit 'msys2\usr\bin\bash.exe'))) {
    if ($CheckOnly) { $missing.Add('devkitPro') } else {
        Say "Downloading devkitPro's official installer..."
        $release = Invoke-RestMethod 'https://api.github.com/repos/devkitPro/installer/releases/latest' -Headers @{ 'User-Agent' = 'FightingNX-setup' }
        $asset = $release.assets | Where-Object { $_.name -like '*.exe' } | Select-Object -First 1
        if (-not $asset) { throw "Could not find devkitPro's installer. Install it from https://devkitpro.org/wiki/Getting_Started" }
        $exe = Join-Path $env:TEMP $asset.name
        Invoke-WebRequest $asset.browser_download_url -OutFile $exe -UseBasicParsing
        Write-Host ""
        Write-Host "  devkitPro's installer opens now. Keep its default folder (C:\devkitPro) and tick" -ForegroundColor Yellow
        Write-Host "  'Switch Development'. Setup continues here when it closes." -ForegroundColor Yellow
        Start-Process $exe -Wait
        if (-not (Test-Path (Join-Path $devkit 'msys2\usr\bin\bash.exe'))) { throw "devkitPro was not installed in $devkit." }
    }
}
if (Test-Path (Join-Path $devkit 'msys2\usr\bin\bash.exe')) {
    $need = @('devkitA64\bin\aarch64-none-elf-g++.exe', 'libnx\include\deko3d.h', 'portlibs\switch\lib\libexpat.a',
              'portlibs\switch\lib\libzstd.a', 'portlibs\switch\lib\libz.a', 'msys2\usr\bin\make.exe', 'msys2\usr\bin\zstd.exe') |
        Where-Object { -not (Test-Path (Join-Path $devkit $_)) }
    if ($need) {
        if ($CheckOnly) { $missing.Add("devkitPro packages ($switchPackages)") } else {
            Say "Installing the Switch packages with devkitPro's pacman..."
            & (Join-Path $devkit 'msys2\usr\bin\bash.exe') -lc "pacman -Sy --noconfirm --needed $switchPackages"
            if ($LASTEXITCODE -ne 0) { throw "pacman could not install the Switch packages." }
        }
    } else { Say "OK: $devkit with the Switch packages" }
}

if ($CheckOnly) {
    Write-Host ""
    if ($missing.Count) { Write-Host "Missing: $($missing -join ', ')" -ForegroundColor Yellow; exit 1 }
    Write-Host "Everything is installed." -ForegroundColor Green
    exit 0
}

Write-Host ""
Write-Host "All tools are ready. Opening the installer..." -ForegroundColor Green
$pythonw = Join-Path (Split-Path $python) 'pythonw.exe'
if (-not (Test-Path $pythonw)) { $pythonw = $python }
$env:DEVKITPRO = $devkit
if ($llvm -and $llvm -ne 'env.local.ps1') { $env:SA2_LLVM = $llvm }  # the installer builds with this clang
Start-Process $pythonw -ArgumentList "`"$(Join-Path $root 'tools\win\installer.py')`"" -WorkingDirectory $root
