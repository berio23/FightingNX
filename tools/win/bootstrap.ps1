# FightingNX installer bootstrap: sets up the exact toolchain the port is built with, then starts the installer window.
# Run by "Install FightingNX.cmd". Safe to run again: whatever is complete is kept, a half-finished step is redone.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\bootstrap.ps1 [-CheckOnly] [-Game <game folder>]
#
#   -CheckOnly   only report what is missing
#   -Game        build right here in the console instead of opening the window (clean-machine tests)
#   -FromSource  developers: build the Windows tools from source (LLVM, Microsoft's C++ headers through xwin, Git)
#                instead of taking them from the FightingNX tools pack
#
# By default the Windows tools come prebuilt in the FightingNX tools pack (tools\win\tools_pack.py, a release of this
# repository; no game code in it): then only Python and devkitPro are set up besides it. FIGHTINGNX_TOOLS_PACK = a
# local pack zip to use instead of the release (tests).
#
# Nothing is installed system-wide and nothing needs administrator rights or winget: every tool is a pinned, checksummed
# download from its official release page, unpacked into %LOCALAPPDATA%\FightingNX\toolchain (portable LLVM, CMake,
# Ninja, Git, Python, and Microsoft's C++ headers/libraries through xwin, the same set this port is developed with).
# devkitPro is set up the way its own installer does it (MSYS2 in C:\devkitPro\msys2, packages through its pacman),
# without the installer's window. Nothing of the game is downloaded.
param([switch]$CheckOnly, [string]$Game = '', [switch]$FromSource)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'  # Windows PowerShell's progress bar makes downloads many times slower
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$tc = Join-Path $env:LOCALAPPDATA 'FightingNX\toolchain'
# FIGHTINGNX_DOWNLOADS: a shared download folder (the clean-machine tests keep one across runs); files are still checked.
$downloads = if ($env:FIGHTINGNX_DOWNLOADS) { $env:FIGHTINGNX_DOWNLOADS } else { Join-Path $tc 'downloads' }
$devkit = if ($env:DEVKITPRO -and (Test-Path $env:DEVKITPRO) -and $env:DEVKITPRO -notmatch '^/') { $env:DEVKITPRO } else { 'C:\devkitPro' }
$missing = New-Object System.Collections.Generic.List[string]

# ---- pinned tools (official release assets; SHA-256 from the releases) -------------------------------------------
$tools = @{
    llvm  = @{ dir = 'llvm-20.1.8'; strip = 1; check = 'bin\clang++.exe'
               url = 'https://github.com/llvm/llvm-project/releases/download/llvmorg-20.1.8/clang%2Bllvm-20.1.8-x86_64-pc-windows-msvc.tar.xz'
               sha = 'f229769f11d6a6edc8ada599c0cda964b7dee6ab1a08c6cf9dd7f513e85b107f'; mb = 900 }
    cmake = @{ dir = 'cmake-3.31.6'; strip = 1; check = 'bin\cmake.exe'
               url = 'https://github.com/Kitware/CMake/releases/download/v3.31.6/cmake-3.31.6-windows-x86_64.zip'
               sha = 'd163cd3ab4959b0a53fa8988f2ddbd2e6c501658201e6a154386bad9dbe4f836'; mb = 45 }
    ninja = @{ dir = 'ninja-1.13.2'; strip = 0; check = 'ninja.exe'
               url = 'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip'
               sha = '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65'; mb = 1 }
    xwin  = @{ dir = 'xwin-0.10.0'; strip = 1; check = 'xwin.exe'
               url = 'https://github.com/Jake-Shadle/xwin/releases/download/0.10.0/xwin-0.10.0-x86_64-pc-windows-msvc.tar.gz'
               sha = '96e83665ef5c1406aabd0be603a8d08e67e604f36fda630b6807ee948a614e26'; mb = 5 }
    git   = @{ dir = 'mingit-2.56.1'; strip = 0; check = 'cmd\git.exe'
               url = 'https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.1/MinGit-2.56.1-64-bit.zip'
               sha = '4a92850b6e917da4fd010669b614b55dccf5b0ec333a534cc4be4700dfefdafd'; mb = 40 }
}
# The FightingNX tools pack (tools\win\tools_pack.py), a release of this repository built by GitHub Actions.
$pack = @{ version = '1'; mb = 135
           url = 'https://github.com/berio23/FightingNX/releases/download/tools-1/FightingNX-tools-1.zip'
           sha = 'b2457192858ba3344e52f88931de3901af6b0c5f384fa6c085178054425c401a' }  # the release tools-1 (GitHub Actions run 46689362498)
