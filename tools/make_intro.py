"""Builds app/intro/intro.fnxi, the studio intro the game plays before its own logos (app/src/fnc/fnc_intro.cpp).

    python tools/make_intro.py --video intro.mp4 --song song.mp3 --fonts <folder with the title's fonts>

The video gets the title of app/intro/title.ass burned in and becomes 960x540 frames at its own frame rate, up to
--fade-start, where the game fades the last frame to black itself. Frames are stored in YUV 4:2:0 (BT.601, limited
range) as the change from the frame before, each frame compressed with zstd. A light temporal denoise first keeps
the source's grain from changing every sample of every frame. --threshold > 0 skips smaller changes (a smaller file),
but on the dark background even 2 or 3 levels left behind show as rings and ghost boxes: the default is exact. The song is normalised to --loudness LUFS (the game's own audio is
about -26 LUFS on average and -21 at its loudest; a mastered song is near -14) and fades out over its last
--song-fade seconds; it is stored as 48 kHz stereo 16-bit PCM, compressed with zstd.

Needs ffmpeg (with libass) on PATH and the Python packages numpy and zstandard. Only for changing the intro: the
finished file is in the repository and the game build embeds it.

File layout (little-endian): the header below, then a u32 compressed size per frame, the frames, then the song.
"""

import argparse
import json
from pathlib import Path
import re
import struct
import subprocess

import numpy as np
import zstandard

ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 960, 540
HEADER = struct.Struct("<4s11I")  # magic, version, width, height, frames, fps, fade_start_ms, fade_ms,
#                                   audio_rate, audio_frames, audio_bytes, end_ms


def ffmpeg(*args, capture=False):
    return subprocess.run(["ffmpeg", "-hide_banner", "-v", "error", *map(str, args)], check=True,
                          capture_output=capture)


def video_frames(video, title, fonts, fps):
    def escaped(path):  # a filter argument: forward slashes, the drive's ':' escaped, quoted
        return "'" + Path(path).resolve().as_posix().replace(":", "\\:") + "'"

    chain = (f"fps={fps},hqdn3d=0:0:6:6,ass=filename={escaped(title)}:fontsdir={escaped(fonts)},"
             f"scale={WIDTH}:{HEIGHT}:flags=lanczos:out_color_matrix=bt601:out_range=tv,format=yuv420p")
    raw = ffmpeg("-i", video, "-vf", chain, "-f", "rawvideo", "-", capture=True).stdout
    size = WIDTH * HEIGHT * 3 // 2
    return np.frombuffer(raw, dtype=np.uint8).reshape(-1, size)


def encode_frames(frames, threshold):
    compressor = zstandard.ZstdCompressor(level=19)
    decoded = np.zeros(frames.shape[1], np.int16)
    chunks = []
    for frame in frames.astype(np.int16):
        diff = frame - decoded
        residual = np.where(np.abs(diff) > threshold, diff, 0)
        decoded += residual
        chunks.append(compressor.compress((residual & 0xFF).astype(np.uint8).tobytes()))
    return chunks


def song_pcm(song, loudness, fade):
    measured = subprocess.run(["ffmpeg", "-hide_banner", "-i", str(song), "-af", "loudnorm=print_format=json", "-f",
                               "null", "-"], check=True, capture_output=True).stderr
    stats = json.loads(re.search(rb"\{[^{}]*\}", measured).group(0))
    gain = loudness - float(stats["input_i"])
    duration = float(subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of",
                                     "csv=p=0", str(song)], check=True, capture_output=True, text=True).stdout)
    chain = f"volume={gain:.2f}dB,afade=t=out:st={max(0.0, duration - fade):.3f}:d={fade:.3f}"
    pcm = ffmpeg("-i", song, "-af", chain, "-ar", 48000, "-ac", 2, "-f", "s16le", "-", capture=True).stdout
    samples = np.frombuffer(pcm, dtype="<i2")
    peak = 20 * np.log10(max(1, int(np.abs(samples.astype(np.int32)).max())) / 32768)
    print(f"song: {duration:.2f} s, {float(stats['input_i']):.1f} LUFS -> {loudness:.1f} LUFS "
          f"({gain:+.1f} dB), peak {peak:.1f} dBFS")
    return pcm


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--video", required=True, type=Path)
    parser.add_argument("--song", required=True, type=Path)
    parser.add_argument("--fonts", required=True, type=Path, help="folder with the fonts title.ass names")
    parser.add_argument("--title", type=Path, default=ROOT / "app/intro/title.ass")
    parser.add_argument("--out", type=Path, default=ROOT / "app/intro/intro.fnxi")
    parser.add_argument("--fps", type=int, default=30)
    parser.add_argument("--fade-start", type=float, default=6.2, help="seconds: the game fades to black from here")
    parser.add_argument("--fade", type=float, default=0.7, help="seconds the fade to black takes")
    parser.add_argument("--hold", type=float, default=1.5,
                        help="seconds the last frame (the finished logo and its text) stays before the fade")
    parser.add_argument("--threshold", type=int, default=0)
    parser.add_argument("--loudness", type=float, default=-22.0, help="the song's loudness, LUFS")
    parser.add_argument("--song-fade", type=float, default=0.6)
    args = parser.parse_args()

    frames = video_frames(args.video, args.title, args.fonts, args.fps)
    frames = frames[:int(round(args.fade_start * args.fps)) + 1]
    # The finished logo stays on screen a while (time to read the text); repeated frames cost nothing (no change).
    frames = np.concatenate([frames, np.repeat(frames[-1:], int(round(args.hold * args.fps)), axis=0)])
    fade_start = args.fade_start + args.hold
    chunks = encode_frames(frames, args.threshold)
    pcm = song_pcm(args.song, args.loudness, args.song_fade)
    audio = zstandard.ZstdCompressor(level=19).compress(pcm)
    audio_frames = len(pcm) // 4
    end_ms = max(int((fade_start + args.fade) * 1000), audio_frames * 1000 // 48000)
    header = HEADER.pack(b"FNXI", 1, WIDTH, HEIGHT, len(chunks), args.fps, int(fade_start * 1000),
                         int(args.fade * 1000), 48000, audio_frames, len(audio), end_ms)
    with args.out.open("wb") as out:
        out.write(header)
        out.write(struct.pack(f"<{len(chunks)}I", *map(len, chunks)))
        for chunk in chunks:
            out.write(chunk)
        out.write(audio)
    video_bytes = sum(map(len, chunks))
    print(f"{args.out}: {len(chunks)} frames {WIDTH}x{HEIGHT} at {args.fps} fps ({video_bytes / 1e6:.2f} MB), "
          f"song {audio_frames / 48000:.2f} s ({len(audio) / 1e6:.2f} MB), {end_ms} ms in all")


if __name__ == "__main__":
    main()
