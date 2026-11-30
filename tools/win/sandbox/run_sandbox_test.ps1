# Clean-machine installer test: runs the player's install path in a fresh Windows Sandbox (wiped when it closes).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\sandbox\run_sandbox_test.ps1 -Game <game folder>
#
# The sandbox gets, read-only: a copy of this repo's files as a player would download them (tracked + new files,
# nothing from out/ or other ignored folders) and the game folder. It copies the repo to its desktop and runs
# tools\win\bootstrap.ps1 -Game, logging into -Work\results (console.log, done.txt with the exit code).
# Nothing of the game is copied anywhere: the sandbox reads it in place.
param(
    [Parameter(Mandatory = $true)][string]$Game,
    [string]$Work = 'C:\Games\fnc-sandbox',
    [int]$MemoryMB = 10240,
    [int]$TimeoutMin = 240,
    # Tests the later stages without the downloads: this PC's unpacked tools of the same pinned versions go into the
    # sandbox's toolchain folder (marked complete), and this PC's pacman packages into the shared cache.
    [switch]$SeedTools,
    [string]$SeedLlvm = 'C:\Games\nx-ref\_tools\llvm',
    [string]$SeedToolchain = 'C:\Games\FNCReborn\build\toolchain',
    [string]$SeedPacman = 'C:\devkitPro\msys2\var\cache\pacman\pkg',
    # A tools pack zip (tools\win\tools_pack.py) the sandbox installs from, as from the release (FIGHTINGNX_TOOLS_PACK).
    [string]$ToolsPack = ''
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$Game = (Resolve-Path $Game).Path
$repo = Join-Path $Work 'repo'
$results = Join-Path $Work 'results'
# Downloads survive between runs (a slow connection would otherwise refetch ~1.7 GB each time); the sandbox's
# bootstrap still downloads into it with its own code and checks every file's SHA-256.
$cache = Join-Path $Work 'downloads'
New-Item -ItemType Directory -Force $cache | Out-Null

# Closing the Sandbox window leaves the VM running (and its mapped folders locked): stop every sandbox through
# Windows' wsb CLI, then the window processes.
function Stop-AllSandboxes {
    if (Get-Command wsb.exe -ErrorAction SilentlyContinue) {
        $ids = @(wsb.exe list 2>$null | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^[0-9a-fA-F-]{36}$' })
        foreach ($id in $ids) { wsb.exe stop --id $id 2>$null | Out-Null }
    }
    Get-Process WindowsSandbox, WindowsSandboxClient, WindowsSandboxRemoteSession -ErrorAction SilentlyContinue | Stop-Process -Force
}
function Remove-Folder($path) {
    for ($try = 1; $try -le 40 -and (Test-Path $path); $try++) {  # a stopped sandbox's VM takes a while to exit
        Remove-Item $path -Recurse -Force -ErrorAction SilentlyContinue
        if (Test-Path $path) { Start-Sleep -Seconds 3 }
    }
    if (Test-Path $path) { throw "Could not remove $path (a sandbox may still hold it)." }
}
Stop-AllSandboxes

# The repo as a player gets it: the files git knows about plus new ones, never ignored output.
Write-Host "Staging the repo in $repo ..."
Remove-Folder $repo
Remove-Folder $results
New-Item -ItemType Directory -Force $repo, $results | Out-Null
Push-Location $root
try {
    $files = @(git ls-files -c -o --exclude-standard) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) }
} finally { Pop-Location }
foreach ($file in $files) {
    $dest = Join-Path $repo $file
    $dir = Split-Path $dest
    if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
    Copy-Item -LiteralPath (Join-Path $root $file) -Destination $dest
}
Write-Host "  $($files.Count) files"