$python = @{ dir = 'python-3.12.10'; url = 'https://www.python.org/ftp/python/3.12.10/python-3.12.10-amd64.exe'
             sha = '67b5635e80ea51072b87941312d00ec8927c4db9ba18938f7ad2d27b328b95fb'; mb = 26 }
$msys2 = @{ url = 'https://github.com/msys2/msys2-installer/releases/download/2026-11-20/msys2-base-x86_64-20261120.sfx.exe'
            sha = '4f6dadfdb2c9be5fc1938e30b635cb72bb4344c35e8b6fd225bc3250fcab5897'; mb = 43 }
$xwinCrt = '14.44.17.14'
$xwinSdk = '10.0.26100'
# devkitPro's package signing keys (WinterMute, fincs), as in its devkitpro-keyring package's devkitpro-trusted:
# exported to tools\win\devkitpro-key.asc. Only the first sync needs them; the keyring package then takes over.
$dkpKeys = 'BC26F752D25B92CE272E0F44F7FD5492264BB9D0 032F4C9D0B8FF3BC84019B7862C7609ADA219C60'
$switchPackages = 'switch-dev deko3d switch-libexpat switch-libzstd switch-zlib make zstd'

function Say($text) { Write-Host "  $text" }
function Step($text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }
function Fail($text) { throw $text }

# Downloads $url to the downloads folder once and checks its SHA-256; a bad or partial file is fetched again.
function Get-Pinned($url, $sha, $mb) {
    New-Item -ItemType Directory -Force $downloads | Out-Null
    $file = Join-Path $downloads ([Uri]::UnescapeDataString(($url -split '/')[-1]))
    if ((Test-Path $file) -and (Get-FileHash $file -Algorithm SHA256).Hash -eq $sha.ToUpper()) { return $file }
    for ($try = 1; $try -le 3; $try++) {
        Say "Downloading $(Split-Path $file -Leaf) (about $mb MB)$(if ($try -gt 1) { ", try $try" })..."
        Remove-Item "$file.part" -ErrorAction SilentlyContinue
        # A transfer that stalls (under 10 kB/s for 2 minutes) is aborted and tried again instead of waiting forever.
        & curl.exe -fsSL --retry 5 --retry-delay 3 --connect-timeout 30 --speed-limit 10000 --speed-time 120 -o "$file.part" $url
        if ($LASTEXITCODE -eq 0 -and (Get-FileHash "$file.part" -Algorithm SHA256).Hash -eq $sha.ToUpper()) {
            Move-Item -Force "$file.part" $file
            return $file
        }
    }
    Remove-Item "$file.part" -ErrorAction SilentlyContinue
    Fail "Could not download $url (check the internet connection, then run this again)."
}

# Unpacks a pinned archive into $tc\<dir>; a folder without its .complete marker is unpacked again.
function Install-Portable($name) {
    $t = $tools[$name]
    $dest = Join-Path $tc $t.dir
    if ((Test-Path (Join-Path $dest '.complete')) -and (Test-Path (Join-Path $dest $t.check))) { return $dest }
    if ($CheckOnly) { $missing.Add($t.dir); return $null }
    $archive = Get-Pinned $t.url $t.sha $t.mb
    Say "Unpacking $($t.dir)..."
    if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
    New-Item -ItemType Directory -Force $dest | Out-Null
    $tarArgs = @('-xf', $archive, '-C', $dest)
    if ($t.strip) { $tarArgs += "--strip-components=$($t.strip)" }
    & "$env:windir\System32\tar.exe" @tarArgs
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $dest $t.check))) { Fail "Could not unpack $archive." }
    Set-Content (Join-Path $dest '.complete') $t.url
    return $dest
}

