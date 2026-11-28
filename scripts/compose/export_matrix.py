#!/usr/bin/env python3
"""G5 export matrix: the real export entry point (exportVideo / VideoExportSession::Run)
over codecs, containers, rotation and mirror, segments in any order, blanks,
overlays, maxSide, text tracks, sound and short / long clips. One case list
drives every target:

  clips  <dir>            make the input clips (rotation / mirror variants, an
                          overlay PNG) next to copies of the repo fixtures
  cases  <dir> [--extra]  write <dir>/cases.txt (host runner), <dir>/request.json
                          (the example app's Composition screen) and
                          <dir>/manifest.json (what verify expects)
  verify <dir> <results.json> [--out <outdir>] [--manifest <manifest.json>]
                          check every output independently with ffprobe / ffmpeg:
                          frame count, pts, per-frame content (the expected
                          source frame or black, nearest among its neighbours),
                          the full colour description (VUI and container),
                          sound and text tracks; prints one line per case

The expected frames follow the export's rules (the midpoint rule per piece,
blanks as whole frames on the output fps grid, pieces back to back from 0).
"""
import json
import math
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FIX = os.path.join(ROOT, "test", "fixtures", "videobuffer")
F = 1_000_000 // 30  # 33333 us, the clips' frame duration


def run(cmd):
    return subprocess.run(cmd, check=True, capture_output=True).stdout


# --- clips --------------------------------------------------------------------

ROTATIONS = [(0, False), (90, False), (180, False), (270, False),
             (0, True), (90, True), (180, True), (270, True)]


def rot_name(r, m):
    return f"rot{r}{'m' if m else ''}.mp4"


def make_clips(d):
    os.makedirs(d, exist_ok=True)
    for f in ("h264_720p_5s_b.mp4", "av_h264_aac.mp4", "hevc_basic.mp4", "colour_untagged.mp4",
              "mkv_h264_bf_3s.mkv"):
        shutil.copy(os.path.join(FIX, f), d)
    src = os.path.join(FIX, "h264_720p_5s_b.mp4")
    base = os.path.join(d, "rot_base.mp4")
    run(["ffmpeg", "-v", "error", "-y", "-i", src, "-t", "1", "-vf", "scale=320:180",
         "-c:v", "libx264", "-bf", "2", "-g", "15", "-pix_fmt", "yuv420p", "-an", base])
    for r, m in ROTATIONS:
        # The display matrix: rotation (counter-clockwise, as players apply
        # it) and a horizontal flip; the pixels stay as coded.
        args = ["ffmpeg", "-v", "error", "-y", "-display_rotation", str(r)]
        if m:
            args += ["-display_hflip"]
        args += ["-i", base, "-c", "copy", os.path.join(d, rot_name(r, m))]
        run(args)
    os.unlink(base)
    # A half-transparent overlay: an opaque white box with a transparent hole.
    run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
         "color=c=white@1.0:s=64x64,format=rgba,drawbox=x=16:y=16:w=32:h=32:color=black@0.0:t=fill",
         "-frames:v", "1", os.path.join(d, "overlay.png")])
    print("clips in", d)


# --- cases --------------------------------------------------------------------

def seg(a, b):
    return {"fromUs": a * F, "toUs": b * F}


def blank(n):
    return {"blankUs": n * F}


