"""The FightingNX tools pack: the Windows tools the installer would otherwise compile, prebuilt, in one zip.

Nothing from the game is in it: generic tools (the code generator, the shader translator and compilers), the SDK's
open-source third-party sources, CMake, Ninja and a Python wheel, each with its licence. With the pack the installer
needs no LLVM, no Microsoft C++ headers (xwin), no Git and no source build of any tool: only Python and devkitPro.

    python tools/win/tools_pack.py build --out out/tools-pack        build the pack (a machine with the full toolchain:
                                                                     tools/win/env.ps1 or GitHub Actions' runner)
    python tools/win/tools_pack.py scan out/tools-pack/<zip or dir>  look for personal information in it

Layout of FightingNX-tools-<version>.zip:
    bin/          rexglue.exe + rexruntime.dll, XenosRecomp.exe + fmt.dll + dxcompiler.dll + dxil.dll, spirv-cross.exe,
                  uam.exe, lzxdec.dll and Microsoft's C++ runtime DLLs (app-local, as its redistribution terms allow)
    cmake/ ninja/ CMake and Ninja for the Switch build
    wheels/       xxhash for Python (the shader scripts use it)
    rexglue-sdk/  the ReXGlue SDK v0.10.0 release with its submodules (fetch_thirdparty.py --source)
    dxc-bin/      Microsoft's DirectX Shader Compiler, as tools/win/installer_build.py installs it
    licenses/     every component's licence
    manifest.json the version, the source commit, and every file's SHA-256
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import installer_build as ib  # noqa: E402

VERSION = "2"  # 2: symbolic links in the third-party copy are kept (1 lost libmspack's cabextract/mspack)
CMAKE = ("https://github.com/Kitware/CMake/releases/download/v3.31.6/cmake-3.31.6-windows-x86_64.zip",
         "cmake-3.31.6-windows-x86_64")
NINJA = "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip"
XXHASH = "xxhash==3.5.0"
CRT_DLLS = ("msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll")

# Personal information that must never be in the pack (scan): user folders and this machine's account names.
SCAN_PATTERNS = [rb"[A-Za-z]:\\Users\\(?!Public\\|Default\\|runneradmin\\|WDAGUtilityAccount\\)[^\\\x00]{1,64}\\",
                 rb"[A-Za-z]:/Users/(?!Public/|Default/|runneradmin/|WDAGUtilityAccount/)[^/\x00]{1,64}/",
                 rb"/c/Users/(?!Public/|runneradmin/)[^/\x00]{1,64}/"]


def curl(url, dest):
    subprocess.run([str(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/curl.exe"),
                    "-fsSL", "--retry", "5", "--connect-timeout", "30", "-o", str(dest), url], check=True)


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def crt_dir():
    """Microsoft's C++ runtime DLLs: FIGHTINGNX_CRT_DIR, Visual Studio's redistributable folder, or System32."""
    if os.environ.get("FIGHTINGNX_CRT_DIR"):
        return Path(os.environ["FIGHTINGNX_CRT_DIR"])
    for vs in Path(os.environ.get("ProgramFiles", r"C:\Program Files")).glob("Microsoft Visual Studio/*/*"):
        hits = sorted(vs.glob("VC/Redist/MSVC/*/x64/Microsoft.VC14*.CRT"))
        if hits:
            return hits[-1]
    print("warning: no Visual Studio redistributable folder; taking the C++ runtime from System32", flush=True)
    return Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"


def build(out, local_test=False):
    stage = out / f"FightingNX-tools-{VERSION}"
    shutil.rmtree(stage, ignore_errors=True)
    (stage / "bin").mkdir(parents=True)
    (stage / "licenses").mkdir()
    devkit = Path(os.environ.get("DEVKITPRO", r"C:\devkitPro"))
    env = ib.build_environment(devkit) if (devkit / "libnx").is_dir() else ib_environment_without_devkit()
    work = ib.OUT / "tools-pack-build"
    work.mkdir(parents=True, exist_ok=True)
    common = ("-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++",
              "-DCMAKE_C_FLAGS=-march=x86-64-v2", "-DCMAKE_CXX_FLAGS=-march=x86-64-v2",
              "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5")

    print("== third-party sources (ReXGlue SDK v0.10.0 with submodules)", flush=True)
    # sdk/thirdparty made complete (fetch_thirdparty.py: the release's files the fork does not carry), then copied:
    # the installer's fetch_thirdparty.py --source takes the files its checkout does not have yet.
    if not (ROOT / "sdk/thirdparty/glslang/CMakeLists.txt").is_file():
        ib.script("fetch_thirdparty.py", env=env)
    # Symbolic links are copied as what they point to; only broken ones are left out (on GitHub's runner git checks
    # MoltenVK's macOS-only links out as real links to folders that are not there, which copytree fails on). Leaving
    # out every link lost libmspack's cabextract/mspack (a link to libmspack/mspack) from tools pack 1.
    base_ignore = shutil.ignore_patterns(".git", "__pycache__")

    def ignore(folder, names):
        broken = {n for n in names if os.path.islink(os.path.join(folder, n)) and not os.path.exists(os.path.join(folder, n))}
        return set(base_ignore(folder, names)) | broken

    shutil.copytree(ROOT / "sdk/thirdparty", stage / "rexglue-sdk" / "thirdparty", ignore=ignore)

    print("== DXC", flush=True)
    ib.install_dxc()
    dxc = ROOT / "app/thirdparty/reblue-XenosRecomp/thirdparty/dxc-bin"
    shutil.copytree(dxc, stage / "dxc-bin")

    print("== rexglue (the code generator)", flush=True)
    host = work / "host"
    ib.cmake(ROOT / "sdk", host, *common, env=env)
    ib.compile_target(host, "rexglue", env=env)
    gen = ROOT / "sdk/out/win-amd64"
    for name in ("rexglue.exe", "rexruntime.dll"):
        shutil.copy2(gen / name, stage / "bin" / name)

    print("== XenosRecomp (the shader translator)", flush=True)
    recomp = work / "xenosrecomp"
    ib.cmake(ROOT / "app/thirdparty/reblue-XenosRecomp", recomp, *common, "-DXENOS_RECOMP_RENUT=ON",
             "-DXENOS_RECOMP_DXIL=ON", env=env)
    ib.compile_target(recomp, "XenosRecomp", env=env)
    exe = next(recomp.rglob("XenosRecomp.exe"))
    for f in [exe, *exe.parent.glob("*.dll")]:
        shutil.copy2(f, stage / "bin" / f.name)

    print("== spirv-cross and uam (the deko3d shader tools)", flush=True)
    ib.host_shader_tools(devkit, env)
    tools = ROOT / "out/deko3d_tools"
    shutil.copy2(tools / "spirv-cross-build/spirv-cross.exe", stage / "bin")
    shutil.copy2(tools / "uam-build/uam.exe", stage / "bin")

    print("== lzxdec (the LZX decoder of the shader extraction)", flush=True)
    sys.path.insert(0, str(ROOT / "tools"))
    import fnc_extract_shaders  # noqa: E402
    lzx = work / "lzx"
    fnc_extract_shaders.build_lzx(lzx, shutil.which("clang", path=env["PATH"]))
    shutil.copy2(lzx / "lzxdec.dll", stage / "bin")

    print("== Microsoft C++ runtime (app-local)", flush=True)
    crt = crt_dir()
    for name in CRT_DLLS:
        hit = next((p for p in crt.iterdir() if p.name.lower() == name), None)
        if not hit:
            sys.exit(f"{name} not found in {crt}")
        shutil.copy2(hit, stage / "bin" / name)

    print("== CMake and Ninja", flush=True)
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        curl(CMAKE[0], t / "cmake.zip")
        with zipfile.ZipFile(t / "cmake.zip") as z:
            z.extractall(t)
        shutil.copytree(t / CMAKE[1], stage / "cmake", ignore=shutil.ignore_patterns("doc", "man"))
        # doc/cmake/Copyright.txt in 3.31.6's zip (doc/cmake-<major.minor>/ in some other releases)
        notice = next(p for p in sorted((t / CMAKE[1] / "doc").glob("*/Copyright.txt")))
        shutil.copy2(notice, stage / "licenses/CMake-Copyright.txt")
        curl(NINJA, t / "ninja.zip")
        (stage / "ninja").mkdir()
        with zipfile.ZipFile(t / "ninja.zip") as z:
            z.extractall(stage / "ninja")

    print("== xxhash wheel", flush=True)
    subprocess.run([sys.executable, "-m", "pip", "download", XXHASH, "--only-binary=:all:", "--no-deps",
                    "--platform", "win_amd64", "--python-version", "3.12", "-d", str(stage / "wheels")], check=True)

    print("== licences", flush=True)
    licences = {
        "FightingNX-LICENSE.txt": ROOT / "LICENSE",
        "FNC-Reborn-NOTICE.txt": ROOT / "NOTICE.fnc-reborn",
    }
    for name, src in licences.items():
        if src.is_file():
            shutil.copy2(src, stage / "licenses" / name)
    for src in (dxc.glob("LICENSE*")):
        shutil.copy2(src, stage / "licenses" / f"DXC-{src.name}")
    for name, src in (("SPIRV-Cross-LICENSE.txt", ib.OUT / "SPIRV-Cross/LICENSE"),
                      ("uam-LICENSE.txt", ROOT / "app/thirdparty/uam/LICENSE"),
                      ("libmspack-COPYING.LIB.txt", ROOT / "sdk/thirdparty/libmspack/libmspack/COPYING.LIB"),
                      ("XenosRecomp-LICENSE.txt", ROOT / "app/thirdparty/reblue-XenosRecomp/LICENSE.md")):
        if src.is_file():
            shutil.copy2(src, stage / "licenses" / name)
    (stage / "licenses/README.txt").write_text(
        "Licences of the FightingNX tools pack's components. The ReXGlue SDK's third-party sources (rexglue-sdk/) "
        "carry their own licence files in their folders. Ninja is under the Apache License 2.0, xxhash (wheels/) under "
        "the BSD 2-Clause licence. Microsoft's C++ runtime DLLs (bin/msvcp140*.dll, bin/vcruntime140*.dll) are "
        "Microsoft's redistributable files, deployed next to the tools that use them.\n", encoding="utf-8")

    finish(stage, out, local_test)


def finish(stage, out, local_test=False):
    """The manifest, the personal-information scan and the zip of a staged pack folder."""
    # The Vulkan loader's tests (never built: the loader is not even used on the Switch) hold the deepest paths of the
    # pack, past Windows' 260-character limit once unpacked under a user's AppData (sandbox, 2026-11-30): left out.
    tests = stage / "rexglue-sdk/thirdparty/vulkan-loader/tests"
    if tests.is_dir():
        shutil.rmtree(tests)
        print("  left out: rexglue-sdk/thirdparty/vulkan-loader/tests (deep paths, never built)")
    # Files with non-ASCII names (a Vulkan-Loader test's volcano-emoji .def) break Windows' tar and other unzippers;
    # none is built, so they are left out.
    for p in sorted(stage.rglob("*")):
        if p.is_file() and not p.relative_to(stage).as_posix().isascii():
            print(f"  left out (non-ASCII name): {p.relative_to(stage).as_posix().encode('ascii', 'backslashreplace').decode()}")
            p.unlink()
    commit = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    files = {p.relative_to(stage).as_posix(): sha256(p) for p in sorted(stage.rglob("*"))
             if p.is_file() and p.name != "manifest.json"}
    (stage / "manifest.json").write_text(json.dumps({"version": VERSION, "commit": commit, "files": files},
                                                    indent=1), encoding="utf-8")

    found = scan(stage)
    if found and not local_test:
        sys.exit(f"personal information found in the pack ({len(found)} file(s)); not packed")
    # A pack built on a personal PC for a local test carries that PC's paths: named so it is never published.
    zip_path = out / (f"FightingNX-tools-{VERSION}-LOCAL-TEST.zip" if local_test else f"FightingNX-tools-{VERSION}.zip")
    zip_path.unlink(missing_ok=True)
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for p in sorted(stage.rglob("*")):
            if p.is_file():
                z.write(p, p.relative_to(out).as_posix())
    digest = sha256(zip_path)
    (out / f"{zip_path.name}.sha256").write_text(f"{digest}  {zip_path.name}\n", encoding="utf-8")
    print(f"{zip_path} ({zip_path.stat().st_size / 1e6:.0f} MB) sha256 {digest}")


def ib_environment_without_devkit():
    """The Windows toolchain environment (tools/win/env.ps1) on a machine without devkitPro (GitHub Actions)."""
    code = ("$ErrorActionPreference = 'Stop'; . (Join-Path $env:FNC_INSTALL_ROOT 'tools/win/env.ps1'); "
            "Get-ChildItem Env: | ForEach-Object { $_.Name + '=' + $_.Value }")
    env = dict(os.environ, FNC_INSTALL_ROOT=str(ROOT))
    out = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", code],
                         cwd=ROOT, env=env, capture_output=True, text=True, check=True).stdout
    return dict(line.split("=", 1) for line in out.splitlines() if "=" in line)


def scan(target, extra=()):
    """Every file of the pack (a folder or the zip) searched for user folders, account names and e-mail addresses.
    Returns [(file, match)]; prints them."""
    patterns = [re.compile(p) for p in SCAN_PATTERNS]
    words = set(extra)
    for var in ("USERNAME", "USERPROFILE"):
        value = os.environ.get(var, "")
        if value:
            words.add(Path(value).name)
    try:
        email = subprocess.run(["git", "config", "user.email"], capture_output=True, text=True).stdout.strip()
        if email:
            words.add(email)
    except OSError:
        pass
    words = {w for w in words if len(w) >= 4 and w.lower() not in ("runneradmin", "wdagutilityaccount")}
    word_patterns = [re.compile(re.escape(w.encode("utf-8")), re.I) for w in words]
    word_patterns += [re.compile(re.escape(w.encode("utf-16-le")), re.I) for w in words]

    def items():
        if zipfile.is_zipfile(target):
            with zipfile.ZipFile(target) as z:
                for name in z.namelist():
                    yield name, z.read(name)
        else:
            for p in sorted(Path(target).rglob("*")):
                if p.is_file():
                    yield p.relative_to(target).as_posix(), p.read_bytes()

    # The names / addresses fail anywhere. A user folder fails in what this pack builds (bin/, wheels/, the manifest);
    # in the unchanged third-party sources and CMake (other projects' examples and test data, published by them as
    # they are) it is only listed.
    def built(name):
        rel = name.split("/", 1)[1] if name.startswith("FightingNX-tools-") else name
        return rel.startswith(("bin/", "wheels/")) or rel == "manifest.json"

    found, listed = [], []
    for name, data in items():
        hit = next((m for pat in word_patterns for m in [pat.search(data) or pat.search(name.encode("utf-8"))] if m),
                   None)
        if hit:
            found.append((name, hit.group(0)[:80]))
            continue
        hit = next((m for pat in patterns for m in [pat.search(data)] if m), None)
        if hit:
            (found if built(name) else listed).append((name, hit.group(0)[:80]))
    for name, hit in listed:
        print(f"  upstream example path (not personal): {name}: {hit!r}")
    for name, hit in found:
        print(f"  PERSONAL? {name}: {hit!r}")
    print(f"scan: {len(found)} file(s) with personal information (checked for user folders and {len(words)} "
          f"name(s) or address(es))")
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--out", type=Path, default=ROOT / "out/tools-pack")
    b.add_argument("--local-test", action="store_true",
                   help="build on this PC for a local test: personal paths are reported but allowed, and the zip is "
                        "named -LOCAL-TEST (never publish it)")
    r = sub.add_parser("repack", help="redo the manifest, scan and zip of an already built pack folder")
    r.add_argument("--out", type=Path, default=ROOT / "out/tools-pack")
    r.add_argument("--local-test", action="store_true")
    s = sub.add_parser("scan")
    s.add_argument("target", type=Path)
    s.add_argument("--word", action="append", default=[], help="also look for this text (repeatable)")
    args = parser.parse_args()
    if args.cmd == "build":
        args.out.mkdir(parents=True, exist_ok=True)
        build(args.out.resolve(), local_test=args.local_test)
    elif args.cmd == "repack":
        out = args.out.resolve()
        finish(out / f"FightingNX-tools-{VERSION}", out, local_test=args.local_test)
    else:
        sys.exit(1 if scan(args.target, args.word) else 0)


if __name__ == "__main__":
    main()