function Test-Python($exe) {
    if (-not $exe -or -not (Test-Path $exe)) { return $false }
    & $exe -c "import sys, tkinter; assert sys.version_info >= (3, 10)" 2>$null
    return $LASTEXITCODE -eq 0
}

function Invoke-Msys($command) {
    & (Join-Path $devkit 'msys2\usr\bin\bash.exe') -lc $command | Out-Host
    return $LASTEXITCODE
}

# ---- self-update ---------------------------------------------------------------------------------------------------
# Before anything else, setup makes sure it is the latest version of this repository (an old copy can fail on problems
# that are long fixed), then starts again from the new copy:
#   - a ZIP from GitHub knows its commit from tools\win\version.txt (GitHub fills it in: export-subst, .gitattributes).
#     If main has moved on, the ZIP of the new commit is unpacked over this folder and the files main removed since are
#     removed here too. Nothing else in the folder is touched (the build output, the game files).
#   - a git checkout on main without local changes is fast-forwarded with git pull; any other checkout is left alone.
# No connection or no GitHub: setup goes on with this copy. FIGHTINGNX_NO_UPDATE=1 turns this off (tests, developers).
$repo = 'berio23/FightingNX'

function Restart-Setup {
    $again = @()
    if ($CheckOnly) { $again += '-CheckOnly' }
    if ($FromSource) { $again += '-FromSource' }
    if ($Game) { $again += '-Game', $Game }
    $env:FIGHTINGNX_UPDATED = '1'  # the new copy does not check again
    Write-Host ""
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'tools\win\bootstrap.ps1') @again
    exit $LASTEXITCODE
}

