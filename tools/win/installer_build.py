"""Local FightingNX build steps used by the Windows installer."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from urllib.request import urlopen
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


def link_game(game, env):
    assets = ROOT / "assets"
    assets.mkdir(exist_ok=True)
    linked = assets / "game_root"
    if linked.exists():
        if not linked.samefile(game):
            raise ValueError("This checkout already uses another game folder. Use a fresh checkout for a different dump.")
        return
    if os.path.lexists(linked):
        raise ValueError("assets/game_root is a broken link. Use a fresh checkout or fix the link.")
    env.update(FNC_INSTALL_GAME=str(game), FNC_INSTALL_LINK=str(linked))
    run("powershell.exe", "-NoProfile", "-Command",
        "$ErrorActionPreference = 'Stop'; New-Item -ItemType Junction "
        "-Path $env:FNC_INSTALL_LINK -Target $env:FNC_INSTALL_GAME | Out-Null", env=env)


def install_dxc():
    folder = ROOT / "app/thirdparty/reblue-XenosRecomp/thirdparty/dxc-bin"
    files = ("bin/x64/dxc.exe", "bin/x64/dxcompiler.dll", "bin/x64/dxil.dll", "lib/x64/dxcompiler.lib")
    if all((folder / name).is_file() for name in files):
        return
    print("Downloading Microsoft's DirectX Shader Compiler", flush=True)
    with tempfile.TemporaryFile() as archive:
        with urlopen(DXC, timeout=60) as response:
            shutil.copyfileobj(response, archive)
        archive.seek(0)
        digest = hashlib.sha256()
        for chunk in iter(lambda: archive.read(65536), b""):
            digest.update(chunk)
        if digest.hexdigest() != DXC_SHA256:
            raise ValueError("The DXC archive checksum did not match.")
        archive.seek(0)
        with ZipFile(archive) as package:
            for name in (*files, "LICENSE-LLVM.txt", "LICENSE-MIT.txt", "LICENSE-MS.txt"):
                dest = folder / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                temporary = dest.with_suffix(dest.suffix + ".tmp")
                temporary.write_bytes(package.read(name))
                temporary.replace(dest)


def cmake(source, build, *options, env):
    run("cmake", "-S", source, "-B", build, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", *options, env=env)


def compile_target(build, *targets, env):
    options = ("--target", *targets) if targets else ()
    run("cmake", "--build", build, "--parallel", JOBS, *options, env=env)


def script(name, *args, env):
    run(sys.executable, ROOT / "tools" / name, *args, env=env)


def prepare(game, env):
    stage("Preparing build dependencies")
    if not (ROOT / "sdk/thirdparty/glslang/CMakeLists.txt").is_file():
        script("fetch_thirdparty.py", env=env)
    install_dxc()
    link_game(game, env)
    stage("Recompiling your game")
    host = OUT / "host"
    common = ("-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
              "-DCMAKE_C_FLAGS=-march=x86-64-v2", "-DCMAKE_CXX_FLAGS=-march=x86-64-v2",
              "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5")
    cmake(ROOT / "sdk", host, *common, env=env)
    compile_target(host, "rexglue", env=env)
    generator = ROOT / "sdk/out/win-amd64/rexglue.exe"
    generated = ROOT / "app/generated/rexglue.cmake"
    stamp = OUT / "codegen.ok"
    inputs = (generator, game / "default.xex", ROOT / "app/fnc_manifest.toml",
              ROOT / "app/overrides.toml", ROOT / "app/perf_overrides.toml",
              ROOT / "app/codegen_flavor.toml", ROOT / "tools/post_codegen.py")
    if (not generated.is_file() or not stamp.is_file()
            or any(path.stat().st_mtime > stamp.stat().st_mtime for path in inputs)):
        # The post-codegen steps rewrite the generated files in place and are not safe to run twice on them: a run
        # stopped half way (the window closed, the PC out of memory) left a tree the next run failed on
        # ("pch_no_volatile.py failed", 2026-11-29). The stamp goes first, then the tree, so a stopped run always
        # starts the recompilation over.
        stamp.unlink(missing_ok=True)
        shutil.rmtree(ROOT / "app/generated", ignore_errors=True)
        run("powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            ROOT / "tools/codegen.ps1", "-Rexglue", generator, "-Flavor", "optimised", env=env)
        stamp.touch()
    SHADERS.mkdir(parents=True, exist_ok=True)
    cmake(ROOT / "app", PC, *common, "-DSA2_RENUT_RENDERER=ON",
          "-DBANJO_RENUT_EARLY_ALPHA=OFF", f"-DFNC_SHADER_DUMP_DIR={SHADERS.as_posix()}",
          f"-DRENUT_SHADER_CAPTURE_DIR={SHADERS.as_posix()}", env=env)


def extract_shaders(game, env):
    """Every shader container from the game's own archives (tools/fnc_extract_shaders.py): no capture run."""
    stage("Extracting the shaders from your game files")
    clang = shutil.which("clang", path=env["PATH"])
    script("fnc_extract_shaders.py", "--game", game, "--out", SHADERS, *(("--clang", clang) if clang else ()),
           env=env)
    if not any(SHADERS.glob("vs_*.bin")) or not any(SHADERS.glob("ps_*.bin")):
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
    shutil.rmtree(build_dir)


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


