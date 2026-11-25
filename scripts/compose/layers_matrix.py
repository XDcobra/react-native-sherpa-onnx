#!/usr/bin/env python3
"""E24 layers on a device, checked independently with ffprobe / ffmpeg.

  layers_matrix.py clips <dir>      the clips and images (flat colours of known
                                    luma and tone; 720p test patterns for S6)
  layers_matrix.py cases <dir>      <dir>/request.json for the Composition
                                    screen's export matrix (g5-matrix/)
  layers_matrix.py verify <dir> <result.json> --out <pulled out/>

Every picture is checked by its luma at known places of chosen frames (the
clips are flat, so a place is the layer's or the clip's colour), the frame
count and size by ffprobe, the layer sound by its tones (Goertzel), the EXIF
stills by the colour of each corner, S6 by the export time against the clip
alone, the decoder budget by its error. Pure Python, ffmpeg on PATH.
"""
import json
import math
import os
import shutil
import struct
import subprocess
import sys

W, H = 1280, 720
# The flat colours as ffmpeg's `format=gray` gives them back (luma scaled to
# full range: about the sRGB value of a grey); the EXIF corners are pure
# colours, whose luma depends on the matrix the export tags (601 or 709).
DARK, BRIGHT, MID, DARK2 = 32, 224, 128, 64
RED, GREEN, BLUE, WHITE = 65, 165, 25, 255
EXIF = {  # displayed corners: top-left, top-right, bottom-left, bottom-right; portrait?
    1: ("RGBW", False), 2: ("GRWB", False), 3: ("WBGR", False), 4: ("BWRG", False),
    5: ("RBGW", True), 6: ("BRWG", True), 7: ("WGBR", True), 8: ("GWRB", True),
}
CORNER = {"R": RED, "G": GREEN, "B": BLUE, "W": WHITE}


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, capture_output=True, **kw)


def clips(d):
    os.makedirs(d, exist_ok=True)
    flat = [("lm_dark.mp4", "0x202020", 30, 440), ("lm_bright.mp4", "0xe0e0e0", 24, 880),
            ("lm_mid.mp4", "0x808080", 60, 0), ("lm_dark2.mp4", "0x404040", 30, 0)]
    for name, colour, fps, tone in flat:
        cmd = ["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi",
               "-i", f"color=c={colour}:s={W}x{H}:r={fps}:d=4"]
        if tone:
            cmd += ["-f", "lavfi", "-i", f"sine=frequency={tone}:sample_rate=48000:duration=4",
                    "-filter:a", "volume=0.6", "-c:a", "aac", "-ac", "1", "-b:a", "64k"]
        cmd += ["-c:v", "libx264", "-preset", "veryfast", "-crf", "12", "-g", str(fps), "-bf", "0",
                "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709",
                "-color_trc", "bt709", "-movflags", "+faststart", "-shortest",
                os.path.join(d, name)]
        run(cmd)
    # S6: 720p test patterns (real decode work), 10 s, B-frames.
    for i, name in enumerate(["perf_main.mp4", "perf_a.mp4", "perf_b.mp4", "perf_c.mp4"]):
        cmd = ["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi",
               "-i", f"testsrc2=size={W}x{H}:rate=30:duration=10,hue=h={i * 70}"]
        if i == 0:
            cmd += ["-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=10",
                    "-c:a", "aac", "-b:a", "96k"]
        cmd += ["-c:v", "libx264", "-preset", "veryfast", "-profile:v", "high", "-g", "30",
                "-bf", "2", "-b:v", "4M", "-pix_fmt", "yuv420p", "-movflags", "+faststart",
                "-shortest", os.path.join(d, name)]
        run(cmd)
    run(["magick", "-size", "64x64", "xc:white", os.path.join(d, "white.png")])
    fx = os.path.join(os.path.dirname(__file__), "..", "..", "test", "fixtures", "layers")
    for n in range(1, 9):
        shutil.copy(os.path.join(fx, f"exif_orient{n}_32x24.jpg"), d)
    print("clips in", d)


def L(source, from_us, to_us, cx, cy, w, **extra):
    l = {"source": source, "fromUs": from_us, "toUs": to_us, "box": {"cx": cx, "cy": cy, "w": w}}
    l.update(extra)
    return l


def base(name, clip, **extra):
    c = {"name": name, "clip": clip, "format": "mp4", "codec": "h264", "audio": "none"}
    c.update(extra)
    return c