function Update-Setup {
    # Windows PowerShell turns a native tool's stderr into a stopping error under 'Stop'; failures here are checked.
    $ErrorActionPreference = 'Continue'
    if (Test-Path (Join-Path $root '.git')) {
        if (-not (Get-Command git.exe -ErrorAction SilentlyContinue)) { return }
        $branch = & git -C $root rev-parse --abbrev-ref HEAD 2>$null
        if ($branch -ne 'main' -or (& git -C $root status --porcelain --untracked-files=no 2>$null)) { return }
        $before = & git -C $root rev-parse HEAD 2>$null
        & git -C $root pull --ff-only --quiet origin main 2>&1 | Out-Host
        if ($LASTEXITCODE -ne 0) { Say "Could not update this git checkout; going on with it as it is."; return }
        if ((& git -C $root rev-parse HEAD 2>$null) -ne $before) { Say "Updated to the latest version; starting again."; Restart-Setup }
        Say "This is the latest version."
        return
    }
    $versionFile = Join-Path $root 'tools\win\version.txt'
    $here = if (Test-Path $versionFile) { (Get-Content $versionFile -Raw).Trim() } else { '' }
    if ($here -notmatch '^[0-9a-f]{40}$') { return }  # not a GitHub download (a copied checkout): nothing to compare
    $api = "https://api.github.com/repos/$repo"
    $latest = & curl.exe -fsSL --connect-timeout 15 --max-time 30 -H 'Accept: application/vnd.github.sha' "$api/commits/main" 2>$null
    if ($LASTEXITCODE -ne 0 -or "$latest" -notmatch '^[0-9a-f]{40}$') {
        Say "Could not check for a newer version (no connection?); going on with this one."
        return
    }
    $latest = "$latest".Trim()
    if ($latest -eq $here) { Say "This is the latest version."; return }
    if ($CheckOnly) { Say "A newer version is out: run setup without -CheckOnly to update."; return }
    Say "A newer version is out ($($latest.Substring(0, 7)); this copy is $($here.Substring(0, 7))). Updating..."

    # The files main removed or renamed since this copy, so the update does not leave stale ones behind.
    # (If GitHub cannot say, e.g. this copy's commit is no longer on GitHub, the update still goes on without that.)
    $gone = @()
    $complete = $false
    $json = & curl.exe -fsSL --connect-timeout 15 --max-time 120 "$api/compare/$here...$latest" 2>$null
    if ($LASTEXITCODE -eq 0) {
        try {
            Add-Type -AssemblyName System.Web.Extensions
            $reader = New-Object System.Web.Script.Serialization.JavaScriptSerializer
            $reader.MaxJsonLength = [int]::MaxValue  # ConvertFrom-Json in Windows PowerShell stops at 2 MB
            $compare = $reader.DeserializeObject(($json -join "`n"))
            $files = if ($compare.ContainsKey('files')) { @($compare['files']) } else { @() }
            $gone = @(foreach ($f in $files) {
                if ($f['status'] -eq 'removed') { $f['filename'] }
                if ($f.ContainsKey('previous_filename')) { $f['previous_filename'] }
            })
            $complete = $files.Count -lt 300  # GitHub lists at most 300 changed files
        } catch { $gone = @() }
    }

    New-Item -ItemType Directory -Force $downloads | Out-Null
    $zip = Join-Path $downloads "FightingNX-$latest.zip"
    Say "Downloading it..."
    & curl.exe -fsSL --retry 5 --retry-delay 3 --connect-timeout 30 --speed-limit 10000 --speed-time 120 -o $zip `
        "https://github.com/$repo/archive/$latest.zip"
    if ($LASTEXITCODE -ne 0) {
        Remove-Item $zip -ErrorAction SilentlyContinue
        Say "Could not download the new version; going on with this one."
        return
    }
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    try { $archive = [System.IO.Compression.ZipFile]::OpenRead($zip) }
    catch { Remove-Item $zip -ErrorAction SilentlyContinue; Say "The download is damaged; going on with this version."; return }
    # Straight into this folder, without the archive's top folder (FightingNX-<commit>): no temporary copy whose
    # longer paths could pass Windows' 260-character limit.
    try {
        $prefix = ($archive.Entries[0].FullName -split '/')[0] + '/'
        if (-not ($archive.Entries | Where-Object { $_.FullName -eq "${prefix}tools/win/bootstrap.ps1" })) {
            Say "The download is not a FightingNX copy; going on with this version."
            return
        }
        Say "Unpacking it over $root ..."
        foreach ($entry in $archive.Entries) {
            if (-not $entry.FullName.StartsWith($prefix) -or $entry.FullName.EndsWith('/')) { continue }
            $rel = $entry.FullName.Substring($prefix.Length)
            if ($rel -match '(^|/)\.\.(/|$)') { continue }
            $dest = Join-Path $root ($rel -replace '/', '\')
            New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
            # Only files whose bytes changed are written, and they get the current time. The ZIP gives every file the
            # commit's time: written over unchanged files, that made each update look like a change to every source,
            # so the Switch app was compiled from the start again (hours). Unchanged files keep their time, and Ninja
            # compiles only what this update changed (issue #10).
            $stream = $entry.Open()
            try { $bytes = New-Object byte[] $entry.Length; $read = 0
                  while ($read -lt $bytes.Length) { $n = $stream.Read($bytes, $read, $bytes.Length - $read); if ($n -le 0) { break }; $read += $n } }
            finally { $stream.Dispose() }
            if ($read -ne $bytes.Length) { throw "$rel is shorter than the archive says" }
            if ((Test-Path -LiteralPath $dest -PathType Leaf) -and (Get-Item -LiteralPath $dest).Length -eq $bytes.Length) {
                $sha = [System.Security.Cryptography.SHA256]::Create()
                $same = [Convert]::ToBase64String($sha.ComputeHash($bytes)) -eq
                        [Convert]::ToBase64String($sha.ComputeHash([System.IO.File]::ReadAllBytes($dest)))
                $sha.Dispose()
                if ($same) { continue }
            }
            [System.IO.File]::WriteAllBytes($dest, $bytes)
            (Get-Item -LiteralPath $dest).LastWriteTime = Get-Date
        }
    } catch {
        Fail "The update stopped halfway ($($_.Exception.Message)). Download the repository again (Code, Download ZIP) and run the new copy."
    } finally { $archive.Dispose() }
    foreach ($rel in $gone) {
        if ($rel -match '(^|/)\.\.(/|$)') { continue }
        $old = Join-Path $root ($rel -replace '/', '\')
        if (Test-Path $old -PathType Leaf) { Remove-Item $old -Force -ErrorAction SilentlyContinue }
    }
    if (-not $complete) { Say "(Many files changed: some that main removed may still be here; they do no harm to setup.)" }
    Remove-Item $zip -ErrorAction SilentlyContinue
    Say "Updated to the latest version; starting again."
    Restart-Setup
}

Write-Host "FightingNX setup: checking the tools the build needs." -ForegroundColor White
if (-not $env:FIGHTINGNX_NO_UPDATE -and -not $env:FIGHTINGNX_UPDATED) { Update-Setup }
if ($FromSource) { Write-Host "  (-FromSource: the Windows tools are built from source)" }
Write-Host "  Tools folder: $tc"
New-Item -ItemType Directory -Force $tc | Out-Null

$dirs = @{}
$packDir = $null
# Until the tools pack's release is published (its SHA-256 pinned above), setup builds the tools from source.
if (-not $FromSource -and -not $pack.sha -and -not $env:FIGHTINGNX_TOOLS_PACK -and
    -not (Test-Path (Join-Path $tc "FightingNX-tools-$($pack.version)\.complete"))) {
    Write-Host "  The tools pack is not published yet: the Windows tools are set up and built from source instead."
    $FromSource = $true
}
if ($FromSource) {
    Step "Build tools (LLVM 20.1.8, CMake, Ninja, Git, xwin)"
    foreach ($name in 'llvm', 'cmake', 'ninja', 'git', 'xwin') {
        $dirs[$name] = Install-Portable $name
        if ($dirs[$name]) { Say "OK: $($dirs[$name])" }
    }
} else {
    Step "FightingNX tools pack $($pack.version) (the prebuilt Windows tools; nothing of the game)"
    $packDir = Join-Path $tc "FightingNX-tools-$($pack.version)"
    if ((Test-Path (Join-Path $packDir '.complete')) -and (Test-Path (Join-Path $packDir 'manifest.json'))) { Say "OK: $packDir" }
    elseif ($CheckOnly) { $missing.Add('tools pack') }
    else {
        if ($env:FIGHTINGNX_TOOLS_PACK) {
            $zip = $env:FIGHTINGNX_TOOLS_PACK
            Say "Using the local pack $zip (SHA-256 $((Get-FileHash $zip -Algorithm SHA256).Hash))"
        } elseif (-not $pack.sha) {
            Fail "This copy has no tools pack release pinned yet: run the setup with -FromSource, or set FIGHTINGNX_TOOLS_PACK."
        } else {
            $zip = Get-Pinned $pack.url $pack.sha $pack.mb
        }
        Say "Unpacking the tools pack..."
        $unpack = Join-Path $tc 'tools-pack.tmp'
        if (Test-Path $unpack) { Remove-Item $unpack -Recurse -Force }
        New-Item -ItemType Directory -Force $unpack | Out-Null
        # .NET's zip reader, not Windows' tar.exe (tar stops at a file name it cannot read, and is slow on 27,000 files).
        try {
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            [System.IO.Compression.ZipFile]::ExtractToDirectory($zip, $unpack)
        } catch { Fail "Could not unpack the tools pack $zip ($($_.Exception.Message))." }
        $inner = Join-Path $unpack "FightingNX-tools-$($pack.version)"
        if (-not (Test-Path (Join-Path $inner 'manifest.json'))) { Fail "The tools pack $zip has no manifest.json." }
        if (Test-Path $packDir) { Remove-Item $packDir -Recurse -Force }
        Move-Item $inner $packDir
        Remove-Item $unpack -Recurse -Force
        Set-Content (Join-Path $packDir '.complete') $pack.version
        Say "OK: $packDir"
    }
}

Step "Python 3.12 with Tk (the installer window)"
$pyDir = Join-Path $tc $python.dir
$pythonExe = Join-Path $pyDir 'python.exe'
if (Test-Python $pythonExe) { Say "OK: $pythonExe" }
elseif ($CheckOnly) { $missing.Add('python') }
else {
    $setup = Get-Pinned $python.url $python.sha $python.mb
    Say "Installing Python for this user only into $pyDir..."
    $p = Start-Process $setup -Wait -PassThru -ArgumentList @('/quiet', 'InstallAllUsers=0', "TargetDir=`"$pyDir`"",
        'Include_tcltk=1', 'Include_launcher=0', 'InstallLauncherAllUsers=0', 'Include_test=0', 'Include_doc=0',
        'Shortcuts=0', 'AssociateFiles=0', 'PrependPath=0', 'CompileAll=0')
    if (-not (Test-Python $pythonExe)) { Fail "Python did not install (setup exit code $($p.ExitCode))." }
    Say "OK: $pythonExe"
}