def cases(extra):
    c = []
    clip = "h264_720p_5s_b.mp4"
    for codec, fmt in (("h264", "mp4"), ("hevc", "mp4"), ("hevc", "mov"), ("vp9", "webm"),
                       ("h264", "mkv")):
        c.append({"name": f"{codec}_{fmt}_full", "clip": clip, "format": fmt, "codec": codec,
                  "maxSide": 640})
    for n in (1, 2, 3, 10):
        for codec in ("h264", "hevc"):
            c.append({"name": f"{codec}_{n}f", "clip": clip, "format": "mp4", "codec": codec,
                      "fromUs": 40 * F, "toUs": (40 + n) * F})
    for r, m in ROTATIONS:
        c.append({"name": f"rot{r}{'m' if m else ''}", "clip": rot_name(r, m), "format": "mp4",
                  "codec": "h264"})
    c.append({"name": "rot90_maxside", "clip": rot_name(90, False), "format": "mp4",
              "codec": "h264", "maxSide": 120})
    c.append({"name": "segments_any_order", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640, "segments": [seg(100, 120), seg(10, 25), seg(15, 20), seg(60, 61)]})
    c.append({"name": "segments_blanks", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640,
              "segments": [blank(5), seg(30, 45), blank(3), seg(0, 10), blank(1)]})
    c.append({"name": "long_blank_first", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 320, "segments": [blank(150), seg(0, 10)]})
    c.append({"name": "blank_only", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 320, "segments": [blank(12)]})
    c.append({"name": "overlay", "clip": clip, "format": "mp4", "codec": "h264", "maxSide": 640,
              "segments": [seg(0, 30), blank(10), seg(50, 70)],
              "overlays": [{"image": "overlay.png", "fromUs": 20 * F, "toUs": 45 * F,
                            "x": 0.5, "y": 0.5, "w": 0.4, "h": 0.4, "opacity": 1}]})
    c.append({"name": "audio_track", "clip": "av_h264_aac.mp4", "format": "mp4", "codec": "h264",
              "audio": "track", "segments": [seg(30, 60), blank(15), seg(0, 30)]})
    for fmt, tcodec in (("mp4", "mov_text"), ("mkv", "subrip"), ("mkv", "webvtt"), ("webm", "webvtt")):
        c.append({"name": f"text_{fmt}_{tcodec}", "clip": clip, "format": fmt,
                  "codec": "vp9" if fmt == "webm" else "h264", "maxSide": 320,
                  "toUs": 60 * F,
                  "textTracks": [{"language": "eng", "codec": tcodec,
                                  "cues": [{"fromUs": 0, "toUs": 1_000_000, "text": "one"},
                                           {"fromUs": 1_000_000, "toUs": 2_000_000, "text": "two"}]}]})
    c.append({"name": "hevc_source", "clip": "hevc_basic.mp4", "format": "mp4", "codec": "h264"})
    c.append({"name": "untagged_source", "clip": "colour_untagged.mp4", "format": "mp4",
              "codec": "h264"})
    c.append({"name": "mkv_bframes", "clip": "mkv_h264_bf_3s.mkv", "format": "mkv", "codec": "hevc"})
    c.append({"name": "long_h264", "clip": clip, "format": "mp4", "codec": "h264",
              "segments": [seg(0, 150), seg(0, 150), seg(0, 150)]})
    c.append({"name": "still_segments", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640, "segments": [seg(100, 120), blank(5), seg(10, 25)],
              "still": {"ptsUs": 22 * F + F // 2}})
    if extra:
        for size in ("1080", "4k"):
            for codec in ("h264", "hevc"):
                c.append({"name": f"tp_{size}_{codec}", "clip": f"id{size}_{codec}_bf.mp4",
                          "format": "mp4", "codec": codec, "throughput": True,
                          "bitrate": 12_000_000 if size == "1080" else 40_000_000})
    return c


BLUE = "0x1d4ed8"  # the colour background of the canvas cases (sRGB #1d4ed8)


def canvas_cases():
    """E23: every canvas preset, fit and background on the rotated clips (a
    landscape clip and the rotation variants of it), sizes checked against
    `getExportOutputSize` and an independent ffmpeg rendering of the picture."""
    c = []
    clip = "h264_720p_5s_b.mp4"
    presets = {"9x16": (1080, 1920), "1x1": (1080, 1080), "4x5": (1080, 1350), "16x9": (1920, 1080)}
    seg5 = [seg(10, 14)]
    for name, (w, h) in presets.items():
        for fit in ("fill", "fit"):
            bgs = ("colour",) if fit == "fill" else ("colour", "blur")
            for bg in bgs:
                canvas = {"width": w, "height": h,
                          "background": {"blur": {"radius": 40 / 1080}} if bg == "blur"
                          else {"color": "#1d4ed8"}}
                c.append({"name": f"cv_{name}_{fit}_{bg}", "clip": clip, "format": "mp4",
                          "codec": "h264", "maxSide": 720, "segments": seg5, "fit": fit,
                          "canvas": canvas})
    for r, m in ROTATIONS:
        for fit in ("fill", "fit"):
            c.append({"name": f"cv_rot{r}{'m' if m else ''}_{fit}", "clip": rot_name(r, m),
                      "format": "mp4", "codec": "h264", "fit": fit,
                      "canvas": {"width": 1080, "height": 1920,
                                 "background": {"blur": {"radius": 24 / 1080}} if fit == "fit"
                                 else {"color": "#1d4ed8"}}, "maxSide": 640})
    c.append({"name": "cv_crop_fit", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640, "segments": [seg(0, 6)], "fit": "fit",
              "crop": {"x": 0.3, "y": 0.6, "zoom": 2},
              "canvas": {"width": 1080, "height": 1350, "background": {"color": "#1d4ed8"}}})
    c.append({"name": "cv_crop_fill", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640, "segments": [seg(0, 6)], "fit": "fill",
              "crop": {"x": 0.25, "y": 0.5, "zoom": 1.8},
              "canvas": {"width": 1080, "height": 1920, "background": {"color": "#000000"}}})
    c.append({"name": "cv_segments_mixed", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640, "fit": "fit",
              "segments": [seg(0, 5), blank(3), dict(seg(20, 25), fit="fill",
                                                       crop={"zoom": 1.5})],
              "canvas": {"width": 1080, "height": 1920,
                         "background": {"blur": {"radius": 30 / 1080}}}})
    c.append({"name": "cv_still", "clip": clip, "format": "mp4", "codec": "h264",
              "maxSide": 640, "segments": [seg(0, 8)], "fit": "fit",
              "canvas": {"width": 1080, "height": 1920, "background": {"blur": {"radius": 30 / 1080}}},
              "still": {"ptsUs": 4 * F}})
    return c


def canvas_size(case, upright, max_side):
    """The expected output size: the canvas (or the upright clip) scaled to
    `maxSide`, truncating, each side at least 2 and even."""
    cv = case.get("canvas")
    w, h = (cv["width"], cv["height"]) if cv else upright
    if max_side and max(w, h) > max_side:
        longest = max(w, h)
        w, h = max(2, w * max_side // longest), max(2, h * max_side // longest)
    return max(2, w - w % 2), max(2, h - h % 2)


def framing_wire(case):
    """The `framing` array of the API (`[w, h, bg (0 none, 1 blur, 2 colour), radius]`, then
    `[fit, x, y, zoom, hasCrop]` per segment) for a case with a canvas, fit or
    crop; empty otherwise. As `buildFraming` in src/videobuffer/framing.ts (the
    colour crosses as a string, `canvas_color`)."""
    segs = case.get("segments") or [None]
    anyseg = any(s and "blankUs" not in s and (s.get("fit") or s.get("crop")) for s in segs)
    if not (case.get("canvas") or case.get("fit") or case.get("crop") or anyseg):
        return []
    cv = case.get("canvas") or {}
    bg = cv.get("background") or {}
    radius, kind = 0.0, 0
    if "blur" in bg:
        # The public radius is a fraction of the shorter side; the wire is pixels.
        kind, radius = 1, float(bg["blur"]["radius"]) * min(cv["width"], cv["height"])
    elif "color" in bg:
        kind = 2
    out = [cv.get("width", 0), cv.get("height", 0), kind, radius]
    for s in segs:
        if s and "blankUs" in s:
            out += [0, 0, 0, 0, 0]
            continue
        fit = (s or {}).get("fit") or case.get("fit")
        crop = (s or {}).get("crop") or case.get("crop")
        out += [{None: 0, "fill": 1, "fit": 2}[fit], (crop or {}).get("x", 0.5),
                (crop or {}).get("y", 0.5), (crop or {}).get("zoom", 1), 1 if crop else 0]
    return out


def canvas_color(case):
    """`canvas.background.color` as written (the `canvasColor` option), or ''."""
    bg = (case.get("canvas") or {}).get("background") or {}
    return bg.get("color", "") if "blur" not in bg else ""


def line(case):
    """The host runner's line: name|clip|format|codec|maxSide|from|to|segments|overlays|text|audio|still|path|bitrate|framing|canvasColor."""
    segs = ",".join(f"b{s['blankUs']}" if "blankUs" in s else f"{s['fromUs']}:{s['toUs']}"
                    for s in case.get("segments", []))
    ovs = ";".join(",".join(str(o[k]) for k in ("image", "fromUs", "toUs", "x", "y", "w", "h", "opacity"))
                   for o in case.get("overlays", []))
    txt = ";".join(t["codec"] + ":" + t.get("language", "") for t in case.get("textTracks", []))
    still = str(case["still"]["ptsUs"]) if "still" in case else ""
    return "|".join(str(x) for x in (
        case["name"], case["clip"], case["format"], case["codec"], case.get("maxSide", 0),
        case.get("fromUs", 0), case.get("toUs", -1), segs, ovs, txt, case.get("audio", "none"),
        still, case.get("path", "gpu"), case.get("bitrate", 4_000_000),
        ",".join(repr(float(x)) for x in framing_wire(case)), canvas_color(case)))


def write_cases(d, extra, canvas=False):
    c = canvas_cases() if canvas else cases(extra)
    with open(os.path.join(d, "cases.txt"), "w") as f:
        f.write("\n".join(line(x) for x in c) + "\n")
    with open(os.path.join(d, "request.json"), "w") as f:
        json.dump({"cases": c}, f, indent=1)
    with open(os.path.join(d, "manifest.json"), "w") as f:
        json.dump(c, f, indent=1)
    print(len(c), "cases in", d)


# --- expected frames (the export's rules) -------------------------------------

def probe_frames(path):
    j = json.loads(run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                        "packet=pts_time,flags:stream=r_frame_rate,width,height:"
                        "stream_side_data=rotation", "-of", "json", path]))
    pts = sorted(round(float(p["pts_time"]) * 1e6) for p in j.get("packets", []) if "pts_time" in p)
    st = j["streams"][0]
    num, den = (int(x) for x in st["r_frame_rate"].split("/"))
    return pts, max(1, round(num / den)), st


def first_at_or_after_mid(pts, t):
    for i, p in enumerate(pts):
        nxt = pts[i + 1] if i + 1 < len(pts) else p + (p - pts[i - 1] if i else F)
        if (p + nxt) / 2 >= t:
            return i
    return len(pts)


def sample_at(pts, t):
    i = 0
    for k, p in enumerate(pts):
        if p <= t:
            i = k
    return i


def grid(k, fps):
    return round(k * 1e6 / fps)


def blank_count(us, fps):
    num = 2 * us * fps - 1_000_000
    return max(1, 0 if num <= 0 else (num + 1_999_999) // 2_000_000)


def expected_frames(case, src_pts, fps):
    """[(out_pts, source_index or None)] in output order."""
    end = src_pts[-1] + (src_pts[-1] - src_pts[-2] if len(src_pts) > 1 else F)
    pieces = case.get("segments") or [{"fromUs": max(case.get("fromUs", 0), src_pts[0]),
                                       "toUs": end if case.get("toUs", -1) < 0 else case["toUs"]}]
    out, cursor = [], 0
    for p in pieces:
        if "blankUs" in p:
            n = blank_count(p["blankUs"], fps)
            for k in range(n):
                out.append((cursor + grid(k, fps), None))
            cursor += grid(n, fps)
            continue
        a, b = max(p["fromUs"], src_pts[0]), min(p["toUs"], end)
        f, past = first_at_or_after_mid(src_pts, a), first_at_or_after_mid(src_pts, b)
        if past - 1 < f or f >= len(src_pts):
            f = sample_at(src_pts, a)
            past = f + 1
        start = src_pts[f]
        for i in range(f, past):
            out.append((cursor + src_pts[i] - start, i))
        stop = src_pts[past] if past < len(src_pts) else end
        cursor += stop - start
    return out


# --- checks -------------------------------------------------------------------

def canvas_filter(case, piece, w, h):
    """An independent rendering of the canvas picture with ffmpeg (autorotated
    source): crop / scale / pad, as the model says. The blur background is a
    colour here; the caller only compares the picture's own rectangle for it."""
    fit = piece.get("fit") or case.get("fit") or "fill"
    crop = piece.get("crop") or case.get("crop")
    z = crop["zoom"] if crop else 1.0
    cx = crop.get("x", 0.5) if crop else 0.5
    cy = crop.get("y", 0.5) if crop else 0.5
    if fit == "fill":
        s = f"scale={w * z}:{h * z}:force_original_aspect_ratio=increase:flags=bilinear"
        return (s + f",crop={w}:{h}:x=clip({cx}*iw-{w}/2\\,0\\,iw-{w}):"
                f"y=clip({cy}*ih-{h}/2\\,0\\,ih-{h})")
    pre = ""
    if crop:
        pre = (f"crop=iw/{z}:ih/{z}:x=clip({cx}*iw-iw/{z}/2\\,0\\,iw-iw/{z}):"
               f"y=clip({cy}*ih-ih/{z}/2\\,0\\,ih-ih/{z}),")
    return (pre + f"scale={w}:{h}:force_original_aspect_ratio=decrease:flags=bilinear,"
            f"pad={w}:{h}:(ow-iw)/2:(oh-ih)/2:color={BLUE}")


def verify_canvas(c, r, path, src, st, want, errs):
    """Size against `getExportOutputSize` and the model, then the picture."""
    sw, sh = int(st["width"]), int(st["height"])
    _, _, sst = probe_frames(src)
    rot = (sst.get("side_data_list") or [{}])[0].get("rotation", 0) if sst.get("side_data_list") else 0
    up = (int(sst["width"]), int(sst["height"]))
    if abs(int(rot)) in (90, 270):
        up = (up[1], up[0])
    exp = canvas_size(c, up, c.get("maxSide", 0))
    if (sw, sh) != exp:
        errs.append(f"size {sw}x{sh} != model {exp[0]}x{exp[1]}")
    api = r.get("expectedSize")
    if api is None:
        errs.append("no getExportOutputSize in the result")
    elif (api["width"], api["height"]) != (sw, sh):
        errs.append(f"size {sw}x{sh} != getExportOutputSize {api['width']}x{api['height']}")
    rep = r.get("report") or {}
    if rep and (rep.get("width"), rep.get("height")) != (sw, sh):
        errs.append(f"report size {rep.get('width')}x{rep.get('height')} != file {sw}x{sh}")
    # The picture: each output frame against the source frame it shows.
    div = 4 if max(sw, sh) > 480 else 2
    w, h = sw // div, sh // div
    if w < 8 or h < 8:
        return
    out = gray_frames(path, w, h)
    piece_of = []
    pieces = c.get("segments") or [{}]
    # The piece of each output frame: walk the pieces in output order.
    for pi, p in enumerate(pieces):
        n = len([1 for e in expected_frames({"segments": [p]} if "segments" in c else c,
                                            probe_frames(src)[0], probe_frames(src)[1])])
        piece_of += [pi] * n
    worst = None
    for k, (_, s) in enumerate(want):
        if k >= len(out) or s is None:
            continue
        piece = pieces[min(piece_of[k], len(pieces) - 1)] if piece_of else {}
        vf = canvas_filter(c, piece, sw, sh) + f",scale={w}:{h}:flags=area,format=gray"
        raw = run(["ffmpeg", "-v", "error", "-i", src, "-vf", f"select=eq(n\\,{s}),{vf}",
                   "-frames:v", "1", "-f", "rawvideo", "-"])
        ref = raw[: w * h]
        if len(ref) < w * h:
            continue
        o = out[k]
        blur = (c.get("canvas") or {}).get("background", {}).get("blur") is not None
        fit = piece.get("fit") or c.get("fit") or "fill"
        if blur and fit == "fit":
            # Only the picture's own rectangle: the rest is the blurred copy.
            # The inner 60 % of the fitted picture.
            sc = min(sw / up[0], sh / up[1])
            hw, hh = up[0] * sc * 0.3 / div, up[1] * sc * 0.3 / div
            x0, x1 = int(w / 2 - hw), int(w / 2 + hw)
            y0, y1 = int(h / 2 - hh), int(h / 2 + hh)
            o = bytes(o[y * w + x] for y in range(y0, y1) for x in range(x0, x1))
            ref = bytes(ref[y * w + x] for y in range(y0, y1) for x in range(x0, x1))
        p = psnr(o, ref)
        worst = p if worst is None else min(worst, p)
    if worst is not None and worst < 24:
        errs.append(f"picture psnr {worst:.1f} dB < 24 against the ffmpeg rendering")


def gray_frames(path, w, h, autorotate=True):
    vf = f"scale={w}:{h}:flags=area,format=gray"
    args = ["ffmpeg", "-v", "error"] + ([] if autorotate else ["-noautorotate"])
    raw = run(args + ["-i", path, "-vf", vf, "-fps_mode", "passthrough", "-f", "rawvideo", "-"])
    n = w * h
    return [raw[k:k + n] for k in range(0, len(raw), n)]


def mse(a, b):
    return sum((x - y) ** 2 for x, y in zip(a, b)) / max(1, len(a))


def psnr(a, b):
    m = mse(a, b)
    return 99.0 if m == 0 else 10 * math.log10(255 * 255 / m)


def verify(d, results_path, out_dir, manifest_path=None):
    manifest = {c["name"]: c for c in json.load(open(manifest_path or os.path.join(d, "manifest.json")))}
    results = json.load(open(results_path))
    results = results.get("results", results) if isinstance(results, dict) else results
    fails, lines = 0, []
    for r in results:
        c = manifest.get(r["name"])
        if c is None:
            continue
        if not r.get("ok"):
            fails += 1
            lines.append(f"{r['name']:<22} FAIL export {r.get('errorCode')} {r.get('errorMessage')}")
            continue
        path = os.path.join(out_dir, os.path.basename(r["file"]))
        errs = []
        src = os.path.join(d, c["clip"])
        src_pts, fps, _ = probe_frames(src)
        want = expected_frames(c, src_pts, fps)
        got_pts, _, st = probe_frames(path)
        if len(got_pts) != len(want):
            errs.append(f"frames {len(got_pts)} != {len(want)}")
        else:
            tol = 500 if path.endswith((".mkv", ".webm")) else 1
            worst = max(abs(a - b[0]) for a, b in zip(got_pts, want))
            if worst > tol:
                errs.append(f"pts off by {worst} us")
        if c.get("canvas") or c.get("crop") or c.get("fit"):
            verify_canvas(c, r, path, src, st, want, errs)
        # Content: each output frame closest to its expected source frame (or black).
        elif not c.get("overlays") and not c.get("throughput") and len(got_pts) == len(want):
            w, h = 64, 36
            out = gray_frames(path, w, h)
            ref = gray_frames(src, w, h)
            black = bytes([16]) * (w * h)
            ps = []
            for k, (_, s) in enumerate(want):
                if k >= len(out):
                    break
                if s is None:
                    # Black is Y 16 (limited) or 0 when ffmpeg expands the range.
                    if min(mse(out[k], black), mse(out[k], bytes(w * h))) > 4:
                        errs.append(f"frame {k}: not black")
                        break
                    continue
                cands = {j: psnr(out[k], ref[j]) for j in range(max(0, s - 3), min(len(ref), s + 4))}
                best = max(cands, key=cands.get)
                ps.append(cands[s])
                if best != s and cands[best] - cands[s] > 0.5:
                    errs.append(f"frame {k}: content of source {best}, want {s}")
                    break
            if ps and min(ps) < 30:
                errs.append(f"psnr {min(ps):.1f} dB < 30")
        if c.get("overlays"):
            # The overlay box is white where the PNG is opaque, while it shows.
            o = c["overlays"][0]
            w, h = int(st["width"]), int(st["height"])
            out = gray_frames(path, w, h)
            for k, (t, _) in enumerate(want):
                if k >= len(out):
                    break
                x, y = int((o["x"] + o["w"] * 0.1) * w), int((o["y"] + o["h"] * 0.1) * h)
                v = out[k][y * w + x]
                on = o["fromUs"] <= t < o["toUs"]
                if on and v < 230:
                    errs.append(f"frame {k}: overlay missing (luma {v})")
                    break
        # The full colour description, stream and container.
        vui = json.loads(run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-read_intervals",
                              "%+#1", "-show_entries",
                              "frame=color_space,color_primaries,color_transfer,color_range",
                              "-of", "json", path])).get("frames", [{}])
        vui = vui[0] if vui else {}
        for k in ("color_space", "color_primaries", "color_transfer", "color_range"):
            if vui.get(k) in (None, "unknown", "reserved"):
                errs.append(f"VUI {k} missing")
        cont = json.loads(run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                               "stream=color_space,color_primaries,color_transfer", "-of", "json",
                               path]))["streams"][0]
        for k in ("color_space", "color_primaries", "color_transfer"):
            if cont.get(k) in (None, "unknown"):
                errs.append(f"container {k} missing")
        streams = json.loads(run(["ffprobe", "-v", "error", "-show_entries", "stream=codec_type",
                                  "-of", "json", path]))["streams"]
        kinds = [s["codec_type"] for s in streams]
        if c.get("audio") == "track" and "audio" not in kinds:
            errs.append("no audio track")
        if c.get("textTracks") and kinds.count("subtitle") != len(c["textTracks"]):
            errs.append(f"subtitle tracks {kinds.count('subtitle')} != {len(c['textTracks'])}")
        rep = r.get("report") or {}
        # A case that shows decoded pictures names the path that decoded them,
        # also when it starts with a long blank (the first decoder opens late).
        segs = c.get("segments")
        shows_video = segs is None or any("blankUs" not in sg for sg in segs)
        if rep and shows_video and not rep.get("decodePath"):
            errs.append("report.decodePath is empty")
        fps_meas = rep.get("frames", 0) * 1000.0 / max(1, rep.get("videoMs", 1))
        fails += 1 if errs else 0
        lines.append(f"{r['name']:<22} {'FAIL' if errs else 'PASS'} frames={len(got_pts)} "
                     f"{st.get('width')}x{st.get('height')} input={rep.get('encoderInput')} "
                     f"decode={rep.get('decodePath')} vui={vui.get('color_space')}/"
                     f"{vui.get('color_primaries')}/{vui.get('color_transfer')}/"
                     f"{vui.get('color_range')} {fps_meas:.1f} fps"
                     + (" ERRORS " + "; ".join(errs) if errs else ""))
    print("\n".join(lines))
    print(f"{len(lines)} cases, {fails} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    a = sys.argv[1:]
    if not a:
        sys.exit(__doc__)
    if a[0] == "clips":
        make_clips(a[1])
    elif a[0] == "cases":
        write_cases(a[1], "--extra" in a, "--canvas" in a)
    elif a[0] == "verify":
        out = a[a.index("--out") + 1] if "--out" in a else os.path.join(a[1], "out")
        man = a[a.index("--manifest") + 1] if "--manifest" in a else None
        sys.exit(verify(a[1], a[2], out, man))
    else:
        sys.exit(__doc__)