def all_cases():
    v = lambda n: {"video": n}
    img = lambda n: {"image": n}
    tile = {"x": 0.25, "y": 0.0, "w": 0.5, "h": 1.0}  # a 640x720 tile of a 16:9 picture
    cs = [
        base("facecam_circle", "lm_dark.mp4", toUs=3_000_000,
             layers=[L(v("lm_bright.mp4"), 0, 3_000_000, 0.8, 0.25, 0.25, shape="circle",
                       border={"width": 0.02, "color": "#000000"})]),
        base("side_by_side", "lm_dark.mp4", segments=[{"blankUs": 3_000_000}],
             layers=[L(v("lm_dark.mp4"), 0, 3_000_000, 0.25, 0.5, 0.5, sourceRect=tile),
                     L(v("lm_bright.mp4"), 0, 3_000_000, 0.75, 0.5, 0.5, sourceRect=tile)]),
        base("grid4", "lm_dark.mp4", segments=[{"blankUs": 3_000_000}],
             layers=[L(v("lm_dark.mp4"), 0, 3_000_000, 0.25, 0.25, 0.5),
                     L(v("lm_bright.mp4"), 0, 3_000_000, 0.75, 0.25, 0.5),
                     L(v("lm_mid.mp4"), 0, 3_000_000, 0.25, 0.75, 0.5),
                     L(v("lm_dark2.mp4"), 0, 3_000_000, 0.75, 0.75, 0.5)]),
        base("image_opacity", "lm_dark.mp4", toUs=2_000_000,
             layers=[L(img("white.png"), 0, 2_000_000, 0.5, 0.5, 0.5, opacity=0.5)]),
        base("two_videos", "lm_dark.mp4",
             segments=[{"fromUs": 0, "toUs": 2_000_000},
                       {"fromUs": 0, "toUs": 2_000_000, "source": v("lm_bright.mp4")}]),
        base("layer_sound", "lm_dark.mp4", audio="track", toUs=3_000_000,
             layers=[L(v("lm_bright.mp4"), 1_000_000, 2_500_000, 0.5, 0.5, 0.3, volume=0.5)]),
        base("s6_single", "perf_main.mp4", audio="track"),
        base("s6_3layers", "perf_main.mp4", audio="track",
             layers=[L(v("perf_a.mp4"), 0, 10_000_000, 0.2, 0.25, 0.3, shape="round",
                       cornerRadius=0.2),
                     L(v("perf_b.mp4"), 0, 10_000_000, 0.8, 0.25, 0.3, shape="circle"),
                     L(v("perf_c.mp4"), 0, 10_000_000, 0.5, 0.75, 0.3, rotation=8,
                       border={"width": 0.01, "color": "#ffffff"})]),
        base("budget_over", "perf_main.mp4", toUs=1_000_000,
             # 25 videos: over what a phone or the simulator runs at once.
             layers=[L(v("perf_a.mp4"), 0, 1_000_000, 0.1 + 0.08 * (i % 12), 0.3 + 0.4 * (i // 12), 0.1)
                     for i in range(24)]),
    ]
    for n in range(1, 9):
        cs.append(base(f"exif{n}", "lm_dark.mp4", toUs=1_000_000,
                       layers=[L(img(f"exif_orient{n}_32x24.jpg"), 0, 1_000_000, 0.5, 0.5, 0.2)]))
    return cs


def cases(d):
    with open(os.path.join(d, "request.json"), "w") as f:
        json.dump({"cases": all_cases()}, f, indent=1)
    print(len(all_cases()), "cases in", os.path.join(d, "request.json"))


def probe(path):
    out = run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-count_frames",
               "-show_entries", "stream=width,height,nb_read_frames", "-of", "json", path]).stdout
    s = json.loads(out)["streams"][0]
    return int(s["width"]), int(s["height"]), int(s["nb_read_frames"])


def gray(path, k, w, h):
    raw = run(["ffmpeg", "-v", "error", "-i", path, "-vf", f"select=eq(n\\,{k}),format=gray",
               "-vframes", "1", "-f", "rawvideo", "-"]).stdout
    if len(raw) < w * h:
        raise RuntimeError(f"no frame {k}")
    return raw


def at(buf, w, x, y):
    return buf[int(y) * w + int(x)]


def tone(path, hz, t0, t1):
    raw = run(["ffmpeg", "-v", "error", "-i", path, "-ac", "1", "-ar", "48000", "-f", "f32le",
               "-"]).stdout
    s = struct.unpack(f"<{len(raw) // 4}f", raw)
    a, b = int(t0 * 48000), min(len(s), int(t1 * 48000))
    re = sum(s[i] * math.cos(2 * math.pi * hz * i / 48000) for i in range(a, b))
    im = sum(s[i] * math.sin(2 * math.pi * hz * i / 48000) for i in range(a, b))
    return 2 * math.hypot(re, im) / max(1, b - a)