if ($FromSource) {
Step "Microsoft Visual C++ Redistributable 2015-2022 (x64, 14.44 or newer)"
# xwin.exe and the tools the build makes (rexglue.exe, XenosRecomp.exe) need MSVCP140.dll/VCRUNTIME140.dll; a clean
# Windows has none (those programs exited at once, with no message). Most PCs have it from games already.
function Get-VcRuntimeMinor {
    $key = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\VisualStudio.0\VC\Runtimes\X64' -ErrorAction SilentlyContinue
    if ($key -and $key.Installed -eq 1 -and $key.Major -eq 14) { return [int]$key.Minor }
    return -1
}
if ((Get-VcRuntimeMinor) -ge 44) { Say "OK: version 14.$(Get-VcRuntimeMinor)" }
elseif ($CheckOnly) { $missing.Add('Visual C++ Redistributable') }
else {
    New-Item -ItemType Directory -Force $downloads | Out-Null
    $redist = Join-Path $downloads 'vc_redist.x64.exe'
    $signed = { param($f) $sig = Get-AuthenticodeSignature $f; $sig.Status -eq 'Valid' -and $sig.SignerCertificate.Subject -match 'O=Microsoft Corporation' }
    if (-not ((Test-Path $redist) -and (& $signed $redist))) {
        Say "Downloading it from Microsoft (about 25 MB)..."
        & curl.exe -fsSL --retry 5 --connect-timeout 30 -o $redist 'https://aka.ms/vs/17/release/vc_redist.x64.exe'
        if ($LASTEXITCODE -ne 0 -or -not (& $signed $redist)) { Fail "Could not download a Microsoft-signed Visual C++ Redistributable." }
    }
    Say "Installing it (Windows asks for permission once)..."
    $p = Start-Process $redist -Verb RunAs -Wait -PassThru -ArgumentList '/install', '/quiet', '/norestart'
    if (@(0, 1638, 3010) -notcontains $p.ExitCode -or (Get-VcRuntimeMinor) -lt 44) {
        Fail "The Visual C++ Redistributable did not install (exit code $($p.ExitCode))."
    }
    Say "OK: version 14.$(Get-VcRuntimeMinor)"
}

Step "Microsoft C++ headers and libraries (MSVC $xwinCrt, Windows SDK $xwinSdk)"
$sysroot = Join-Path $tc "winsysroot-$xwinCrt-$xwinSdk"
if (Test-Path (Join-Path $sysroot '.complete')) { Say "OK: $sysroot" }
elseif ($CheckOnly) { $missing.Add('winsysroot') }
else {
    Say "They come under Microsoft's Visual Studio license: https://visualstudio.microsoft.com/license-terms/"
    Say "Downloading them from Microsoft through xwin (about 600 MB)..."
    if (Test-Path $sysroot) { Remove-Item $sysroot -Recurse -Force }
    $cache = if ($env:FIGHTINGNX_DOWNLOADS) { Join-Path $env:FIGHTINGNX_DOWNLOADS 'xwin-cache' } else { Join-Path $tc 'xwin-cache' }
    & (Join-Path $dirs.xwin 'xwin.exe') --accept-license --log-level info --http-retry 3 --cache-dir $cache `
        --crt-version $xwinCrt --sdk-version $xwinSdk splat --use-winsysroot-style --preserve-ms-arch-notation `
        --disable-symlinks --output $sysroot
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $sysroot 'VC\Tools\MSVC'))) {
        Fail "xwin could not download the Microsoft C++ headers and libraries (exit code $LASTEXITCODE)."
    }
    if (-not $env:FIGHTINGNX_DOWNLOADS) { Remove-Item $cache -Recurse -Force -ErrorAction SilentlyContinue }
    Set-Content (Join-Path $sysroot '.complete') "$xwinCrt $xwinSdk"
    Say "OK: $sysroot"
}
}  # -FromSource

