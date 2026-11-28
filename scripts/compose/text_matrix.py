#!/usr/bin/env python3
"""E26 text matrix: burned-in texts through the real export (exportVideo,
exportVideoFrame) and the preview, checked independently with ffprobe / ffmpeg.

  cases  <dir>                     write <dir>/request.json (the example app's
                                   Composition screen / matrix runner),
                                   <dir>/preview_request.json (the preview bench)
                                   and, for the macOS host runner
                                   (export_matrix_host), <dir>/cases.txt with
                                   <dir>/texts/<case>.json
  verify <dir> <outdir> [--preview <preview result.json>]
                                   check the exports in <outdir> (the pulled
                                   `g5-matrix/out`): frame count, the box, the
                                   word highlight by time, stroke / emoji /
                                   right-to-left ink, and outside the windows
                                   the picture equals the export without texts;
                                   with --preview the preview's PSNR against
                                   the export's still

The texts mirror the Composition screen's presets (`compositionPresets.ts`).
Pure standard library: frames come from ffmpeg as raw RGB.
"""
import json
import os
import subprocess
import sys

F = 1_000_000 // 30
CLIP = "h264_720p_5s_b.mp4"
W, H = 1280, 720

WORDS = ["Every", "spoken", "word", "lights", "up", "in", "turn"]

CAPTIONS_BOX = [{
    "text": "Captions can sit on a rounded box that wraps with the text",
    "fromUs": 300_000, "toUs": 2_700_000,
    "style": {"size": 0.055, "weight": 700, "color": "#ffffff",
              "box": {"color": "#0000009e", "padding": 0.45, "radius": 0.3}},
    "position": {"x": 0.5, "y": 0.86}, "maxWidth": 0.8,
}]
WORD_HIGHLIGHT = [{
    "text": " ".join(WORDS), "fromUs": 200_000, "toUs": 3_000_000,
    "style": {"size": 0.06, "weight": 700, "color": "#ffffff",
              "shadow": {"dy": 0.05, "blur": 0.05, "color": "#000000d9"}},
    "position": {"x": 0.5, "y": 0.8}, "maxWidth": 0.7,
    "words": [{"fromUs": 200_000 + i * 400_000, "toUs": 200_000 + (i + 1) * 400_000}
              for i in range(len(WORDS))],
    "highlight": {"color": "#0a0a0a", "box": {"color": "#30d158", "padding": 0.12, "radius": 0.2}},
}]
# Explicit UTF-16 ranges: three phrases, not one entry per whitespace-separated word.
_TEXT = " ".join(WORDS)
PHRASES = [(0, len("Every spoken")), (len("Every spoken "), len("Every spoken word lights")),
           (len("Every spoken word lights "), len(_TEXT))]
PHRASE_US = [(200_000, 1_200_000), (1_200_000, 2_200_000), (2_200_000, 3_000_000)]
WORD_RANGES = [dict(WORD_HIGHLIGHT[0], words=[
    {"fromUs": a, "toUs": b, "utf16Start": x, "utf16End": y}
    for (a, b), (x, y) in zip(PHRASE_US, PHRASES)])]
TEXT_STROKE = [
    {"text": "Stroked title", "fromUs": 0, "toUs": 3_000_000,
     "style": {"size": 0.11, "weight": 900, "color": "#ffffff",
               "stroke": {"width": 0.09, "color": "#000000"},
               "shadow": {"dy": 0.06, "blur": 0.04, "color": "#000000a6"}},
     "position": {"x": 0.5, "y": 0.45}},
    {"text": "Hello \U0001F600 שלום", "fromUs": 500_000, "toUs": 3_000_000,
     "style": {"size": 0.07, "weight": 700, "color": "#ffe066",
               "stroke": {"width": 0.07, "color": "#202020"}},
     "position": {"x": 0.5, "y": 0.2}},
]

SEG = [{"fromUs": 0, "toUs": 3_000_000}]


def case(name, texts, still_us):
    c = {"name": name, "clip": CLIP, "format": "mp4", "codec": "h264", "bitrate": 8_000_000,
         "segments": SEG, "audio": "none", "still": {"ptsUs": still_us}}
    if texts:
        c["texts"] = texts
    return c