def verify(d, result_path, out_dir):
    res = {r["name"]: r for r in json.load(open(result_path))["results"]}
    rows, fails = [], 0

    def check(name, cond, what):
        nonlocal fails
        if not cond:
            fails += 1
            rows.append(f"FAIL {name}: {what}")

    def near(name, got, want, tol, what):
        check(name, abs(got - want) <= tol, f"{what}: luma {got}, want {want}±{tol}")

    for c in all_cases():
        n = c["name"]
        r = res.get(n)
        if r is None:
            check(n, False, "no result")
            continue
        if n == "budget_over":
            check(n, not r["ok"] and r.get("errorCode") == "VIDEO_DECODER_BUDGET_EXCEEDED",
                  f"expected VIDEO_DECODER_BUDGET_EXCEEDED, got ok={r['ok']} {r.get('errorCode')}")
            rows.append(f"ok   {n}: {r.get('errorMessage', '')[:160]}")
            continue
        if not r["ok"]:
            check(n, False, f"{r.get('errorCode')} {r.get('errorMessage')}")
            continue
        path = os.path.join(out_dir, f"{n}.mp4")
        w, h, frames = probe(path)
        check(n, (w, h) == (W, H), f"size {w}x{h}")
        rep = r.get("report") or {}
        before = fails
        if n == "facecam_circle":
            check(n, frames == 90, f"frames {frames}")
            g = gray(path, 30, w, h)
            cx, cy, rad = 0.8 * W, 0.25 * H, 0.125 * W
            near(n, at(g, w, cx, cy), BRIGHT, 10, "circle centre")
            near(n, at(g, w, 0.2 * W, 0.7 * H), DARK, 10, "clip")
            near(n, at(g, w, cx + 0.9 * rad, cy - 0.9 * rad), DARK, 10, "box corner")
            check(n, at(g, w, cx + rad - 0.02 * H * 0.5, cy) < 60, "border")
        elif n == "side_by_side":
            g = gray(path, 30, w, h)
            near(n, at(g, w, 320, 360), DARK, 10, "left")
            near(n, at(g, w, 960, 360), BRIGHT, 10, "right")
            near(n, at(g, w, 639, 360), DARK, 10, "left of the seam")
            near(n, at(g, w, 640, 360), BRIGHT, 10, "right of the seam")
        elif n == "grid4":
            g = gray(path, 30, w, h)
            for (x, y, want, what) in [(320, 180, DARK, "tl"), (960, 180, BRIGHT, "tr"),
                                       (320, 540, MID, "bl"), (960, 540, DARK2, "br")]:
                near(n, at(g, w, x, y), want, 10, what)
        elif n == "image_opacity":
            g = gray(path, 30, w, h)
            near(n, at(g, w, 640, 360), round(255 * (0.5 + 0.5 * 32 / 255)), 10, "white at 0.5")
            near(n, at(g, w, 100, 100), DARK, 10, "clip")
        elif n == "two_videos":
            check(n, frames == 60 + 48, f"frames {frames}")
            near(n, at(gray(path, 10, w, h), w, 640, 360), DARK, 10, "first video")
            near(n, at(gray(path, 80, w, h), w, 640, 360), BRIGHT, 10, "second video")
        elif n == "layer_sound":
            t440 = tone(path, 440, 0.2, 0.8)
            in880 = tone(path, 880, 1.3, 2.2)
            out880 = tone(path, 880, 0.2, 0.8)
            check(n, abs(t440 - 0.075) < 0.012, f"440 Hz {t440:.4f}")
            check(n, abs(in880 - 0.0375) < 0.008, f"880 Hz in the layer {in880:.4f}")
            check(n, out880 < 0.004, f"880 Hz before the layer {out880:.4f}")
            rows.append(f"     {n}: 440 {t440:.4f}, 880 in {in880:.4f}, out {out880:.4f}")
        elif n.startswith("exif"):
            k = int(n[4:])
            corners, portrait = EXIF[k]
            bw = 0.2 * W
            bh = bw * (32 / 24 if portrait else 24 / 32)
            g = gray(path, 15, w, h)
            pts = [(-0.35, -0.35), (0.35, -0.35), (-0.35, 0.35), (0.35, 0.35)]
            for (fx, fy), ch in zip(pts, corners):
                near(n, at(g, w, 640 + fx * bw, 360 + fy * bh), CORNER[ch], 30, f"corner {ch}")
        elif n.startswith("s6"):
            check(n, frames == 300, f"frames {frames}")
        rows.append(f"{'ok  ' if fails == before else 'FAIL'} {n}: {frames} frames, "
                    f"{r['wallMs']} ms, decoders {rep.get('decoders')}, video {rep.get('videoMs')} ms, "
                    f"decode {rep.get('decodePath')}")
    s1, s3 = res.get("s6_single"), res.get("s6_3layers")
    if s1 and s3 and s1["ok"] and s3["ok"]:
        a = s1["report"]["videoMs"]
        b = s3["report"]["videoMs"]
        rows.append(f"S6 export: clip alone {a} ms ({300 * 1000 / max(1, a):.1f} fps), with 3 x 720p layers "
                    f"{b} ms ({300 * 1000 / max(1, b):.1f} fps), {b / max(1, a):.2f}x")
    print("\n".join(rows))
    print(f"{'PASS' if fails == 0 else 'FAIL'}: {fails} failed checks")
    return 0 if fails == 0 else 1


def main(a):
    if len(a) >= 2 and a[0] == "clips":
        clips(a[1])
    elif len(a) >= 2 and a[0] == "cases":
        cases(a[1])
    elif len(a) >= 3 and a[0] == "verify":
        out = a[a.index("--out") + 1] if "--out" in a else os.path.join(os.path.dirname(a[2]), "out")
        return verify(a[1], a[2], out)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
