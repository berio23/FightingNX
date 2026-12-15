"""Local FightingNX build steps used by the Windows installer."""

import argparse
import filecmp
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "out" / "installer"
PC = OUT / "capture"
SHADERS = OUT / "shaders"
SD_ROOT = OUT / "sdcard"
def _total_ram_gb():
    """The PC's physical memory in GB (Windows GlobalMemoryStatusEx; 16 if it cannot be read)."""
    try:
        import ctypes

        class MemoryStatus(ctypes.Structure):
            _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]
        status = MemoryStatus()
        status.dwLength = ctypes.sizeof(MemoryStatus)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            return status.ullTotalPhys / 2**30
    except (AttributeError, OSError):
        pass
    return 16.0


# The recompiled game's files are huge: a compile job can take ~3 GB and an LTO partition ~4 GB, so the parallelism
# follows the PC's memory as well as its cores (8 + 8 jobs ran a 16 GB PC out of memory, 2026-11-29).
_RAM_GB = _total_ram_gb()
JOBS = str(max(1, min(8, os.cpu_count() or 4, int(_RAM_GB // 3))))
LTO_JOBS = str(max(1, min(8, os.cpu_count() or 4, int(_RAM_GB // 4))))
DXC = "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.8.2407/dxc_2024_07_31.zip"
DXC_SHA256 = "e2627f004f0f9424d8c71ea1314d04f38c5a5096884ae9217f1f18bd320267b5"
SPIRV_CROSS = "57e4efcc84112abcd426dc5ec248b5339bee04f2"
# The tools pack (tools/win/tools_pack.py; tools/win/bootstrap.ps1 downloads and unpacks it): the prebuilt Windows
# tools. With it, no LLVM, Microsoft C++ headers, Git or tool build is needed: only Python and devkitPro.
TOOLS = Path(os.environ["FIGHTINGNX_TOOLS"]) if os.environ.get("FIGHTINGNX_TOOLS") else None


def validate_game(game):
    if not (game / "data").is_dir() or not (game / "databigs").is_dir():
        raise ValueError("Select the extracted game folder containing default.xex, data, and databigs.")
    try:
        with (game / "default.xex").open("rb") as xex:
            magic, _, _, _, _, count = struct.unpack(">4s5I", xex.read(24))
            if magic != b"XEX2" or count > 1024:
                raise ValueError("The selected default.xex does not have a valid XEX2 header.")
            for _ in range(count):
                kind, offset = struct.unpack(">II", xex.read(8))
                if kind == 0x00040006:
                    xex.seek(offset)
                    media, version, _, title = struct.unpack(">4I", xex.read(16))
                    if (media, version, title) == (0x2DC50868, 3, 0x45410915):
                        return
                    break
    except FileNotFoundError as error:
        raise ValueError("The selected folder is missing default.xex.") from error
    except struct.error as error:
        raise ValueError("The selected default.xex has an incomplete header.") from error
    raise ValueError("This build supports Fight Night Champion media 2DC50868, version 0.0.0.3.")


def installed_folder(path):
    """Resolve the SD root, switch folder, or installed FightingNX folder."""
    for candidate in (path, path / "fnc-nx", path / "switch/fnc-nx"):
        if (candidate / "fnc-nx.nro").is_file():
            validate_game(candidate / "game_root")
            return candidate.resolve()
    raise ValueError("Select the SD card or the switch/fnc-nx folder containing fnc-nx.nro.")


def run(*args, env=None, cwd=ROOT):
    executable = shutil.which(str(args[0]), path=env.get("PATH") if env else None)
    if executable is None:
        raise FileNotFoundError(f"Could not find {args[0]}.")
    subprocess.run([executable, *map(str, args[1:])], cwd=cwd, env=env, check=True)


def stage(message):
    print(f"::stage::{message}", flush=True)


def _is_msvc_clang(llvm):
    """Whether llvm/bin holds a clang for Windows' MSVC target. MSYS2's clang64 targets MinGW and does not link
    with the Visual Studio libraries (lld: unable to find library -lkernel32 ...)."""
    clang = llvm / "bin/clang++.exe"
    if not clang.is_file():
        return False
    try:
        target = subprocess.run([str(clang), "-dumpmachine"], capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.SubprocessError):
        return False
    return "msvc" in target


def _find_msvc_clang(path):
    candidates = [Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "LLVM"]
    candidates += [Path(folder).parent for folder in path.split(os.pathsep) if folder]
    for llvm in candidates:
        if _is_msvc_clang(llvm):
            return llvm
    return None


def build_environment(devkit):
    required = ("devkitA64/bin/aarch64-none-elf-g++.exe", "libnx/switch.specs",
                "libnx/include/deko3d.h", "libnx/lib/libdeko3d.a",
                "portlibs/switch/lib/libexpat.a", "portlibs/switch/lib/libzstd.a",
                "portlibs/switch/lib/libz.a",
                "msys2/usr/bin/make.exe", "msys2/usr/bin/zstd.exe")
    missing = [file for file in required if not (devkit / file).is_file()]
    if missing:
        raise ValueError("Install the devkitPro packages in the README. Missing " + ", ".join(missing))

    env = os.environ.copy()
    env.update(DEVKITPRO=devkit.as_posix(), FNC_INSTALL_ROOT=str(ROOT), PYTHONUNBUFFERED="1")
    env["PATH"] = os.pathsep.join((str(Path(sys.executable).parent), env["PATH"]))
    if TOOLS:
        return pack_environment(env, devkit)
    if not (env.get("SA2_LLVM") and _is_msvc_clang(Path(env["SA2_LLVM"]))):
        env.pop("SA2_LLVM", None)
        llvm = _find_msvc_clang(env["PATH"])
        if llvm:
            env["SA2_LLVM"] = str(llvm)
    if not env.get("SA2_LLVM") and not (ROOT / "tools/win/env.local.ps1").exists():
        vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
        vswhere /= "Microsoft Visual Studio/Installer/vswhere.exe"
        if vswhere.is_file():
            vs = subprocess.check_output(
                [str(vswhere), "-latest", "-products", "*", "-requires",
                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                cwd=ROOT, text=True,
            ).strip()
            if vs:
                env.setdefault("SA2_VSDIR", vs)
                env["SA2_LLVM"] = str(Path(vs) / "VC/Tools/Llvm/x64")
    code = (
        "$ErrorActionPreference = 'Stop'; "
        ". (Join-Path $env:FNC_INSTALL_ROOT 'tools/win/env.ps1'); "
        "[Console]::OutputEncoding = [Text.Encoding]::UTF8; "
        "$values = @{}; Get-ChildItem Env: | ForEach-Object { $values[$_.Name] = $_.Value }; "
        "$values | ConvertTo-Json -Compress"
    )
    result = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", code],
                            cwd=ROOT, env=env, capture_output=True, encoding="utf-8", errors="replace")
    if result.returncode:
        raise ValueError("Set up Visual Studio Build Tools and LLVM first. " + result.stderr.strip())
    lines = result.stdout.splitlines()
    if not lines:
        raise ValueError("The Windows build environment did not initialize.")
    env = {key.upper(): value for key, value in json.loads(lines[-1]).items()}
    env["DEVKITPRO"] = devkit.as_posix()  # forward slashes: GCC's specs read a backslash as an escape
    env["FNC_ZSTD"] = str(devkit / "msys2/usr/bin/zstd.exe")
    for executable in ("git", "cmake", "ninja", "clang", "clang++"):
        if not shutil.which(executable, path=env["PATH"]):
            raise ValueError(f"{executable} is missing from the Windows build environment. See the README.")
    if not _is_msvc_clang(Path(shutil.which("clang++", path=env["PATH"])).parent.parent):
        raise ValueError("The clang on PATH is not LLVM's clang for Windows. Run Install FightingNX.cmd again.")
    return env


def pack_environment(env, devkit):
    """The build environment from the tools pack: its CMake, Ninja and tools first on PATH, xxhash from its wheel."""
    if not (TOOLS / "manifest.json").is_file():
        raise ValueError(f"The tools pack in {TOOLS} is incomplete (no manifest.json). Run the setup again.")
    env["PATH"] = os.pathsep.join((str(TOOLS / "cmake/bin"), str(TOOLS / "ninja"), str(TOOLS / "bin"), env["PATH"]))
    env["DEVKITPRO"] = devkit.as_posix()  # forward slashes: GCC's specs read a backslash as an escape
    env["FNC_ZSTD"] = str(devkit / "msys2/usr/bin/zstd.exe")
    for executable in ("cmake", "ninja"):
        if not shutil.which(executable, path=env["PATH"]):
            raise ValueError(f"{executable} is missing from the tools pack in {TOOLS}. Run the setup again.")
    try:
        import xxhash  # noqa: F401
    except ImportError:
        subprocess.run([sys.executable, "-m", "pip", "install", "--no-index", "--find-links", str(TOOLS / "wheels"),
                        "xxhash"], check=True)
    return env


def link_game(game, env, *, updating=False):
    assets = ROOT / "assets"
    assets.mkdir(exist_ok=True)
    linked = assets / "game_root"
    if os.path.lexists(linked):
        if linked.exists() and linked.samefile(game):
            return linked
        if linked.exists() and not updating:
            raise ValueError("This checkout already uses another game folder. Use a fresh checkout or fix assets/game_root.")
        xex = linked / "default.xex"
        if xex.is_file() and filecmp.cmp(xex, game / "default.xex", shallow=False):
            return linked
        if linked.lstat().st_reparse_tag != stat.IO_REPARSE_TAG_MOUNT_POINT:
            raise ValueError("assets/game_root is not an installer junction. Use a fresh checkout for this update.")
        stamp = OUT / "codegen.ok"
        if stamp.is_file() and stamp.stat().st_size == 0:
            stamp.unlink()  # Older stamps only tracked when the original input was last modified.
        linked.rmdir()  # Removes the junction itself, even if its old target is gone.
    env.update(FNC_INSTALL_GAME=str(game), FNC_INSTALL_LINK=str(linked))
    run("powershell.exe", "-NoProfile", "-Command",
        "$ErrorActionPreference = 'Stop'; New-Item -ItemType Junction "
        "-Path $env:FNC_INSTALL_LINK -Target $env:FNC_INSTALL_GAME | Out-Null", env=env)
    return linked


def install_dxc():
    folder = ROOT / "app/thirdparty/reblue-XenosRecomp/thirdparty/dxc-bin"
    files = ("bin/x64/dxc.exe", "bin/x64/dxcompiler.dll", "bin/x64/dxil.dll", "lib/x64/dxcompiler.lib")
    if all((folder / name).is_file() for name in files):
        return
    # With the tools pack: its dxc-bin, copied to where the Switch build's gpu.cmake runs dxc.exe for the host shaders.
    packed = TOOLS / "dxc-bin" if TOOLS else None
    if packed and all((packed / name).is_file() for name in files):
        shutil.copytree(packed, folder, dirs_exist_ok=True)
        return
    # FIGHTINGNX_DOWNLOADS (tools/win/bootstrap.ps1): a download folder kept across clean-machine tests.
    cached = Path(os.environ["FIGHTINGNX_DOWNLOADS"]) / DXC.rsplit("/", 1)[-1] if os.environ.get("FIGHTINGNX_DOWNLOADS") else None
    with tempfile.TemporaryFile() as archive:
        if cached and cached.is_file():
            with cached.open("rb") as source:
                shutil.copyfileobj(source, archive)
        else:
            print("Downloading Microsoft's DirectX Shader Compiler", flush=True)
            # Windows' curl.exe, not urllib: Python's SSL only sees the root certificates Windows already has, and a
            # fresh Windows adds them on first use by its own TLS stack (CERTIFICATE_VERIFY_FAILED on a clean PC).
            with tempfile.TemporaryDirectory() as download:
                part = Path(download) / "dxc.zip"
                subprocess.run([str(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/curl.exe"),
                                "-fsSL", "--retry", "5", "--connect-timeout", "30", "-o", str(part), DXC], check=True)
                with part.open("rb") as source:
                    shutil.copyfileobj(source, archive)
        archive.seek(0)
        digest = hashlib.sha256()
        for chunk in iter(lambda: archive.read(65536), b""):
            digest.update(chunk)
        if digest.hexdigest() != DXC_SHA256:
            raise ValueError("The DXC archive checksum did not match.")
        archive.seek(0)
        if cached and not cached.is_file():
            cached.parent.mkdir(parents=True, exist_ok=True)
            with cached.open("wb") as copy:
                shutil.copyfileobj(archive, copy)
            archive.seek(0)
        with ZipFile(archive) as package:
            for name in (*files, "LICENSE-LLVM.txt", "LICENSE-MIT.txt", "LICENSE-MS.txt"):
                dest = folder / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                temporary = dest.with_suffix(dest.suffix + ".tmp")
                temporary.write_bytes(package.read(name))
                temporary.replace(dest)


# Sphaira 1.0.0 (GPL-3.0, github.com/ITotalJustice/sphaira): the version whose HOME menu forwarders are known to give
# FightingNX all 4 CPU cores (README, "4-core forwarder"; the maintainer's console runs this exact file).
SPHAIRA = "https://github.com/ITotalJustice/sphaira/releases/download/1.0.0/sphaira.zip"
SPHAIRA_SHA256 = "198ca33684adf69080b9cb901db101e5a1e66c364decbb0273df06b53fbc6dac"


def fetch_sphaira(sd_root):
    """Sphaira 1.0.0 into switch/sphaira-1.0.0/ (its own folder: a newer Sphaira already on the card is left alone)."""
    dest = sd_root / "switch/sphaira-1.0.0/sphaira.nro"
    if dest.is_file():
        return
    cached = Path(os.environ["FIGHTINGNX_DOWNLOADS"]) / "sphaira-1.0.0.zip" if os.environ.get("FIGHTINGNX_DOWNLOADS") else None
    with tempfile.TemporaryDirectory() as folder:
        part = Path(folder) / "sphaira.zip"
        if cached and cached.is_file():
            shutil.copyfile(cached, part)
        else:
            print("Downloading Sphaira 1.0.0 (to make the HOME menu icon)", flush=True)
            subprocess.run([str(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/curl.exe"),
                            "-fsSL", "--retry", "5", "--connect-timeout", "30", "-o", str(part), SPHAIRA], check=True)
        if hashlib.sha256(part.read_bytes()).hexdigest() != SPHAIRA_SHA256:
            raise ValueError("The Sphaira download's checksum did not match.")
        if cached and not cached.is_file():
            cached.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(part, cached)
        with ZipFile(part) as package:
            data = package.read("switch/sphaira/sphaira.nro")
    dest.parent.mkdir(parents=True, exist_ok=True)
    temporary = dest.with_suffix(".nro.tmp")
    temporary.write_bytes(data)
    temporary.replace(dest)


FORWARDER_GUIDE = """FightingNX: smoother fights with all 4 CPU cores
=================================================

Started from the Homebrew Menu, FightingNX gets 3 of the Switch's 4 CPU cores. Started from its own icon on the
HOME menu (a "forwarder"), it gets all 4: fewer stutters and audio dropouts. You make the icon once, on the Switch:

1. In the Homebrew Menu, open Sphaira (it was copied to switch/sphaira-1.0.0 with FightingNX).
2. Press Y (Menu) -> Advanced -> Install options, and turn installing on for the system you use.
3. Back in the list, select FightingNX, press X (Options) -> Install forwarder.
4. Go back to the HOME menu and start FightingNX from its new icon.

Check: hold - for 3 seconds in the game. The mod menu shows an orange "Running on 3 of 4 CPU cores" note only
when it has 3; with the forwarder the note is gone.

Notes:
- Installed icons only start on a console whose custom firmware accepts them (signature patches). If the icon does
  not start, keep using the Homebrew Menu: the game works the same, just with 3 cores.
- Installing anything that is not from Nintendo can get a console banned if that system goes online. Do this on an
  emuMMC that you keep offline from Nintendo.
"""

# Next to the game on the SD card (install_app), like the credit the game shows at startup and in its mod menu.
CREDITS = """FightingNX: Fight Night Champion for Nintendo Switch
====================================================

A Switch port by berio23. The original, free and open source:
https://github.com/berio23/FightingNX

berio23 brought Fight Night Champion to the Switch: the port, its fixes, the performance and audio work, the mod
menu and the Windows installer.

Built on:
- sa2-nx by ChanseyIsTheBest: the Switch SDK fork, tools and Renut integration (GPL-3.0)
- FNC Reborn by Whompay: the game's function list, SDK patch and hooks (Apache-2.0)
- the ReXGlue SDK, reNut by masterspike52, plume, XenosRecomp, libmspack and Dear ImGui
- Sphaira by ITotalJustice makes the HOME menu icon

Sharing FightingNX, a video or a build of it? Please credit berio23 and link the page above.

FightingNX, Copyright (C) 2026 berio23. Free software under the GNU GPL-3.0.
Fight Night Champion is a trademark of Electronic Arts. FightingNX is not affiliated with or endorsed by Electronic
Arts, Microsoft or Nintendo.
"""


def remove_tree(path):
    # The extended-length prefix: a checkout moved to a longer path can hold build files past 260 characters.
    if sys.platform != "win32":
        shutil.rmtree(path)
        return
    full = str(Path(path).resolve())
    if not full.startswith("\\\\?\\"):
        full = "\\\\?\\UNC\\" + full[2:] if full.startswith("\\\\") else "\\\\?\\" + full
    shutil.rmtree(full)


def _cache_value(lines, name):
    for line in lines:
        if line.startswith(name + ":") and "=" in line:
            return line.split("=", 1)[1].strip()
    return None


def clear_moved_cmake_build(build_dir):
    """Start a CMake build folder over when its cache was made in another folder.

    CMake writes absolute paths into the cache and the Ninja files, so a checkout moved or copied elsewhere cannot
    use its build folders. CMake then stops with "The current CMakeCache.txt directory ... is different than the
    directory ... where CMakeCache.txt was created" (issue #10: Desktop to Downloads). Its build commands name the
    old paths, so Ninja would compile everything again anyway: the folder is set up again from the start.
    """
    build_dir = Path(build_dir)
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return False
    try:
        lines = cache.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return False
    made_in = _cache_value(lines, "CMAKE_CACHEFILE_DIR")
    source = _cache_value(lines, "CMAKE_HOME_DIRECTORY")
    if not made_in:
        return False
    try:
        # CMake's own check (cmCacheManager): the same file, so another spelling of this path still matches.
        same_folder = os.path.samefile(Path(made_in) / "CMakeCache.txt", cache)
    except OSError:
        same_folder = False  # the old folder is gone: the checkout was moved
    if same_folder and (not source or (Path(source) / "CMakeLists.txt").is_file()):
        return False
    print(f"{build_dir} was set up in {made_in}: this copy of FightingNX was moved or copied since. "
          "CMake cannot use a build folder from another place, so it starts over.", flush=True)
    remove_tree(build_dir)
    return True


def _is_junction(path):
    try:
        return bool(os.lstat(path).st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    except (OSError, AttributeError):
        return False


def stable_checkout():
    """A path for this copy of FightingNX that stays the same when the copy is moved (issue #10).

    A junction, %LOCALAPPDATA%\\FightingNX\\checkout, pointed at this copy. The Switch app is built through it, so the
    paths CMake and Ninja keep are the junction's: after the copy is moved (Downloads to Desktop) or replaced by a new
    download, the junction is pointed at it again and Ninja compiles only what changed, instead of the hours of a
    first build. None when no junction can be made (then the build uses the copy's own path, as before).
    """
    if sys.platform != "win32" or not os.environ.get("LOCALAPPDATA"):
        return None
    link = Path(os.environ["LOCALAPPDATA"]) / "FightingNX" / "checkout"
    try:
        if os.path.lexists(link):
            if not _is_junction(link):
                print(f"{link} is not a junction made by FightingNX, so it is left alone.", flush=True)
                return None
            try:
                if os.path.samefile(link, ROOT):
                    return link
            except OSError:
                pass  # it points at a copy that is gone
            os.rmdir(link)  # removes the junction only, never the folder it pointed at
        link.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(ROOT)], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if os.path.samefile(link, ROOT):
            return link
    except (OSError, subprocess.CalledProcessError):
        pass
    print(f"Could not make the junction {link}; the Switch app is built at this copy's own path.", flush=True)
    return None


def switch_build_root():
    """The path of this copy the Switch app is built through (see stable_checkout).

    A build folder already set up at the copy's own path, and still there, keeps that path: changing the path in the
    build commands would compile everything once more. Every other build (a new one, or one started over because the
    copy moved) goes through the junction.
    """
    cache = OUT / "switch" / "CMakeCache.txt"
    if cache.is_file():
        try:
            lines = cache.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            lines = []
        made_in = _cache_value(lines, "CMAKE_CACHEFILE_DIR")
        if made_in and os.path.normcase(os.path.normpath(made_in)) == os.path.normcase(os.path.normpath(OUT / "switch")):
            return ROOT
    return stable_checkout() or ROOT


def cmake(source, build, *options, env):
    clear_moved_cmake_build(build)
    run("cmake", "-S", source, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", *options, env=env)


def compile_target(build, *targets, env):
    options = ("--target", *targets) if targets else ()
    run("cmake", "--build", build, "--parallel", JOBS, *options, env=env)


def script(name, *args, env):
    run(sys.executable, ROOT / "tools" / name, *args, env=env)


def _hooked_set_hash():
    """SHA-256 of the guest addresses currently hooked in app/ and sdk/."""
    import importlib.util
    import re

    spec = importlib.util.spec_from_file_location("direct_calls", ROOT / "tools" / "direct_calls.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    mod.ROOT = str(ROOT)
    mod.APP = str(ROOT / "app")
    mod.GEN = str(ROOT / "app" / "generated" / "default")
    mod.SDK = str(ROOT / "sdk")
    mod.SOURCES = [
        str(ROOT / "app" / "src"), str(ROOT / "sdk" / "src"), str(ROOT / "sdk" / "include"),
        str(ROOT / "app" / "overrides.toml"), str(ROOT / "app" / "overrides_data_dll.toml"),
        str(ROOT / "app" / "perf_overrides.toml"), str(ROOT / "app" / "fnc_manifest.toml"),
        str(ROOT / "app" / "CMakeLists.txt"),
    ]
    mod.EXTRA_LIST = str(ROOT / "out" / "extra_hooks.txt")
    # direct_calls.hooked() also inspects APP/generated/hot, so keep module globals aligned.
    _ = re
    names = sorted(mod.hooked())
    return hashlib.sha256("\n".join(names).encode("ascii")).hexdigest()


def sync_direct_calls(env, *, ran_codegen=False):
    """Revert direct __imp__sub_X calls in generated code whenever new hooks are added."""
    import re

    flavor_path = ROOT / "app" / "codegen_flavor.toml"
    if not flavor_path.is_file():
        return
    flavor_text = flavor_path.read_text(encoding="utf-8", errors="replace")
    if not re.search(r"^\s*[a-z_]+\s*=\s*true\b", flavor_text, re.M):
        return
    OUT.mkdir(parents=True, exist_ok=True)
    hooks_stamp = OUT / "direct_calls.ok"
    current_hash = _hooked_set_hash()
    if ran_codegen:
        hooks_stamp.write_text(current_hash, encoding="ascii")
        return
    previous_hash = hooks_stamp.read_text(encoding="ascii").strip() if hooks_stamp.is_file() else ""
    if previous_hash == current_hash:
        return
    dc_env = dict(env)
    dc_env["REXSDK_DIR"] = str(ROOT / "sdk")
    for tree in ("default", "data_dll"):
        gen_dir = ROOT / "app" / "generated" / tree
        if gen_dir.is_dir():
            script("direct_calls.py", "--redo", "--gen", gen_dir, env=dc_env)
    hooks_stamp.write_text(current_hash, encoding="ascii")


def prepare(game, env, *, updating=False):
    stage("Preparing build dependencies")
    if not (ROOT / "sdk/thirdparty/glslang/CMakeLists.txt").is_file():
        if TOOLS:
            script("fetch_thirdparty.py", "--source", TOOLS / "rexglue-sdk", env=env)
        else:
            script("fetch_thirdparty.py", env=env)
    install_dxc()  # from the tools pack when there is one, else downloaded
    linked_game = link_game(game, env, updating=updating)
    stage("Recompiling your game")
    host = OUT / "host"
    common = ("-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
              "-DCMAKE_C_FLAGS=-march=x86-64-v2", "-DCMAKE_CXX_FLAGS=-march=x86-64-v2",
              "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5")
    if TOOLS:
        generator = TOOLS / "bin/rexglue.exe"
    else:
        cmake(ROOT / "sdk", host, *common, env=env)
        compile_target(host, "rexglue", env=env)
        generator = ROOT / "sdk/out/win-amd64/rexglue.exe"
    generated = ROOT / "app/generated/rexglue.cmake"
    stamp = OUT / "codegen.ok"
    xex = linked_game / "default.xex"
    xex_hash = hashlib.sha256(xex.read_bytes()).hexdigest()
    previous_hash = stamp.read_text(encoding="ascii").strip() if stamp.is_file() else ""
    inputs = (generator, ROOT / "app/fnc_manifest.toml",
              ROOT / "app/overrides.toml", ROOT / "app/perf_overrides.toml",
              ROOT / "app/codegen_flavor.toml", ROOT / "tools/post_codegen.py")
    xex_changed = previous_hash != xex_hash if previous_hash else (
        not stamp.is_file() or xex.stat().st_mtime > stamp.stat().st_mtime
    )
    ran_codegen = False
    if (not generated.is_file() or not stamp.is_file()
            or xex_changed
            or any(path.stat().st_mtime > stamp.stat().st_mtime for path in inputs)):
        # The post-codegen steps rewrite the generated files in place and are not safe to run twice on them: a run
        # stopped half way (the window closed, the PC out of memory) left a tree the next run failed on
        # ("pch_no_volatile.py failed", 2026-11-29). The stamp goes first, then the tree, so a stopped run always
        # starts the recompilation over.
        stamp.unlink(missing_ok=True)
        shutil.rmtree(ROOT / "app/generated", ignore_errors=True)
        run("powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            ROOT / "tools/codegen.ps1", "-Rexglue", generator, "-Flavor", "optimised", env=env)
        stamp.write_text(xex_hash, encoding="ascii")
        ran_codegen = True
    elif not previous_hash:
        # Preserve the old stamp's mtime so migration does not hide a changed build input.
        original_time = stamp.stat()
        stamp.write_text(xex_hash, encoding="ascii")
        os.utime(stamp, ns=(original_time.st_atime_ns, original_time.st_mtime_ns))
    sync_direct_calls(env, ran_codegen=ran_codegen)
    SHADERS.mkdir(parents=True, exist_ok=True)
    if TOOLS:
        return  # the PC project only builds XenosRecomp, which the pack has
    cmake(ROOT / "app", PC, *common, "-DSA2_RENUT_RENDERER=ON",
          "-DBANJO_RENUT_EARLY_ALPHA=OFF", f"-DFNC_SHADER_DUMP_DIR={SHADERS.as_posix()}",
          f"-DRENUT_SHADER_CAPTURE_DIR={SHADERS.as_posix()}", env=env)


def extract_shaders(game, destination, env):
    """Every shader container from the game's own archives (tools/fnc_extract_shaders.py): no capture run."""
    stage("Extracting the shaders from your game files")
    if TOOLS:
        (ROOT / "out/lzxdec").mkdir(parents=True, exist_ok=True)
        shutil.copyfile(TOOLS / "bin/lzxdec.dll", ROOT / "out/lzxdec/lzxdec.dll")
    clang = shutil.which("clang", path=env["PATH"])
    script("fnc_extract_shaders.py", "--game", game, "--out", destination, *(("--clang", clang) if clang else ()),
           env=env)
    if not any(destination.glob("vs_*.bin")) or not any(destination.glob("ps_*.bin")):
        raise ValueError("No shaders were found in the game files. Check that databigs/xenon/shaders.big exists.")


def _clear_stale_cmake_cache(build_dir, cxx_compiler):
    """Start a tools build folder over when it was configured with another compiler: CMake keeps the compiler it
    first found there (and its failed checks), even when a different one is passed."""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return
    try:
        lines = cache.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return
    configured = [line.split("=", 1)[1] for line in lines if line.startswith("CMAKE_CXX_COMPILER:") and "=" in line]
    if configured and Path(configured[0]).as_posix().lower() == Path(cxx_compiler).as_posix().lower():
        return
    remove_tree(build_dir)


def _write_uam_win32_includes(include_dir):
    include_dir.mkdir(parents=True, exist_ok=True)
    (include_dir / "pthread.h").write_text(
        """#pragma once
/* Minimal Windows host-Clang mutex shim for single-threaded uam_tool builds. */
typedef struct {
  volatile long locked;
} pthread_mutex_t;

typedef struct {
  int type;
} pthread_mutexattr_t;

enum { PTHREAD_MUTEX_NORMAL = 0, PTHREAD_MUTEX_RECURSIVE = 1 };
#define PTHREAD_MUTEX_INITIALIZER {0}

static inline int pthread_mutexattr_init(pthread_mutexattr_t *a) {
  a->type = PTHREAD_MUTEX_NORMAL;
  return 0;
}
static inline int pthread_mutexattr_settype(pthread_mutexattr_t *a, int type) {
  a->type = type;
  return 0;
}
static inline int pthread_mutexattr_destroy(pthread_mutexattr_t *a) {
  (void)a;
  return 0;
}
static inline int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) {
  (void)a;
  m->locked = 0;
  return 0;
}
static inline int pthread_mutex_destroy(pthread_mutex_t *m) {
  (void)m;
  return 0;
}
static inline int pthread_mutex_lock(pthread_mutex_t *m) {
  while (__atomic_exchange_n(&m->locked, 1, __ATOMIC_ACQUIRE) != 0) {
  }
  return 0;
}
static inline int pthread_mutex_unlock(pthread_mutex_t *m) {
  __atomic_store_n(&m->locked, 0, __ATOMIC_RELEASE);
  return 0;
}
""",
        encoding="utf-8",
    )
    (include_dir / "getopt.h").write_text(
        """#pragma once
/* Minimal getopt_long shim for uam_tool when built with Windows host Clang. */
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { no_argument = 0, required_argument = 1, optional_argument = 2 };

struct option {
  const char *name;
  int has_arg;
  int *flag;
  int val;
};

static char *optarg = NULL;
static int optind = 1;
static int opterr = 1;
static int optopt = 0;

static inline int getopt_long(int argc, char *const argv[], const char *optstring,
                              const struct option *longopts, int *longindex) {
  (void)opterr;
  optarg = NULL;
  if (optind >= argc || !argv[optind]) return -1;
  const char *arg = argv[optind];
  if (arg[0] != '-' || arg[1] == '\\0') return -1;
  if (arg[1] == '-') {
    if (arg[2] == '\\0') {
      ++optind;
      return -1;
    }
    const char *name = arg + 2;
    const char *eq = strchr(name, '=');
    size_t len = eq ? (size_t)(eq - name) : strlen(name);
    for (int i = 0; longopts && longopts[i].name; ++i) {
      if (strncmp(name, longopts[i].name, len) == 0 && longopts[i].name[len] == '\\0') {
        if (longindex) *longindex = i;
        ++optind;
        if (longopts[i].has_arg == required_argument) {
          if (eq) {
            optarg = (char *)(eq + 1);
          } else if (optind < argc) {
            optarg = argv[optind++];
          } else {
            optopt = longopts[i].val;
            return '?';
          }
        } else if (longopts[i].has_arg == optional_argument && eq) {
          optarg = (char *)(eq + 1);
        }
        if (longopts[i].flag) {
          *longopts[i].flag = longopts[i].val;
          return 0;
        }
        return longopts[i].val;
      }
    }
    return '?';
  }
  char c = arg[1];
  const char *spec = optstring ? strchr(optstring, c) : NULL;
  if (!spec) {
    optopt = (unsigned char)c;
    ++optind;
    return '?';
  }
  ++optind;
  if (spec[1] == ':') {
    if (arg[2] != '\\0') {
      optarg = (char *)(arg + 2);
    } else if (optind < argc) {
      optarg = argv[optind++];
    } else {
      optopt = (unsigned char)c;
      return '?';
    }
  }
  return (unsigned char)c;
}

#ifdef __cplusplus
}
#endif
""",
        encoding="utf-8",
    )


def host_shader_tools(devkit, env):
    tools = ROOT / "out/deko3d_tools"
    spirv_cross = tools / "spirv-cross-build"
    uam = tools / "uam-build"
    if TOOLS:
        for name, folder in (("spirv-cross.exe", spirv_cross), ("uam.exe", uam)):
            folder.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(TOOLS / "bin" / name, folder / name)
    if (spirv_cross / "spirv-cross.exe").is_file() and (uam / "uam.exe").is_file():
        return
    stage("Building the shader tools")
    # The LLVM clang for Windows that setup installs (build_environment puts it first on PATH). Not MSYS2's
    # clang64: devkitPro's MSYS2 often has its clang without the MinGW libraries it links with.
    llvm_bin = Path(shutil.which("clang++", path=env["PATH"])).parent
    compile_env = env
    c_compiler = (llvm_bin / "clang.exe").as_posix()
    cxx_compiler = (llvm_bin / "clang++.exe").as_posix()
    common = (f"-DCMAKE_C_COMPILER={c_compiler}", f"-DCMAKE_CXX_COMPILER={cxx_compiler}",
              "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5")
    win32_inc = OUT / "uam-win32-include"
    _write_uam_win32_includes(win32_inc)
    uam_flags = f'-DYY_NO_UNISTD_H -DNOMINMAX -DWIN32_LEAN_AND_MEAN -Dstrtok_r=strtok_s -isystem "{win32_inc.as_posix()}"'
    uam_options = (*common, f"-DCMAKE_C_FLAGS={uam_flags}", f"-DCMAKE_CXX_FLAGS={uam_flags}")

    if not (spirv_cross / "spirv-cross.exe").is_file():
        source = OUT / "SPIRV-Cross"
        if not (source / "CMakeLists.txt").is_file():
            source.mkdir(parents=True, exist_ok=True)
            run("git", "init", "-q", source, env=env)
            run("git", "-C", source, "fetch", "--depth=1",
                "https://github.com/KhronosGroup/SPIRV-Cross.git", SPIRV_CROSS, env=env)
            run("git", "-c", "core.longpaths=true", "-C", source, "checkout", "--detach", "FETCH_HEAD", env=env)
        _clear_stale_cmake_cache(spirv_cross, cxx_compiler)
        cmake(source, spirv_cross, *common, "-DSPIRV_CROSS_ENABLE_TESTS=OFF",
              "-DSPIRV_CROSS_ENABLE_C_API=OFF", env=compile_env)
        compile_target(spirv_cross, "spirv-cross", env=compile_env)
    if not (uam / "uam.exe").is_file():
        _clear_stale_cmake_cache(uam, cxx_compiler)
        cmake(ROOT / "app/thirdparty/uam", uam, *uam_options, env=compile_env)
        compile_target(uam, "uam_tool", env=compile_env)


def shader_fingerprint(paths, *, relative_to=None):
    digest = hashlib.sha256()
    for path in paths:
        file_digest = hashlib.sha256()
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                file_digest.update(block)
        digest.update(os.fsencode(path.relative_to(relative_to) if relative_to else path))
        digest.update(b"\0")
        digest.update(file_digest.digest())
    return digest.hexdigest()


def shader_package(game, devkit, env):
    host_shader_tools(devkit, env)
    if TOOLS:
        recompiler = TOOLS / "bin/XenosRecomp.exe"
        decoder_inputs = (TOOLS / "bin/lzxdec.dll",)
    else:
        compile_target(PC, "renut_xenos_recomp", env=env)
        recompiler = PC / "xenos_recomp/build/XenosRecomp/XenosRecomp.exe"
        mspack = ROOT / "sdk/thirdparty/libmspack/libmspack/mspack"
        decoder_inputs = (ROOT / "tools/lzxdec/lzxdec.c", mspack / "lzxd.c", *sorted(mspack.glob("*.h")))
    xenos_dir = ROOT / "app/thirdparty/reblue-XenosRecomp"
    shader_header = xenos_dir / "XenosRecomp/shader_common.h"
    archives = sorted((game / "databigs").rglob("*.big"))
    inputs = (
        *decoder_inputs, recompiler, shader_header, Path(env["FNC_ZSTD"]),
        xenos_dir / "thirdparty/dxc-bin/bin/x64/dxcompiler.dll",
        ROOT / "out/deko3d_tools/spirv-cross-build/spirv-cross.exe",
        ROOT / "out/deko3d_tools/uam-build/uam.exe",
        *(ROOT / "tools" / name for name in (
            "fnc_extract_shaders.py", "renut_switch_shader_cache.py", "deko3d_shaders.py", "deko3d_glsl.py",
            "deko3d_glsl_opt.py", "deko3d_shader_package.py",
        )),
        Path(__file__),
    )
    package_dir = ROOT / "app/out/renut_switch"
    outputs = tuple(package_dir / name for name in (
        "shader_cache_switch.cpp", "spirv_cache.zst", "deko3d_glsl_switch.cpp", "deko3d_glsl.bin",
    ))
    stamp = OUT / "shaders.sha256"
    # SD drive letters and the PC dump's folder can differ even when their archives are identical.
    fingerprint = shader_fingerprint(archives, relative_to=game) + shader_fingerprint(inputs)
    if stamp.is_file() and all(path.is_file() for path in outputs):
        if stamp.read_text(encoding="utf-8") == fingerprint + shader_fingerprint(outputs):
            stage("Reusing the local Switch shaders")
            return

    stamp.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT, prefix="shader-build-") as folder:
        folder = Path(folder)
        extracted = folder / "extracted"
        extract_shaders(game, extracted, env)
        stage("Translating captured shaders for Switch")
        spirv = folder / "spirv"
        spirv.mkdir()
        shader_env = dict(env, BANJO_DEKO3D_SPIRV_DIR=str(spirv))
        output = PC / "renut_gpu/shader_cache.cpp"
        output.parent.mkdir(parents=True, exist_ok=True)
        run(recompiler, extracted, output, shader_header, env=shader_env)
        failed = list(spirv.glob("*.fail"))
        if failed:
            raise ValueError(f"DXC could not translate {len(failed)} captured shaders.")
        script("renut_switch_shader_cache.py", "--pc", PC, env=env)
        script("deko3d_shaders.py", "--spirv", spirv, "--out", folder, "--jobs", JOBS, "--no-uam", env=env)
        if sum(1 for _ in spirv.glob("*.spv")) != sum(1 for _ in (folder / "glsl").glob("*.glsl")):
            raise ValueError("The shader conversion log reports shaders that could not be converted.")
        script("deko3d_glsl_opt.py", "--in", folder / "glsl", "--out", folder / "optimized", "--check", env=env)
        script("deko3d_shader_package.py", "--glsl", folder / "optimized", env=env)
    temporary_stamp = stamp.with_suffix(".tmp")
    temporary_stamp.write_text(fingerprint + shader_fingerprint(outputs), encoding="utf-8")
    temporary_stamp.replace(stamp)


def save_setting(path, key, value):
    """One `key = value` line in FNCReborn.toml (the game's saved choices, also written by its mod menu)."""
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    lines = [line for line in lines if line.split("=", 1)[0].strip() != key]
    lines.append(f"{key} = {value}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def package(game, nro, overclock=None):
    dest = SD_ROOT / "switch/fnc-nx"
    dest.mkdir(parents=True, exist_ok=True)
    # Skip copying the disc again after recompiling the same dump.
    game_dest = dest / "game_root"
    if game_dest.resolve().is_relative_to(game):
        raise ValueError("Choose a game folder outside the install output.")
    if not game_dest.is_dir():
        with tempfile.TemporaryDirectory(dir=dest, prefix="game-copy-") as temporary:
            copied = Path(temporary) / "game_root"
            shutil.copytree(game, copied)
            copied.rename(game_dest)
    install_app(dest, nro)
    if overclock is not None:
        save_setting(dest / "FNCReborn.toml", "fnc_overclock", "true" if overclock else "false")
    # The 4-core HOME menu icon: Sphaira to make it, and the steps next to the game.
    fetch_sphaira(SD_ROOT)
    (dest / "HOME-MENU-ICON.txt").write_text(FORWARDER_GUIDE, encoding="utf-8")


def install_app(dest, nro):
    # Stage both files on the destination drive before replacing anything. Keep the mod menu's settings in
    # FNCReborn.toml and back up a differing fnc-nx.toml, which contains build defaults.
    config = dest / "fnc-nx.toml"
    shipped = ROOT / "app/fnc-nx-switch.toml"
    with tempfile.TemporaryDirectory(dir=dest, prefix="update-") as folder:
        staging = Path(folder)
        staged_nro = staging / "fnc-nx.nro"
        staged_config = staging / "fnc-nx.toml"
        shutil.copyfile(nro, staged_nro)
        shutil.copyfile(shipped, staged_config)
        if config.exists() and config.read_bytes() != staged_config.read_bytes():
            backup = staging / "fnc-nx.toml.old"
            shutil.copyfile(config, backup)
            backup.replace(dest / backup.name)
        staged_nro.replace(dest / staged_nro.name)
        staged_config.replace(config)
    (dest / "CREDITS.txt").write_text(CREDITS, encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("build",))
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--game", type=Path)
    source.add_argument("--update", type=Path, help="Update the FightingNX folder on an existing SD card")
    parser.add_argument("--devkitpro", required=True, type=Path)
    parser.add_argument("--overclock", choices=("on", "off"), default="on",
                        help="CPU 1785 / GPU 768 / memory 1600 MHz while the game runs (the mod menu switches it)")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("The FightingNX installer requires Windows.")
    devkit = args.devkitpro.resolve()
    # out\installer\ holds the build's stamps; the tool build used to create it on the way (sandbox, 2026-11-30).
    OUT.mkdir(parents=True, exist_ok=True)
    try:
        dest = installed_folder(args.update) if args.update is not None else None
        if dest is None:
            game = args.game.resolve()
            validate_game(game)
        else:
            game = dest / "game_root"
        stage("Checking your build tools")
        env = build_environment(devkit)
        prepare(game, env, updating=dest is not None)
        shader_package(game, devkit, env)
        stage("Building the Switch app")
        # The junction is pointed at this copy first: a build made through it is then this copy's, not a moved one.
        build_root = switch_build_root()
        if clear_moved_cmake_build(OUT / "switch"):
            print("The Switch app is compiled from the start again: this takes as long as the first build."
                  + (" Later moves of this folder only compile what changed." if build_root != ROOT else ""),
                  flush=True)
        run("powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            build_root / "tools/win/build_switch.ps1", "-BuildDir", build_root / OUT.relative_to(ROOT) / "switch",
            "-NoNvk", "-Jobs", JOBS, "-LtoJobs", LTO_JOBS, env=env)
        stage("Preparing the SD card folder")
        nro = OUT / "switch/sa2.nro"
        if dest is None:
            package(game, nro, overclock=args.overclock == "on")
        else:
            install_app(dest, nro)
        stage("Switch folder ready")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"\n{error}\n")


if __name__ == "__main__":
    main()