def make_cases(d):
    os.makedirs(d, exist_ok=True)
    cases = [case("t_ref", None, 1_500_000), case("t_box", CAPTIONS_BOX, 1_500_000),
             case("t_word", WORD_HIGHLIGHT, 1_000_000), case("t_word_range", WORD_RANGES, 1_000_000),
             case("t_stroke", TEXT_STROKE, 1_500_000)]
    json.dump({"cases": cases}, open(os.path.join(d, "request.json"), "w"), indent=1)
    os.makedirs(os.path.join(d, "texts"), exist_ok=True)
    lines = []
    for c in cases:
        segs = ",".join(f"{s['fromUs']}:{s['toUs']}" for s in c["segments"])
        lines.append("|".join(str(x) for x in (
            c["name"], c["clip"], c["format"], c["codec"], 0, 0, -1, segs, "", "", c["audio"],
            c["still"]["ptsUs"], "gpu", c["bitrate"])))
        if c.get("texts"):
            json.dump(c["texts"], open(os.path.join(d, "texts", c["name"] + ".json"), "w"))
    open(os.path.join(d, "cases.txt"), "w").write("\n".join(lines) + "\n")
    bench = []
    for name, texts, at in (("p_box", CAPTIONS_BOX, 1_500_000), ("p_word", WORD_HIGHLIGHT, 1_000_000),
                            ("p_word_range", WORD_RANGES, 1_000_000), ("p_stroke", TEXT_STROKE, 1_500_000)):
        bench.append({"name": name, "clip": CLIP, "renderer": "compositor", "playMs": 1500,
                      "parityAtUs": at, "texts": texts})
    json.dump({"cases": bench}, open(os.path.join(d, "preview_request.json"), "w"), indent=1)
    print("wrote", d)


# --- frames -------------------------------------------------------------------

def probe_frames(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-count_frames", "-select_streams", "v:0",
                          "-show_entries", "stream=nb_read_frames,width,height", "-of", "json", path],
                         capture_output=True, check=True).stdout
    s = json.loads(out)["streams"][0]
    return int(s["nb_read_frames"]), int(s["width"]), int(s["height"])


def frame(path, index, w=W, h=H):
    """RGB bytes of output frame `index` (0-based)."""
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-vf", f"select=eq(n\\,{index})",
                          "-fps_mode", "passthrough", "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
                         capture_output=True, check=True).stdout
    if len(raw) != w * h * 3:
        raise RuntimeError(f"{path}: frame {index} has {len(raw)} bytes")
    return raw


def png_rgb(path, w=W, h=H):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
                         capture_output=True, check=True).stdout
    return raw


def diff_bbox(a, b, thresh=60, w=W, h=H):
    """Bounding box of pixels that differ by more than `thresh` in any channel, and their count."""
    x0, y0, x1, y1, n = w, h, -1, -1, 0
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            i = row + x * 3
            if (abs(a[i] - b[i]) > thresh or abs(a[i + 1] - b[i + 1]) > thresh
                    or abs(a[i + 2] - b[i + 2]) > thresh):
                n += 1
                if x < x0: x0 = x
                if x > x1: x1 = x
                if y < y0: y0 = y
                if y > y1: y1 = y
    return (x0, y0, x1, y1, n) if n else None


def count_where(img, pred, region=None, w=W, h=H):
    x0, y0, x1, y1 = region or (0, 0, w, h)
    n, sx, sy = 0, 0, 0
    xmin, xmax = w, -1
    for y in range(y0, y1):
        row = y * w * 3
        for x in range(x0, x1):
            i = row + x * 3
            if pred(img[i], img[i + 1], img[i + 2]):
                n += 1
                sx += x
                sy += y
                xmin = min(xmin, x)
                xmax = max(xmax, x)
    return n, (sx / n if n else None), (sy / n if n else None), xmin, xmax


def is_green(r, g, b):
    return g > 170 and r < 110 and b < 130 and g - r > 80


def is_white(r, g, b):
    return r > 235 and g > 235 and b > 235


def is_dark(r, g, b):
    return r < 40 and g < 40 and b < 40


def is_emoji_orange(r, g, b):
    return r > 200 and 90 < g < 190 and b < 70


# --- checks -------------------------------------------------------------------

