#!/usr/bin/env python3
"""
Render decoded Bad Apple!! 160x120 bitmaps (6,570 frames) to an MP4 video.
Bitmap format matches BH3GEI/bad-apple-cache-side-channel (after stripping the 256-slot preamble):
  6,570 frames * 300 slots/frame * 8 bytes/slot = 15,768,000 bytes.
"""
import argparse
import os
import subprocess
import numpy as np


def main():
    ap = argparse.ArgumentParser(description="Render decoded Bad Apple!! bitmaps to MP4")
    ap.add_argument("bitmap_file", help="Decoded raw payload (15,768,000 bytes for 6,570 frames)")
    ap.add_argument("output_mp4", help="Output MP4 path")
    ap.add_argument("--frames", type=int, default=6570, help="Number of frames (default: 6570)")
    ap.add_argument("--scale", type=int, default=4, help="Nearest-neighbor upscale factor (default: 4)")
    ap.add_argument("--fps", type=int, default=30, help="Frame rate (default: 30)")
    args = ap.parse_args()

    w, h, spf = 160, 120, 300
    perm = (np.arange(64) * 29) % 64

    raw = np.fromfile(args.bitmap_file, dtype="<u8")
    expected = args.frames * spf
    if len(raw) < expected:
        raise SystemExit(f"Expected at least {expected} uint64 slots, got {len(raw)}")
    raw = raw[:expected]

    bits_u8 = np.unpackbits(raw.view(np.uint8), bitorder="little").reshape(args.frames, spf, 64)
    frames = ((1 - bits_u8[:, :, perm]) * 255).reshape(args.frames, h, w)

    vw, vh = w * args.scale, h * args.scale
    cmd = [
        "ffmpeg", "-y", "-f", "rawvideo", "-vcodec", "rawvideo",
        "-s", f"{vw}x{vh}", "-pix_fmt", "gray", "-r", str(args.fps), "-i", "-",
        "-c:v", "libx264", "-preset", "fast", "-pix_fmt", "yuv420p",
        "-crf", "21", "-movflags", "+faststart", args.output_mp4,
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stderr=subprocess.DEVNULL)
    for f_i in range(args.frames):
        up = np.repeat(np.repeat(frames[f_i], args.scale, axis=0), args.scale, axis=1)
        proc.stdin.write(up.tobytes())
    proc.stdin.close()
    rc = proc.wait()
    if rc != 0:
        raise SystemExit(f"ffmpeg failed with exit code {rc}")
    print(f"Rendered {args.frames} frames -> {args.output_mp4} ({os.path.getsize(args.output_mp4)/1e6:.2f} MB)")


if __name__ == "__main__":
    main()