Step "devkitPro (the Switch toolchain) in $devkit"
$bash = Join-Path $devkit 'msys2\usr\bin\bash.exe'
$msysDone = Join-Path $devkit 'msys2\.fightingnx-complete'
$haveClassic = (Test-Path $bash) -and (Test-Path (Join-Path $devkit 'installed.ini'))  # devkitPro's own installer
if (-not ($haveClassic -or (Test-Path $msysDone))) {
    if ($CheckOnly) { $missing.Add('devkitPro') } else {
        $sfx = Get-Pinned $msys2.url $msys2.sha $msys2.mb
        Say "Unpacking MSYS2 (devkitPro's base system)..."
        New-Item -ItemType Directory -Force $devkit | Out-Null
        foreach ($old in 'msys2', 'msys64') { if (Test-Path (Join-Path $devkit $old)) { Remove-Item (Join-Path $devkit $old) -Recurse -Force } }
        $p = Start-Process $sfx -Wait -PassThru -WindowStyle Hidden -ArgumentList @('-y', "-o$devkit")
        if (-not (Test-Path (Join-Path $devkit 'msys64\usr\bin\bash.exe'))) { Fail "Could not unpack MSYS2 (exit code $($p.ExitCode))." }
        Rename-Item (Join-Path $devkit 'msys64') 'msys2'
        # As devkitPro's installer does: its folder appears as /opt/devkitpro, so the packages land in C:\devkitPro.
        if ($env:FIGHTINGNX_DOWNLOADS) {  # tests: pacman keeps its packages in the shared download folder too
            $pkgCache = Join-Path $env:FIGHTINGNX_DOWNLOADS 'pacman'
            New-Item -ItemType Directory -Force $pkgCache | Out-Null
            $unix = '/' + $pkgCache.Substring(0, 1).ToLower() + ($pkgCache.Substring(2) -replace '\\', '/') + '/'
            $conf = Join-Path $devkit 'msys2\etc\pacman.conf'
            $text = (Get-Content $conf -Raw) -replace '(?m)^\[options\]\r?$', "[options]`nCacheDir = $unix"
            [IO.File]::WriteAllText($conf, $text)
        }
        $fstab = Join-Path $devkit 'msys2\etc\fstab'
        Add-Content -Encoding ascii $fstab "$($devkit -replace '\\', '/') /opt/devkitpro ntfs binary,noacl,posix=0,user 0 0"
        Say "Starting MSYS2 for the first time (sets up its package keys)..."
        Invoke-Msys 'exit' | Out-Null
        $key = (Join-Path $root 'tools\win\devkitpro-key.asc') -replace '\\', '/'
        if ((Invoke-Msys "pacman-key --add '$key' && pacman-key --lsign-key $dkpKeys") -ne 0) { Fail "Could not add devkitPro's package keys." }
        $conf = Join-Path $devkit 'msys2\etc\pacman.conf'
        Add-Content -Encoding ascii $conf "`n[dkp-libs]`nServer = https://pkg.devkitpro.org/packages`n`n[dkp-windows]`nServer = https://pkg.devkitpro.org/packages/windows/`$arch/`n"
        Say "Updating MSYS2 (twice: the first pass may update pacman itself)..."
        Invoke-Msys 'pacman -Syuu --noconfirm' | Out-Null
        if ((Invoke-Msys 'pacman -Syuu --noconfirm') -ne 0) { Fail "MSYS2 could not update its packages." }
        # devkitPro's own keyring package, as its installer has it: future key changes arrive as package updates.
        if ((Invoke-Msys 'pacman -S --noconfirm --needed devkitpro-keyring && pacman-key --populate devkitpro') -ne 0) {
            Fail "Could not install devkitPro's keyring package."
        }
        Set-Content $msysDone 'msys2 + devkitPro repositories'
    }
}
if (Test-Path $bash) {
    $need = @('devkitA64\bin\aarch64-none-elf-g++.exe', 'libnx\include\deko3d.h', 'portlibs\switch\lib\libexpat.a',
              'portlibs\switch\lib\libzstd.a', 'portlibs\switch\lib\libz.a', 'msys2\usr\bin\make.exe', 'msys2\usr\bin\zstd.exe') |
        Where-Object { -not (Test-Path (Join-Path $devkit $_)) }
    if ($need) {
        if ($CheckOnly) { $missing.Add("devkitPro packages ($switchPackages)") } else {
            Say "Installing the Switch packages with devkitPro's pacman..."
            if ((Invoke-Msys "pacman -Sy --noconfirm --needed $switchPackages") -ne 0) { Fail "pacman could not install the Switch packages." }
        }
    } else { Say "OK: $devkit with the Switch packages" }
}