class Report:
    def __init__(self):
        self.failed = 0

    def check(self, ok, what):
        print(("  ok   " if ok else "  FAIL ") + what)
        if not ok:
            self.failed += 1


def verify(d, outdir, preview=None):
    rep = Report()
    paths = {n: os.path.join(outdir, n + ".mp4") for n in ("t_ref", "t_box", "t_word", "t_word_range", "t_stroke")}
    for n, p in paths.items():
        print(n)
        if not os.path.exists(p):
            rep.check(False, f"{p} exists")
            continue
        frames, w, h = probe_frames(p)
        rep.check((w, h) == (W, H) and frames == 90, f"{w}x{h}, {frames} frames (want {W}x{H}, 90)")
    if rep.failed:
        return 1

    def fr(name, f):
        return frame(paths[name], f)

    print("t_box: the box and the caption")
    f_in = 45  # 1.5 s
    a, b = fr("t_box", f_in), fr("t_ref", f_in)
    bb = diff_bbox(a, b, 40)
    rep.check(bb is not None, "frame inside the window differs from the reference")
    if bb:
        cx, cy = (bb[0] + bb[2]) / 2, (bb[1] + bb[3]) / 2
        rep.check(abs(cx - 640) < 40, f"box centred horizontally (centre x {cx:.0f}, want 640)")
        rep.check(abs(cy - 0.86 * H) < 0.06 * H, f"box at y 0.86 (centre y {cy:.0f}, want {0.86 * H:.0f})")
        rep.check((bb[2] - bb[0]) <= 0.8 * W + 4, f"wrapped inside 80 % of the width (box {bb[2] - bb[0]} px)")
        rep.check((bb[3] - bb[1]) > 1.8 * 0.055 * H, f"two or more lines or a padded line (box {bb[3] - bb[1]} px high)")
        wn, *_ = count_where(a, is_white, (bb[0], bb[1], bb[2] + 1, bb[3] + 1))
        rn, *_ = count_where(b, is_white, (bb[0], bb[1], bb[2] + 1, bb[3] + 1))
        rep.check(wn - rn > 400, f"white glyph pixels inside the box ({wn} vs {rn} without text)")
    for f_out, label in ((5, "before 0.3 s"), (85, "after 2.7 s")):
        o, r = fr("t_box", f_out), fr("t_ref", f_out)
        rep.check(diff_bbox(o, r, 40) is None, f"no text {label} (frame {f_out})")

    print("t_word: the highlight follows the words")
    centres = []
    for f in range(0, 90):
        t = round(f * 1_000_000 / 30)
        k = (t - 200_000) // 400_000 if 200_000 <= t < 3_000_000 else -1
        if f not in (0, 6, 7, 12, 13, 19, 20, 27, 33, 40, 53, 66, 80, 89):
            continue
        n, cx, cy, xmin, xmax = count_where(fr("t_word", f), is_green)
        want = 0 <= k < len(WORDS)
        if want:
            rep.check(n > 300, f"frame {f} ({t / 1e6:.3f} s): word {k} '{WORDS[k]}' has its green box ({n} px)")
            centres.append((k, cx))
        else:
            rep.check(n < 40, f"frame {f} ({t / 1e6:.3f} s): no word active, no green ({n} px)")
    ks = {}
    for k, cx in centres:
        ks.setdefault(k, []).append(cx)
    order = [sum(v) / len(v) for k, v in sorted(ks.items())]
    rep.check(len(order) >= 5 and all(order[i] < order[i + 1] for i in range(len(order) - 1)),
              f"the box moves right word by word: {[round(c) for c in order]}")
    # The box stays on the same word between its first and last frame.
    f1, f2 = 8, 12
    c1, c2 = count_where(fr("t_word", f1), is_green)[1], count_where(fr("t_word", f2), is_green)[1]
    rep.check(c1 is not None and c2 is not None and abs(c1 - c2) < 2, f"one word, one place (frames {f1} and {f2})")

    print("t_word_range: the highlight follows explicit utf16Start / utf16End ranges")
    seen = []
    for f in (3, 10, 25, 40, 50, 66, 80, 89):
        t = round(f * 1_000_000 / 30)
        k = next((i for i, (a, b) in enumerate(PHRASE_US) if a <= t < b), -1)
        n, cx, cy, xmin, xmax = count_where(fr("t_word_range", f), is_green)
        if k >= 0:
            rep.check(n > 300, f"frame {f} ({t / 1e6:.3f} s): phrase {k} has its green box ({n} px)")
            seen.append((k, cx, xmax - xmin))
        else:
            rep.check(n < 40, f"frame {f} ({t / 1e6:.3f} s): no phrase active, no green ({n} px)")
    by = {}
    for k, cx, w in seen:
        by.setdefault(k, []).append((cx, w))
    order = [sum(c for c, _ in v) / len(v) for k, v in sorted(by.items())]
    rep.check(len(order) == 3 and order[0] < order[1] < order[2], f"the box moves right phrase by phrase: {[round(c) for c in order]}")
    widths = [max(w for _, w in v) for k, v in sorted(by.items())]
    rep.check(len(widths) == 3 and min(widths) > 100, f"each box spans a phrase, not a word: widths {widths}")

    print("t_stroke: stroke, shadow, emoji, right-to-left")
    a, b = fr("t_stroke", 45), fr("t_ref", 45)
    title = (0, int(0.3 * H), W, int(0.6 * H))
    wn, wx, wy, wxmin, wxmax = count_where(a, is_white, title)
    dn, *_ = count_where(a, is_dark, title)
    dr, *_ = count_where(b, is_dark, title)
    rep.check(wn > 1500, f"white title pixels ({wn})")
    rep.check(dn - dr > 1500, f"dark outline and shadow pixels added ({dn} vs {dr} in the reference)")
    rep.check(wx is not None and abs(wx - 640) < 40 and abs(wy - 0.45 * H) < 0.08 * H,
              f"title centred at (640, {0.45 * H:.0f}): ({wx and round(wx)}, {wy and round(wy)})")
    second = (0, int(0.1 * H), W, int(0.3 * H))
    yn, yx, yy, yxmin, yxmax = count_where(a, lambda r, g, b_: r > 235 and g > 200 and 60 < b_ < 140, second)
    en, *_ = count_where(a, is_emoji_orange, second)
    rep.check(yn > 600, f"second text ink in its colour ({yn})")
    rep.check(en > 80, f"the emoji keeps its own colours ({en} orange pixels)")
    if yn:
        mid = (yxmin + yxmax) / 2
        right, *_ = count_where(a, lambda r, g, b_: r > 235 and g > 200 and 60 < b_ < 140, (int(mid), second[1], second[2], second[3]))
        rep.check(right > 150, f"the Hebrew word is on the right of the emoji ({right} px right of the middle)")

    print("stills match the video frames")
    for name, f, t in (("t_box", 45, 1_500_000), ("t_word", 30, 1_000_000), ("t_word_range", 30, 1_000_000), ("t_stroke", 45, 1_500_000)):
        still = next((p for p in (os.path.join(outdir, name + ".still.png"),
                                  os.path.join(outdir, name + ".still.ppm")) if os.path.exists(p)), None)
        if still is None:
            rep.check(False, f"{name}.still.png / .ppm exists")
            continue
        s = png_rgb(still)
        v = fr(name, f)
        # The video went through the encoder: compare a coarse pixel count of text ink.
        sw, _, _, _, _ = count_where(s, is_white)
        vw, _, _, _, _ = count_where(v, is_white)
        rep.check(abs(sw - vw) < 0.2 * max(sw, vw, 1) + 200, f"{name}: still and video frame show the same text ({sw} vs {vw} white px)")

    if preview:
        print("preview against export")
        res = json.load(open(preview))
        for r in res.get("results", []):
            if not r["name"].startswith("p_"):
                continue
            p = r.get("parity")
            rep.check(r.get("ok") and p is not None and p["psnrDb"] >= 40,
                      f"{r['name']}: PSNR {p and round(p['psnrDb'], 2)} dB, max error {p and p['maxError']}")
    print("FAILED" if rep.failed else "ALL OK", rep.failed)
    return 1 if rep.failed else 0


def main(argv):
    if len(argv) >= 3 and argv[1] == "cases":
        make_cases(argv[2])
        return 0
    if len(argv) >= 4 and argv[1] == "verify":
        pv = argv[argv.index("--preview") + 1] if "--preview" in argv else None
        return verify(argv[2], argv[3], pv)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
