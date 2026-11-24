#!/usr/bin/env python3
"""Writes the fixtures of the E24 layers (test/fixtures/layers/).

test/fixtures/layers/exif_orient<N>_32x24.jpg: the same stored picture (32 x 24,
quadrants red | green over blue | white) with EXIF orientation N = 1..8 in an
APP1 segment. Displayed (orientation applied), the corners are known per N
(`compose_image_test.mm`, the device check of `layers_matrix.py`).
layer_alpha_40x20.png: red at half alpha | opaque blue, for premultiplication.

Three flat clips of known luma and tone for the layer exports (pixel probes
and the layer sound): layer_dark_160x90_30.mp4 (#202020, 30 fps, 440 Hz),
layer_bright_120x90_24.mp4 (#e0e0e0, 24 fps, 880 Hz), layer_mid_96x96_60.mp4
(#808080, 60 fps, no sound); 2 s, 2 s and 1 s, H.264 + AAC.

Needs ImageMagick (`magick`) for the base JPEG and PNG, ffmpeg with libx264
for the clips; the EXIF block is written here.
"""
import os
import struct
import subprocess
import sys


def exif_app1(orientation: int) -> bytes:
    # TIFF, little endian, one IFD with one entry: 0x0112 SHORT 1 = orientation.
    tiff = b"II" + struct.pack("<HI", 42, 8)
    ifd = struct.pack("<H", 1) + struct.pack("<HHIHH", 0x0112, 3, 1, orientation, 0)
    ifd += struct.pack("<I", 0)
    payload = b"Exif\x00\x00" + tiff + ifd
    return b"\xff\xe1" + struct.pack(">H", len(payload) + 2) + payload


def main() -> int:
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    out = os.path.join(root, "test", "fixtures", "layers")
    os.makedirs(out, exist_ok=True)
    base = os.path.join(out, "_base.jpg")
    subprocess.run(
        ["magick", "-size", "32x24", "xc:white",
         "-fill", "rgb(255,0,0)", "-draw", "rectangle 0,0 15,11",
         "-fill", "rgb(0,255,0)", "-draw", "rectangle 16,0 31,11",
         "-fill", "rgb(0,0,255)", "-draw", "rectangle 0,12 15,23",
         "-strip", "-quality", "95", base],
        check=True)
    data = open(base, "rb").read()
    os.remove(base)
    assert data[:2] == b"\xff\xd8"
    for n in range(1, 9):
        with open(os.path.join(out, f"exif_orient{n}_32x24.jpg"), "wb") as f:
            f.write(data[:2] + exif_app1(n) + data[2:])
    subprocess.run(
        ["magick", "-size", "40x20", "xc:rgba(255,0,0,0.5)",
         "-fill", "rgba(0,0,255,1)", "-draw", "rectangle 20,0 39,19",
         "-strip", os.path.join(out, "layer_alpha_40x20.png")],
        check=True)
    clips = [
        ("layer_dark_160x90_30.mp4", "0x202020", "160x90", 30, 2, 440),
        ("layer_bright_120x90_24.mp4", "0xe0e0e0", "120x90", 24, 2, 880),
        ("layer_mid_96x96_60.mp4", "0x808080", "96x96", 60, 1, 0),
    ]
    for name, colour, size, fps, secs, tone in clips:
        cmd = ["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi",
               "-i", f"color=c={colour}:s={size}:r={fps}:d={secs}"]
        if tone:
            cmd += ["-f", "lavfi", "-i",
                    f"sine=frequency={tone}:sample_rate=48000:duration={secs}",
                    "-filter:a", "volume=0.6", "-c:a", "aac", "-ac", "1", "-b:a", "64k"]
        cmd += ["-c:v", "libx264", "-preset", "veryfast", "-crf", "12", "-g", str(fps),
                "-bf", "0", "-pix_fmt", "yuv420p", "-colorspace", "bt709",
                "-color_primaries", "bt709", "-color_trc", "bt709",
                "-movflags", "+faststart", "-shortest", os.path.join(out, name)]
        subprocess.run(cmd, check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