def shader_package(devkit, env):
    host_shader_tools(devkit, env)
    stage("Translating captured shaders for Switch")
    with tempfile.TemporaryDirectory(dir=OUT, prefix="shader-build-") as folder:
        folder = Path(folder)
        spirv = folder / "spirv"
        spirv.mkdir()
        shader_env = dict(env, BANJO_DEKO3D_SPIRV_DIR=str(spirv))
        compile_target(PC, "renut_xenos_recomp", env=env)
        recompiler = PC / "xenos_recomp/build/XenosRecomp/XenosRecomp.exe"
        output = PC / "renut_gpu/shader_cache.cpp"
        output.parent.mkdir(parents=True, exist_ok=True)
        run(recompiler, SHADERS, output,
            ROOT / "app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h", env=shader_env)
        failed = list(spirv.glob("*.fail"))
        if failed:
            raise ValueError(f"DXC could not translate {len(failed)} captured shaders.")
        script("renut_switch_shader_cache.py", "--pc", PC, env=env)
        script("deko3d_shaders.py", "--spirv", spirv, "--out", folder, "--jobs", JOBS, "--no-uam", env=env)
        if sum(1 for _ in spirv.glob("*.spv")) != sum(1 for _ in (folder / "glsl").glob("*.glsl")):
            raise ValueError("The shader conversion log reports shaders that could not be converted.")
        script("deko3d_glsl_opt.py", "--in", folder / "glsl", "--out", folder / "optimized", "--check", env=env)
        script("deko3d_shader_package.py", "--glsl", folder / "optimized", env=env)


def package(game, nro):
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
    config = dest / "fnc-nx.toml"
    if not config.exists():
        shutil.copyfile(ROOT / "app/fnc-nx-switch.toml", config)
    staged = dest / "fnc-nx.nro.tmp"
    shutil.copyfile(nro, staged)
    staged.replace(dest / "fnc-nx.nro")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("build",))
    parser.add_argument("--game", required=True, type=Path)
    parser.add_argument("--devkitpro", required=True, type=Path)
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("The FightingNX installer requires Windows.")
    game, devkit = args.game.resolve(), args.devkitpro.resolve()
    try:
        validate_game(game)
        stage("Checking your build tools")
        env = build_environment(devkit)
        prepare(game, env)
        extract_shaders(game, env)
        shader_package(devkit, env)
        stage("Building the Switch app")
        run("powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            ROOT / "tools/win/build_switch.ps1", "-BuildDir", OUT / "switch",
            "-NoNvk", "-Jobs", JOBS, "-LtoJobs", LTO_JOBS, env=env)
        stage("Preparing the SD card folder")
        package(game, OUT / "switch/sa2.nro")
        stage("Switch folder ready")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"\n{error}\n")


if __name__ == "__main__":
    main()