if ($CheckOnly) {
    Write-Host ""
    if ($missing.Count) { Write-Host "Missing: $($missing -join ', ')" -ForegroundColor Yellow; exit 1 }
    Write-Host "Everything is installed." -ForegroundColor Green
    exit 0
}

# The build reads these (tools\win\env.ps1, tools\win\installer_build.py); a developer's env.local.ps1 only fills what
# is still unset.
if ($FromSource) {
    $env:SA2_LLVM = $dirs.llvm
    $env:SA2_WINSYSROOT = $sysroot
    $env:SA2_CMAKE_BIN = Join-Path $dirs.cmake 'bin'
    $env:SA2_NINJA_BIN = $dirs.ninja
    $env:PATH = "$(Join-Path $dirs.git 'cmd');$env:PATH"
} else {
    $env:FIGHTINGNX_TOOLS = $packDir
}
$env:DEVKITPRO = $devkit

if ($Game) {
    Write-Host ""
    Write-Host "All tools are ready. Building from $Game ..." -ForegroundColor Green
    & $pythonExe -u (Join-Path $root 'tools\win\installer_build.py') build --game $Game --devkitpro $devkit
    exit $LASTEXITCODE
}

Write-Host ""
Write-Host "All tools are ready. Opening the installer..." -ForegroundColor Green
Start-Process (Join-Path $pyDir 'pythonw.exe') -ArgumentList "`"$(Join-Path $root 'tools\win\installer.py')`"" -WorkingDirectory $root
