"""Extract Fight Night Champion's shader containers from the player's own game files (no shader capture run).

FNC loads its shaders as .fxo objects from its EA "EB" archives (databigs/xenon/*.big: shaders.big and boot.big hold
them), each entry "chunklzx": XMemCompress LZX in chunks. Every Xenos shader container in them (magic 0x102A1101 vertex,
0x102A1100 pixel; the virtual part then the physical part, sizes at +4 / +8) is written as
<out>/{vs,ps}_<xxh3_64 of the container>.bin: the files and names of the capture (app/src/fnc/fnc_shader_dump.cpp,
Renut's capture dir), which XenosRecomp and tools/deko3d_*.py take as they are.

Checked on 2026-11-28 against the 1,103 containers captured over boot, menus, intro and fights: all 1,103 found
byte for byte, among 1,811 in the archives. The output is game data: it stays on the player's computer.

  python tools/fnc_extract_shaders.py --game <extracted game folder> --out <folder> [--verify <capture folder>]
"""

import argparse
import ctypes
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
MSPACK = ROOT / "sdk/thirdparty/libmspack/libmspack/mspack"
LZX_SOURCE = ROOT / "tools/lzxdec/lzxdec.c"
LZX_WINDOW_BITS = 17  # XMemCompress's default 128 KB window
CONTAINER = re.compile(rb"\x10\x2a\x11[\x00\x01]")


def build_lzx(out_dir, clang=None):
    """Builds tools/lzxdec as a shared library with the host clang (once) and loads it."""
    lib = out_dir / ("lzxdec.dll" if os.name == "nt" else "lzxdec.so")
    sources = (LZX_SOURCE, MSPACK / "lzxd.c")
    if not lib.is_file() or any(src.stat().st_mtime > lib.stat().st_mtime for src in sources):
        clang = clang or shutil.which("clang") or shutil.which("clang.exe")
        if not clang:
            raise RuntimeError("clang is needed to build the LZX decoder (tools/lzxdec)")
        out_dir.mkdir(parents=True, exist_ok=True)
        subprocess.run([clang, "-O2", "-shared", "-w", f"-I{MSPACK}", "-o", str(lib), *map(str, sources)], check=True)
    dll = ctypes.CDLL(str(lib))
    dll.fnc_lzx_decode.argtypes = (ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int)
    dll.fnc_lzx_decode.restype = ctypes.c_int
    return dll


def strip_frames(body):
    """XMemCompress frames: a 2-byte compressed size (a full 32 KB frame), or 0xFF + uncompressed + compressed sizes."""
    out = bytearray()
    p = 0
    while p + 2 < len(body):
        if body[p] == 0xFF:
            size = struct.unpack_from(">H", body, p + 3)[0]
            p += 5
        else:
            size = struct.unpack_from(">H", body, p)[0]
            p += 2
        if size == 0:
            break
        out += body[p:p + size]
        p += size
    return bytes(out)


def chunklzx(data, lzx):
    """An EB entry's bytes: a "chunklzx" entry decompressed, anything else as it is. None if it does not decode."""
    if data[:8] != b"chunklzx":
        return data
    _, size, chunk_size, chunks, _ = struct.unpack_from(">5I", data, 8)
    out = bytearray()
    p = 0x28  # each chunk: its size (with the type word) and type, then its data at a 16-byte boundary
    for _ in range(chunks):
        stored, kind = struct.unpack_from(">II", data, p)
        body = data[p + 8:p + 4 + stored]
        want = min(chunk_size, size - len(out))
        if kind == 3:
            raw = strip_frames(body)
            buf = ctypes.create_string_buffer(want)
            if lzx.fnc_lzx_decode(raw, len(raw), buf, want, LZX_WINDOW_BITS) != 0:
                return None
            out += buf.raw
        elif kind in (0, 4):
            out += body[:want]
        else:
            return None
        p = (p + 4 + stored + 15) // 16 * 16 + 8
    return bytes(out)


def eb_entries(path):
    """The entries of an EA "EB" v3 archive: (offset, size) from its 16-byte table (offset in 16-byte units)."""
    with open(path, "rb") as f:
        head = f.read(0x30)
        if head[:2] != b"EB":
            return []
        count = struct.unpack_from(">I", head, 4)[0]
        table = f.read(16 * count)
    return [(struct.unpack_from(">I", table, 16 * i)[0] * 16, struct.unpack_from(">I", table, 16 * i + 8)[0])
            for i in range(count)]


def containers(blob):
    """Every valid Xenos shader container in blob: (kind, bytes). The size limits of fnc_shader_dump.cpp's check."""
    for m in CONTAINER.finditer(blob):
        start = m.start()
        if start + 12 > len(blob):
            continue
        virt, phys = struct.unpack_from(">II", blob, start + 4)
        if virt < 0x24 or virt >= 0x10000 or phys == 0 or phys >= 0x100000 or start + virt + phys > len(blob):
            continue
        yield ("vs" if blob[start + 3] == 1 else "ps"), blob[start:start + virt + phys]


def extract(game, out, lzx, log=print):
    import xxhash
    out.mkdir(parents=True, exist_ok=True)
    written = seen = failed = 0
    names = set()
    for big in sorted((game / "databigs").rglob("*.big")):
        with open(big, "rb") as f:
            for offset, size in eb_entries(big):
                f.seek(offset)
                data = chunklzx(f.read(size), lzx)
                if data is None:
                    failed += 1
                    continue
                for kind, blob in containers(data):
                    seen += 1
                    name = f"{kind}_{xxhash.xxh3_64_hexdigest(blob)}.bin"
                    if name in names:
                        continue
                    names.add(name)
                    target = out / name
                    if not target.is_file():
                        target.write_bytes(blob)
                        written += 1
        log(f"{big.name}: {len(names)} shaders so far")
    vs = sum(1 for n in names if n.startswith("vs_"))
    log(f"{len(names)} shaders ({vs} vertex, {len(names) - vs} pixel) from {seen} containers; "
        f"{written} new files; {failed} archive entries did not decode")
    return names


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", required=True, type=Path, help="the extracted game folder (default.xex, databigs)")
    parser.add_argument("--out", required=True, type=Path, help="where the vs_/ps_*.bin files go")
    parser.add_argument("--verify", type=Path, help="a capture folder: every shader in it must be extracted too")
    parser.add_argument("--clang", help="the clang that builds the LZX decoder (default: the one on PATH)")
    args = parser.parse_args()
    lzx = build_lzx(ROOT / "out/lzxdec", args.clang)
    names = extract(args.game.resolve(), args.out.resolve(), lzx)
    if args.verify:
        captured = {p.name for p in args.verify.glob("*.bin")}
        missing = sorted(captured - names)
        print(f"verify: {len(captured) - len(missing)} of {len(captured)} captured shaders extracted")
        if missing:
            print("missing: " + ", ".join(missing[:20]))
            sys.exit(1)


if __name__ == "__main__":
    main()
