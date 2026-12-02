# Runs inside Windows Sandbox (see run_sandbox_test.ps1): do what a player does on a fresh PC, log everything.
$ErrorActionPreference = 'Continue'
$results = 'C:\stage\results'
$log = Join-Path $results 'console.log'
$desk = Join-Path $env:USERPROFILE 'Desktop\FightingNX'
$env:FIGHTINGNX_DOWNLOADS = 'C:\stage\downloads'
$env:FIGHTINGNX_NO_UPDATE = '1'  # test the copy under test, not whatever main is now
if (Test-Path (Join-Path $results 'pack.txt')) {  # run_sandbox_test.ps1 -ToolsPack: install from that zip
    $env:FIGHTINGNX_TOOLS_PACK = Join-Path 'C:\stage\pack' (Get-Content (Join-Path $results 'pack.txt')).Trim()
}
"[$(Get-Date -Format s)] sandbox: copying the repo to $desk" | Out-File -Encoding utf8 $log
Copy-Item C:\stage\repo $desk -Recurse -Force
if (Test-Path C:\stage\seed) {
    $tc = Join-Path $env:LOCALAPPDATA 'FightingNX\toolchain'
    foreach ($seed in Get-ChildItem C:\stage\seed -Directory) {
        "[$(Get-Date -Format s)] sandbox: seeding $($seed.Name) from the host" | Out-File -Append -Encoding utf8 $log
        robocopy $seed.FullName (Join-Path $tc $seed.Name) /E /NFL /NDL /NJH /NJS /NP /MT:8 | Out-Null
        Set-Content (Join-Path $tc "$($seed.Name)\.complete") 'seeded by the sandbox test'
    }
}
"[$(Get-Date -Format s)] sandbox: running bootstrap.ps1 -Game C:\stage\game" | Out-File -Append -Encoding utf8 $log
# cmd's redirection catches native tools' output too (a PowerShell transcript would not).
cmd /c "powershell -NoProfile -ExecutionPolicy Bypass -File `"$desk\tools\win\bootstrap.ps1`" -Game C:\stage\game >> `"$log`" 2>&1"
$code = $LASTEXITCODE
"[$(Get-Date -Format s)] sandbox: exit code $code" | Out-File -Append -Encoding utf8 $log
foreach ($extra in @("$desk\out\installer\installer.log")) {
    if (Test-Path $extra) { Copy-Item $extra $results }
}
"$code" | Out-File -Encoding ascii (Join-Path $results 'done.txt')