$seedMaps = ''
if ($SeedTools) {
    $seeds = [ordered]@{ 'llvm-20.1.8' = $SeedLlvm; 'cmake-3.31.6' = "$SeedToolchain\cmake-3.31.6"
                         'ninja-1.13.2' = "$SeedToolchain\ninja-1.13.2"; 'xwin-0.10.0' = "$SeedToolchain\xwin-0.10.0"
                         'winsysroot-14.44.17.14-10.0.26100' = "$SeedToolchain\winsysroot-14.44.17.14-10.0.26100" }
    foreach ($name in $seeds.Keys) {
        if (-not (Test-Path $seeds[$name])) { throw "Seed folder missing: $($seeds[$name])" }
        $seedMaps += "    <MappedFolder><HostFolder>$($seeds[$name])</HostFolder><SandboxFolder>C:\stage\seed\$name</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>`n"
    }
    # The SDK's third-party sources (tools/fetch_thirdparty.py, git-ignored): this checkout's copy, so a run skips
    # that fetch. A run without -SeedTools still tests it.
    $thirdparty = Join-Path $root 'sdk\thirdparty'
    robocopy $thirdparty (Join-Path $repo 'sdk\thirdparty') /E /XD .git /NFL /NDL /NJH /NJS /NP /MT:8 | Out-Null
    if (-not (Test-Path (Join-Path $repo 'sdk\thirdparty\glslang\CMakeLists.txt'))) { throw "Seeding sdk\thirdparty failed." }
    if (Test-Path $SeedPacman) {
        New-Item -ItemType Directory -Force "$cache\pacman" | Out-Null
        Copy-Item "$SeedPacman\*" "$cache\pacman" -Force
    }
}

if ($ToolsPack) {
    $ToolsPack = (Resolve-Path $ToolsPack).Path
    $seedMaps += "    <MappedFolder><HostFolder>$(Split-Path $ToolsPack)</HostFolder><SandboxFolder>C:\stage\pack</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>`n"
    Set-Content -Encoding ascii (Join-Path $results 'pack.txt') (Split-Path $ToolsPack -Leaf)
}

$wsb = Join-Path $Work 'fnc-test.wsb'
@"
<Configuration>
  <MemoryInMB>$MemoryMB</MemoryInMB>
  <Networking>Enable</Networking>
  <vGPU>Disable</vGPU>
  <ClipboardRedirection>Disable</ClipboardRedirection>
  <MappedFolders>
    <MappedFolder><HostFolder>$repo</HostFolder><SandboxFolder>C:\stage\repo</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>
    <MappedFolder><HostFolder>$Game</HostFolder><SandboxFolder>C:\stage\game</SandboxFolder><ReadOnly>true</ReadOnly></MappedFolder>
    <MappedFolder><HostFolder>$cache</HostFolder><SandboxFolder>C:\stage\downloads</SandboxFolder><ReadOnly>false</ReadOnly></MappedFolder>
    <MappedFolder><HostFolder>$results</HostFolder><SandboxFolder>C:\stage\results</SandboxFolder><ReadOnly>false</ReadOnly></MappedFolder>
$seedMaps
  </MappedFolders>
  <LogonCommand><Command>powershell -NoProfile -ExecutionPolicy Bypass -File C:\stage\repo\tools\win\sandbox\inside.ps1</Command></LogonCommand>
</Configuration>
"@ | Set-Content -Encoding UTF8 $wsb

Write-Host "Starting Windows Sandbox (log: $results\console.log) ..."
Start-Process (Join-Path $env:windir 'System32\WindowsSandbox.exe') -ArgumentList "`"$wsb`""
$deadline = (Get-Date).AddMinutes($TimeoutMin)
$done = Join-Path $results 'done.txt'
while (-not (Test-Path $done) -and (Get-Date) -lt $deadline) { Start-Sleep -Seconds 20 }
if (Test-Path $done) {
    $code = (Get-Content $done -Raw).Trim()
    Write-Host "Sandbox run finished with exit code $code."
} else {
    $code = 'timeout'
    Write-Host "Sandbox run timed out after $TimeoutMin min."
}
Write-Host '--- last 40 lines of console.log ---'
Get-Content (Join-Path $results 'console.log') -Tail 40 -ErrorAction SilentlyContinue
# Close the sandbox: everything inside it is discarded.
Stop-AllSandboxes
if ($code -ne '0') { exit 1 }
