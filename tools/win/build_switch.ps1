# Builds the Nintendo Switch NRO: out\nx\sa2.nro (devkitA64 GCC + libnx, static NVK from the Mesa Horizon SDK).
# The generated code must already exist (tools\codegen.ps1 with the PC SDK): a cross build cannot run rexglue.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\win\build_switch.ps1 [-Jobs 8] [-LtoJobs 8] [-Reconfigure]
#       [-Pgo none|generate|use] [-NoNvk] [-ReleaseShaders]
# NVK_SDK (environment) overrides the Mesa SDK folder (it must contain lib\libvulkan.a).
# -Pgo (profile-guided optimisation, 2026-10-08): generate = the instrumented NRO that collects counts on the console
# (app/src/sa2_pgo.cpp); use = the optimised NRO from the counts tools\win\pgo_merge.ps1 merged; none = neither.
# Without -Pgo the build keeps the setting it had.
# 1.0.3 on (Renut's renderer on deko3d): -NoNvk links no Vulkan driver (REXGLUE_SWITCH_NO_NVK) and -ReleaseShaders builds
# no translated game shader in (SA2_RENUT_RELEASE_SHADERS: run tools\renut_release_shaders.py first; the game's shaders
# come from deko3d_glsl.bin beside the NRO, which the web installer makes). The release: -Pgo use -NoNvk -ReleaseShaders.
param(
    [int]$Jobs = 8,
    [int]$LtoJobs = 8,
    [switch]$Reconfigure,
    [ValidateSet('', 'none', 'generate', 'use')][string]$Pgo = '',
    [switch]$NoNvk,
    [switch]$ReleaseShaders,
    [string]$BuildDir
)
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
. (Join-Path $PSScriptRoot 'env.ps1')  # VS CMake and Ninja on PATH (the compilers come from the toolchain file)
$nvk = if ($env:NVK_SDK) { $env:NVK_SDK } else {
    'C:/devkitPro/mesa-switch-main-nfsmw-source/mesa-switch-main/mesa-unified-install/opt/devkitpro/portlibs/switch' }
# devkitPro's installer exports DEVKITPRO as an MSYS path (/opt/devkitpro) that Windows CMake cannot open.
$devkitpro = if ($env:DEVKITPRO -and (Test-Path $env:DEVKITPRO)) { $env:DEVKITPRO } else { 'C:/devkitPro' }
# Forward slashes: libnx's switch.specs reads DEVKITPRO through GCC, which takes a backslash as an escape
# (C:\devkitPro became C:devkitPro/libnx/switch.ld and the link failed, 2026-11-29).
$devkitpro = $devkitpro -replace '\\', '/'
$env:DEVKITPRO = $devkitpro
$build = if ($BuildDir) { $BuildDir } else { Join-Path $root 'out\nx' }
$glslang = Join-Path $root 'out\glslang\StandAlone\glslangValidator.exe'  # host tool: SPIR-V is portable
if ($Reconfigure -or -not (Test-Path (Join-Path $build 'CMakeCache.txt'))) {
    & cmake -S (Join-Path $root 'app') -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release `
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" `
        "-DCMAKE_TOOLCHAIN_FILE=$root\tools\switch\cmake\switch-devkitA64.cmake" `
        "-DREXGLUE_SWITCH_NVK_SDK=$nvk" "-DSA2_GLSLANG_VALIDATOR=$glslang" "-DDEVKITPRO=$devkitpro" `
        "-DCMAKE_MAKE_PROGRAM=$((Get-Command ninja).Source)" `
        "-DSA2_RENUT_RENDERER=ON" `
        "-DREXGLUE_SWITCH_NO_NVK=$(if ($NoNvk) { 'ON' } else { 'OFF' })"  # fnc-nx: already at the first configure (the
        # SDK checks for the driver then; set only by the second call below, a PC without Mesa's SDK failed here)
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
# GCC's lto-wrapper compiles the LTRANS partitions in parallel only through GNU make: without a make on PATH it runs
# all 512 of them one after another (about 17 minutes). env.ps1 keeps MSYS2's usr\bin off PATH (its own cmd, link
# and find), so make.exe and the three DLLs it needs get a folder of their own.
$make = Join-Path $root 'out\tools\make'
if (-not (Test-Path (Join-Path $make 'make.exe'))) {
    New-Item -ItemType Directory -Force $make | Out-Null
    foreach ($f in 'make.exe', 'msys-2.0.dll', 'msys-iconv-2.dll', 'msys-intl-8.dll') {
        Copy-Item -Force (Join-Path $devkitpro "msys2\usr\bin\$f") $make
    }
}
# fnc-nx: a fresh MSYS2 has no make (pacman -S make); without it the copy above failed quietly and the link ran its
# 512 partitions one after another (37 minutes) with only a warning.
if (-not (Test-Path (Join-Path $make 'make.exe'))) {
    Write-Error "make.exe missing in $make (install it: C:\devkitPro\msys2\usr\bin\bash.exe -lc 'pacman -S make')"
    exit 1
}
$env:PATH = "$make;$env:PATH"
$pgoArgs = @()
if ($Pgo) { $pgoArgs = @("-DSA2_PGO=$(if ($Pgo -eq 'none') { '' } else { $Pgo })") }
$pgoArgs += @("-DSA2_RENUT_RENDERER=ON", "-DREXGLUE_SWITCH_NO_NVK=$(if ($NoNvk) { 'ON' } else { 'OFF' })",
              "-DSA2_RENUT_RELEASE_SHADERS=$(if ($ReleaseShaders) { 'ON' } else { 'OFF' })")
& cmake $build "-DSA2_SWITCH_LTO_JOBS=$LtoJobs" @pgoArgs | Out-Null
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& cmake --build $build -j $Jobs
$code = $LASTEXITCODE
# fnc-nx (2026-11-21): keep each build's ELF under the NRO's SHA-256 (out\nx\elf\<first 16 hex>.elf), so a console
# profile (logs/rex/rex_profile.log, offsets into the NRO) can be symbolised later (tools/hot_order.py).
$nro = Join-Path $build "sa2.nro"
$elf = Join-Path $build "sa2"
if (-not $code -and (Test-Path $nro) -and (Test-Path $elf)) {
    $sha = (Get-FileHash -Algorithm SHA256 $nro).Hash.Substring(0, 16).ToLower()
    $dir = Join-Path $build "elf"
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item -Force $elf (Join-Path $dir "$sha.elf")
    Write-Host "ELF kept as $dir\$sha.elf"
}
exit $code
