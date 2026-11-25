#!/usr/bin/env python3
"""E25 colour matrix: HDR / Log clips through the export, checked independently.

  colour_matrix.py clips <dir>            the synthetic clips (make_hdr_clips.py),
                                          an SDR picture clip and the LUTs
  colour_matrix.py cases <dir>            <dir>/cases.txt + compositions/ (host
                                          runner export_matrix_host) and
                                          <dir>/request.json (the example app's
                                          Composition matrix, files in in/)
  colour_matrix.py verify <dir> <results.json> --out <files dir>

The checks use ffprobe / ffmpeg (tags, side data, boxes, decoded pixels) and a
plain-Python reading of the ITU formulas (BT.2100 PQ / HLG with its OOTF,
BT.2390 EETF, BT.1886, the BT.2020 -> BT.709 matrix, Apple's Log curve):
  - tags: colour description of stream and container, bit depth, profile,
    `mdcv` / `clli` / `dvvC` boxes and the HEVC SEI;
  - pictures: the mean signal of every test patch against the reference (SDR
    output: tone mapped; keep-HDR: the HDR signal);
  - LUTs: the still with the LUT against ffmpeg's lut3d (tetrahedral) / lut1d
    applied to the still without it, and against ffmpeg's full decode + LUT.
ffmpeg here (Homebrew 9.0.1) has no zscale / libplacebo, and none of its own
tone mapping operators (`tonemap`: linear, gamma, clip, reinhard, hable,
mobius) is BT.2390, so it is not used as the tone mapping reference.
"""

import json
import math
import os
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import make_hdr_clips as clips  # noqa: E402

FFMPEG = os.environ.get("FFMPEG", "ffmpeg")
FFPROBE = os.environ.get("FFPROBE", "ffprobe")


def run(cmd, data=None):
    p = subprocess.run(cmd, input=data, capture_output=True)
    if p.returncode != 0:
        raise RuntimeError(" ".join(cmd) + ": " + p.stderr.decode(errors="replace")[-600:])
    return p.stdout


# --- reference maths (independent of the SDK's C++) ---------------------------

def pq_eotf(e):
    e = min(max(e, 0.0), 1.0)
    p = e ** (1 / clips.PQ_M2)
    return 10000.0 * (max(p - clips.PQ_C1, 0.0) / (clips.PQ_C2 - clips.PQ_C3 * p)) ** (1 / clips.PQ_M1)


pq_inv = clips.pq_inverse_eotf


def hlg_inv_oetf(v):
    v = max(v, 0.0)
    return v * v / 3 if v <= 0.5 else (math.exp((v - clips.HLG_C) / clips.HLG_A) + clips.HLG_B) / 12


def hlg_ootf(e, peak=1000.0):
    gamma = 1.2 + 0.42 * math.log10(peak / 1000.0)
    ys = 0.2627 * e[0] + 0.6780 * e[1] + 0.0593 * e[2]
    k = peak * ys ** (gamma - 1) if ys > 0 else 0.0
    return [k * c for c in e]


def hlg_display(sig, peak=1000.0):
    return hlg_ootf([hlg_inv_oetf(s) for s in sig], peak)


def hlg_encode(nits, peak=1000.0):
    return [clips.hlg_oetf(e) for e in clips.hlg_inverse_ootf(nits, peak)]


def eetf(pq, src_peak, dst_peak):
    """BT.2390-10 section 5.4.1, black 0."""
    sb = pq_inv(0.0)
    sw = pq_inv(src_peak)
    e1 = min(max((pq - sb) / (sw - sb), 0.0), 1.0)
    max_l = min((pq_inv(dst_peak) - sb) / (sw - sb), 1.0)
    ks = 1.5 * max_l - 0.5
    e2 = e1
    if e1 >= ks and ks < 1:
        t = (e1 - ks) / (1 - ks)
        e2 = (2 * t ** 3 - 3 * t ** 2 + 1) * ks + (t ** 3 - 2 * t ** 2 + t) * (1 - ks) + \
            (-2 * t ** 3 + 3 * t ** 2) * max_l
    return e2 * (sw - sb) + sb


def tone_map(nits, src_peak, dst_peak):
    if src_peak <= dst_peak:
        return nits
    m = max(nits)
    if m <= 0:
        return [0.0, 0.0, 0.0]
    k = pq_eotf(eetf(pq_inv(m), src_peak, dst_peak)) / m
    return [c * k for c in nits]


M2020_709 = ((1.6604910021084338, -0.5876411387885501, -0.0728498633198848),
             (-0.12455047452159058, 1.1328998971259605, -0.008349422604369461),
             (-0.018150763354905217, -0.10057889800800743, 1.1187296613629123))
L709 = (0.2126, 0.7152, 0.0722)


def to709(lin):
    m = [sum(M2020_709[r][c] * lin[c] for c in range(3)) for r in range(3)]
    y = sum(L709[i] * m[i] for i in range(3))
    if y <= 0:
        return [0.0, 0.0, 0.0]
    reach = max((y - c) / y for c in m)
    if reach <= 1.0:
        return m
    return [max(y - (y - c) / reach, 0.0) for c in m]


def bt1886_inv(l):
    return min(max(l, 0.0), 1.0) ** (1 / 2.4)


def apple_log_decode(p):
    pt = clips.AL_C * (clips.AL_RT - clips.AL_R0) ** 2
    if p >= pt:
        return 2 ** ((p - clips.AL_DELTA) / clips.AL_GAMMA) - clips.AL_BETA
    if p >= 0:
        return math.sqrt(p / clips.AL_C) + clips.AL_R0
    return clips.AL_R0


HLG_REF_SCENE = hlg_inv_oetf(0.75)


def apple_log_display(sig, peak=1000.0):
    return hlg_ootf([max(apple_log_decode(s), 0.0) * HLG_REF_SCENE for s in sig], peak)


def display_nits(curve, sig, meta):
    """Display light (cd/m2, BT.2020 RGB) of a source signal, and the source peak."""
    if curve == "pq":
        peak = meta.get("maxCll") or meta.get("masterPeak") or 1000.0
        if meta.get("maxCll") and meta.get("masterPeak"):
            peak = min(meta["maxCll"], meta["masterPeak"])
        return [pq_eotf(s) for s in sig], float(peak)
    if curve == "hlg":
        return hlg_display(sig), 1000.0
    if curve == "appleLog":
        return apple_log_display(sig), apple_log_display([1.0, 1.0, 1.0])[0]
    raise ValueError(curve)


def sig_of(p):
    """The patch's R'G'B' as the stream stores it: its 10-bit limited-range
    BT.2020 Y'CbCr codes decoded (the reference sees the source's quantization,
    which the gamut step and BT.1886 amplify near black)."""
    y, cb, cr = p["codes"]
    yy = (y - 64) / 876
    u = (cb - 512) / 896
    v = (cr - 512) / 896
    kr, kb = 0.2627, 0.0593
    kg = 1 - kr - kb
    r = yy + 2 * (1 - kr) * v
    b = yy + 2 * (1 - kb) * u
    g = (yy - kr * r - kb * b) / kg
    return [min(max(c, 0.0), 1.0) for c in (r, g, b)]


def expected_sdr(curve, sig, meta):
    nits, peak = display_nits(curve, sig, meta)
    t = tone_map(nits, peak, 203.0)
    return [bt1886_inv(c / 203.0) for c in to709(t)]


M709_2020 = ((0.6274039, 0.32928304, 0.04331307),
             (0.06909729, 0.9195404, 0.01136232),
             (0.01639144, 0.08801331, 0.89559525))


def eetf_inverse(pq, src_peak, dst_peak):
    """The EETF's inverse by bisection (strictly increasing)."""
    lo, hi = 0.0, pq_inv(src_peak)
    for _ in range(60):
        mid = 0.5 * (lo + hi)
        if eetf(mid, src_peak, dst_peak) < pq:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)


def expected_hdr_rec709_lut(curve, sig, meta, out, lut):
    """keep-HDR with a Rec.709 LUT: SDR render, LUT, BT.1886, inverse tone map, BT.2020."""
    nits, peak = display_nits(curve, sig, meta)
    s709 = [bt1886_inv(c / 203.0) for c in to709(tone_map(nits, peak, 203.0))]
    o = tetra(lut, s709) if lut else s709
    lin = [203.0 * min(max(v, 0.0), 1.0) ** 2.4 for v in o]
    m = max(lin)
    if m > 0 and peak > 203.0:
        k = pq_eotf(eetf_inverse(pq_inv(m), peak, 203.0)) / m
        lin = [c * k for c in lin]
    lin2020 = [sum(M709_2020[r][c] * lin[c] for c in range(3)) for r in range(3)]
    if out == "hlg":
        return hlg_encode(tone_map(lin2020, peak, 1000.0))
    return [pq_inv(c) for c in lin2020]


def expected_hdr(curve, sig, meta, out):
    nits, peak = display_nits(curve, sig, meta)
    if out == "hlg":
        return hlg_encode(tone_map(nits, peak, 1000.0))
    return [pq_inv(c) for c in nits]


# --- inputs ---------------------------------------------------------------------

def cube_3d(path, n, f, title, domain_max=1.0):
    with open(path, "w") as o:
        o.write(f'TITLE "{title}"\n# made by colour_matrix.py\nLUT_3D_SIZE {n}\n')
        if domain_max != 1.0:
            o.write(f"DOMAIN_MIN 0 0 0\nDOMAIN_MAX {domain_max} {domain_max} {domain_max}\n")
        for b in range(n):
            for g in range(n):
                for r in range(n):
                    v = f([domain_max * r / (n - 1), domain_max * g / (n - 1), domain_max * b / (n - 1)])
                    o.write("%.6f %.6f %.6f\n" % tuple(v))


def look(v):
    """A warm look with an S-curve and a hue twist (not affine: tetrahedral != trilinear)."""
    r, g, b = v
    s = lambda x: x * x * (3 - 2 * x)  # noqa: E731
    return [min(1, 0.85 * s(r) + 0.15 * r + 0.05), 0.9 * s(g) + 0.1 * b, 0.75 * s(b) + 0.1 * g]


def log_look(v):
    """A stand-in for a camera's log -> Rec.709 LUT: contrast around 0.45."""
    return [min(max(0.5 + 1.6 * (c - 0.45), 0.0), 1.0) for c in v]


def make_clips(d):
    os.makedirs(d, exist_ok=True)
    sys.argv = ["make_hdr_clips.py", d]
    clips.main()
    run([FFMPEG, "-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi", "-i",
         "testsrc2=size=640x360:rate=30:duration=1", "-vf",
         "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p,"
         "setparams=colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv",
         "-c:v", "libx264", "-qp", "8", f"{d}/sdr_pic.mp4"])
    cube_3d(f"{d}/look33.cube", 33, look, "warm look")
    cube_3d(f"{d}/loglook17.cube", 17, log_look, "log to 709")
    cube_3d(f"{d}/ident33.cube", 33, lambda v: v, "identity")
    with open(f"{d}/curve1d.cube", "w") as o:
        o.write("TITLE \"gamma 0.8\"\nLUT_1D_SIZE 1024\n")
        for i in range(1024):
            x = i / 1023
            o.write("%.6f %.6f %.6f\n" % (x ** 0.8, x ** 0.9, x ** 1.1))
    # Apple Log: written by the macOS VideoToolbox tool when it is there.
    tool = os.environ.get("APPLELOG_WRITER")
    if tool and os.path.exists(tool):
        run([tool, f"{d}/applelog_signal.yuv", "640", "360", f"{d}/applelog.mov", "2020"])
    else:
        # The checked-in fixture (scripts/compose/applelog_writer.mm on macOS 27).
        shutil.copy(os.path.join(HERE, "..", "..", "test", "fixtures", "videobuffer",
                                 "hdr_applelog.mov"), f"{d}/applelog.mov")
    print("clips in", d)


# --- cases ------------------------------------------------------------------------

def cases():
    c = []
    s = 100000  # the still / probe time (frame 3; the Apple Log clip has 10 frames)

    def case(name, clip, codec="h264", **kw):
        x = {"name": name, "clip": clip, "format": "mp4", "codec": codec, "bitrate": 8_000_000,
             "still": {"ptsUs": s}}
        x.update(kw)
        c.append(x)

    case("pq_sdr", "pq10.mp4", check="sdr")
    case("pq4000_sdr", "pq10_4000.mp4", check="sdr")
    case("pqbox_sdr", "pq10_box.mp4", check="sdr")
    case("pqvui_sdr", "pq10_vui.mp4", check="sdr")
    case("hlg_sdr", "hlg10.mp4", check="sdr")
    case("dv84_sdr", "dv84.mp4", check="sdr")
    case("applelog_sdr", "applelog.mov", check="sdr")
    case("sdr_parity", "sdr709.mp4", check="tags709")
    case("pq_keep", "pq10.mp4", "hevc", dynamicRange="keepHdr", check="hdr:pq")
    case("hlg_keep", "hlg10.mp4", "hevc", dynamicRange="keepHdr", check="hdr:hlg")
    case("pq4000_to_hlg", "pq10_4000.mp4", "hevc", dynamicRange="keepHdr", hdrFormat="hlg",
         check="hdr:hlg")
    case("hlg_to_pq", "hlg10.mp4", "hevc", dynamicRange="keepHdr", hdrFormat="pq", check="hdr:pq")
    case("applelog_keep", "applelog.mov", "hevc", dynamicRange="keepHdr", check="hdr:hlg")
    case("dv84_keep", "dv84.mp4", "hevc", dynamicRange="keepHdr", check="hdr:hlg")
    case("dv84_regen", "dv84.mp4", "hevc", dynamicRange="keepHdr", dolbyVision="regenerate",
         check="dv")
    case("sdr_keep_hlg", "sdr709.mp4", "hevc", dynamicRange="keepHdr", hdrFormat="hlg",
         check="hdr:graphics")
    case("pic_nolut", "sdr_pic.mp4", check="still")
    case("pic_look", "sdr_pic.mp4", lut={"file": "look33.cube"}, check="lut3d:look33.cube:pic_nolut")
    case("pic_look_half", "sdr_pic.mp4", lut={"file": "look33.cube", "strength": 0.5},
         check="lut3dhalf:look33.cube:pic_nolut")
    case("pic_curve1d", "sdr_pic.mp4", lut={"file": "curve1d.cube"},
         check="lut1d:curve1d.cube:pic_nolut")
    # A LUT from the app bundle (an Android asset / iOS bundle file, not a path).
    case("pic_look_asset", "sdr_pic.mp4", lut={"file": "asset:test_videos/look_warm17.cube"},
         check="lut3d:asset:test_videos/look_warm17.cube:pic_nolut")
    case("pic_ident_keep", "sdr_pic.mp4", "hevc", dynamicRange="keepHdr", hdrFormat="hlg",
         lut={"file": "ident33.cube"}, check="tagsonly:hlg")
    case("hlg_look", "hlg10.mp4", lut={"file": "look33.cube"}, check="sdrlut:look33.cube")
    # A Rec.709 LUT on keep-HDR: the SDR render is lifted back, so colours
    # inside BT.709 come back; BT.2020 colours outside it stay compressed.
    case("hlg_ident_keep", "hlg10.mp4", "hevc", dynamicRange="keepHdr",
         lut={"file": "ident33.cube"}, check="hdr:hlg")
    case("pq_look_keep", "pq10.mp4", "hevc", dynamicRange="keepHdr",
         lut={"file": "look33.cube"}, check="hdr:pq")
    case("applelog_lut", "applelog.mov", lut={"file": "loglook17.cube", "inputSpace": "appleLog"},
         check="rawlut:loglook17.cube")
    case("log_override_lut", "hlg10.mp4", colourOverride={"curve": "log"},
         lut={"file": "loglook17.cube", "inputSpace": "source"}, check="rawlut:loglook17.cube")
    return c


def composition_wire(x, d):
    """The native wire (`compose::ColourSpec`), as src/videobuffer/colour.ts builds it."""
    col = {"luts": []}
    for k in ("dynamicRange", "hdrFormat", "dolbyVision"):
        if k in x:
            col[k] = x[k]
    lk = {}
    if "colourOverride" in x:
        lk["override"] = x["colourOverride"]
    if "lut" in x:
        col["luts"].append(lut_path(d, x["lut"]["file"]))
        lk["lut"] = {"index": 0, "strength": x["lut"].get("strength", 1),
                     "inputSpace": x["lut"].get("inputSpace", "rec709")}
    if lk:
        col["pieces"] = [lk]
    return {"sources": [], "colour": col}


def write_cases(d):
    cs = cases()
    os.makedirs(os.path.join(d, "compositions"), exist_ok=True)
    lines = []
    for x in cs:
        lines.append("|".join(str(v) for v in (
            x["name"], x["clip"], x["format"], x["codec"], 0, 0, -1, "", "", "", "none",
            x["still"]["ptsUs"], "gpu", x["bitrate"], "")))
        with open(os.path.join(d, "compositions", x["name"] + ".json"), "w") as f:
            json.dump(composition_wire(x, d), f)
    with open(os.path.join(d, "cases.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(d, "request.json"), "w") as f:
        json.dump({"cases": [{k: v for k, v in x.items() if k != "check"} for x in cs]}, f, indent=1)
    with open(os.path.join(d, "manifest.json"), "w") as f:
        json.dump(cs, f, indent=1)
    print(len(cs), "cases in", d)


# --- verification ------------------------------------------------------------------

def probe(path):
    return json.loads(run([FFPROBE, "-v", "error", "-select_streams", "v:0", "-show_streams",
                           "-show_entries", "stream_side_data", "-of", "json", path]))["streams"][0]


def frame_side_data(path):
    j = json.loads(run([FFPROBE, "-v", "error", "-select_streams", "v:0", "-read_intervals",
                        "%+#1", "-show_frames", "-show_entries", "frame=side_data_list",
                        "-of", "json", path]))
    return [s.get("side_data_type", "") for f in j.get("frames", []) for s in f.get("side_data_list", [])]


def boxes(path):
    """Child atom names of the video sample entry (mp4 / mov)."""
    b = open(path, "rb").read()
    out = []

    def walk(s, e):
        i = s
        while i + 8 <= e:
            size, typ = struct.unpack(">I4s", b[i:i + 8])
            if size < 8:
                return
            if typ in (b"moov", b"trak", b"mdia", b"minf", b"stbl"):
                walk(i + 8, i + size)
            if typ == b"stsd":
                j = i + 16
                esz, et = struct.unpack(">I4s", b[j:j + 8])
                k = j + 86
                while k + 8 <= j + esz:
                    cs, ct = struct.unpack(">I4s", b[k:k + 8])
                    if cs < 8:
                        break
                    out.append(ct.decode("latin1"))
                    k += cs
                out.insert(0, "entry:" + et.decode("latin1"))
            i += size
    walk(0, len(b))
    return out


def hevc_nal_types(path):
    """NAL unit types in the first packets (00 00 01 Annex-B via the mp4toannexb filter)."""
    data = run([FFMPEG, "-v", "error", "-i", path, "-c:v", "copy", "-bsf:v", "hevc_mp4toannexb",
                "-frames:v", "3", "-f", "hevc", "-"])
    t = set()
    i = 0
    while True:
        i = data.find(b"\x00\x00\x01", i)
        if i < 0 or i + 3 >= len(data):
            break
        t.add((data[i + 3] >> 1) & 0x3F)
        i += 3
    return t


# SDR output tags: BT.709, or BT.601 (SMPTE 170M / BT.470BG) where the encoder
# converts RGB with BT.601 whatever it is told and the SDK tags what it really
# does (G4: the A03's OMX.sprd encoders). BT.601 and BT.709 are one gamut
# class for the SDK, so the RGB is the same; a player decodes with the tags.
SDR_PRIMARIES = ("bt709", "smpte170m", "bt470bg")
SDR_TRANSFERS = ("bt709", "smpte170m", "bt470bg")
SDR_MATRICES = {"bt709": "bt709", "smpte170m": "bt601", "bt470bg": "bt601"}


def sdr_tag_ok(tag):
    return (tag[0] in SDR_PRIMARIES and tag[1] in SDR_TRANSFERS and tag[2] in SDR_MATRICES
            and tag[3] == "tv")


def decode_rgb(path, matrix, t_us=100000, w=640, h=360, deep=True):
    """The frame at t as R'G'B' 0..1 (full range), with the stream's matrix."""
    fmt = "rgb48le" if deep else "rgb24"
    raw = run([FFMPEG, "-v", "error", "-ss", "%.3f" % (t_us / 1e6), "-i", path, "-frames:v", "1",
               "-vf", f"scale=in_color_matrix={matrix}:in_range=tv:out_range=pc:flags=accurate_rnd+full_chroma_int,format={fmt}",
               "-f", "rawvideo", "-"])
    if deep:
        v = struct.unpack(f"<{len(raw) // 2}H", raw)
        return [x / 65535 for x in v], w, h
    return [x / 255 for x in raw], w, h


def read_ppm(path):
    """A still as R'G'B' 0..1: the host runner's PPM, or the app's PNG (via ffmpeg)."""
    b = open(path, "rb").read()
    if b[:2] == b"P6":
        parts = b.split(b"\n", 3)
        w, h = (int(x) for x in parts[1].split())
        return [x / 255 for x in parts[3]], w, h
    j = json.loads(run([FFPROBE, "-v", "error", "-show_entries", "stream=width,height", "-of",
                        "json", path]))["streams"][0]
    raw = run([FFMPEG, "-v", "error", "-i", path, "-frames:v", "1", "-pix_fmt", "rgb24", "-f",
               "rawvideo", "-"])
    return [x / 255 for x in raw], j["width"], j["height"]


ASSETS = os.path.join(HERE, "..", "..", "example", "android", "app", "src", "main", "assets")


def lut_path(d, name):
    """A LUT of a case: in the clip dir, or a bundled example asset (`asset:<path>`)."""
    if name.startswith("asset:"):
        return os.path.join(ASSETS, name[len("asset:"):])
    return os.path.join(d, name)


def patch_mean(px, w, p, scale_x=1.0, scale_y=1.0):
    x0 = int((p["x"] + p["w"] * 0.25) * scale_x)
    x1 = int((p["x"] + p["w"] * 0.75) * scale_x)
    y0 = int((p["y"] + p["h"] * 0.25) * scale_y)
    y1 = int((p["y"] + p["h"] * 0.75) * scale_y)
    acc = [0.0, 0.0, 0.0]
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            for c in range(3):
                acc[c] += px[i + c]
            n += 1
    return [a / n for a in acc]


def compare_patches(px, w, patches, expect, tol, label, errors, skip=()):
    worst = 0.0
    for p in patches:
        if p["name"] in skip:
            continue
        got = patch_mean(px, w, p)
        want = expect(p)
        d = max(abs(a - b) for a, b in zip(got, want))
        worst = max(worst, d)
        if d > tol:
            errors.append(f"{label} {p['name']}: got {['%.4f' % v for v in got]} "
                          f"want {['%.4f' % v for v in want]} (|d| {d:.4f} > {tol})")
    return worst


def ffmpeg_lut(img_path_or_frame, cube, kind, src_matrix=None, src=None):
    """ffmpeg's lut3d (tetrahedral) / lut1d (linear) applied to an RGB picture."""
    if src is not None:
        vf = (f"scale=in_color_matrix={src_matrix}:in_range=tv:out_range=pc:flags=accurate_rnd+full_chroma_int,"
              "format=rgb48le,")
        inp = ["-ss", "0.1", "-i", src]
    else:
        vf = "format=rgb48le,"
        inp = ["-i", img_path_or_frame]
    vf += f"lut3d=file={cube}:interp=tetrahedral" if kind == "3d" else f"lut1d=file={cube}:interp=linear"
    vf += ",format=rgb48le"
    raw = run([FFMPEG, "-v", "error", *inp, "-frames:v", "1", "-vf", vf, "-f", "rawvideo", "-"])
    return [x / 65535 for x in struct.unpack(f"<{len(raw) // 2}H", raw)]


def stats(a, b):
    n = min(len(a), len(b))
    se = 0.0
    mx = 0.0
    for i in range(n):
        d = abs(a[i] - b[i])
        se += d * d
        mx = max(mx, d)
    mse = se / n
    psnr = 99.0 if mse == 0 else 10 * math.log10(1 / mse)
    return mx * 255, se and psnr, psnr


def verify(d, results_path, out_dir):
    meta = json.load(open(os.path.join(d, "patches.json")))
    manifest = {x["name"]: x for x in json.load(open(os.path.join(d, "manifest.json")))}
    results = json.load(open(results_path))
    hdr_support = None
    if isinstance(results, dict):
        hdr_support = results.get("hdrSupport")
        results = results.get("results", results.get("cases", []))
    if hdr_support is not None:
        print("getHdrExportSupport:", json.dumps(hdr_support))
    failed = 0
    lines = []
    for r in results:
        name = r["name"]
        x = manifest.get(name)
        if x is None:
            continue
        errors = []
        notes = []
        check = x["check"]
        clip_meta = meta["clips"].get(x["clip"].replace(".mov", "") if x["clip"].startswith("applelog")
                                      else x["clip"], {})
        if x["clip"].startswith("applelog"):
            clip_meta = meta["clips"]["applelog"]
        f = r.get("file") or ""
        if out_dir and f:
            f = os.path.join(out_dir, os.path.basename(f))
        still = r.get("still") or r.get("stillFile") or ""
        if out_dir and still and not still.startswith("error"):
            still = os.path.join(out_dir, os.path.basename(still))
        if check == "dv":
            rep = r.get("report") or {}
            if not r.get("ok"):
                notes.append(f"refused: {r.get('errorCode')} {r.get('errorMessage', '')[:120]}")
            elif rep.get("dolbyVision") == "8.4":
                bx = boxes(f)
                nal = hevc_nal_types(f)
                if "dvvC" not in bx and "dvcC" not in bx:
                    errors.append(f"dolbyVision 8.4 reported, no dvvC box ({bx})")
                if 62 not in nal:
                    errors.append(f"no RPU NAL units (types {sorted(nal)})")
                notes.append(f"boxes {bx} nal {sorted(nal)}")
            else:
                notes.append(f"exported without Dolby Vision: report {rep.get('dolbyVision')}")
            check = "hdr:hlg"
        keep = x.get("dynamicRange") == "keepHdr"
        if not r.get("ok") and keep and r.get("errorCode") == "VIDEO_HDR_EXPORT_UNSUPPORTED" \
                and hdr_support is not None and not hdr_support.get("hlg"):
            notes.append(f"refused as getHdrExportSupport says ({hdr_support.get('reason', '')[:160]})")
            lines.append((name, errors, notes))
            continue
        if not r.get("ok"):
            if x.get("check") != "dv":
                errors.append(f"export failed: {r.get('errorCode')} {r.get('errorMessage')}")
            lines.append((name, errors, notes))
            failed += bool(errors)
            continue
        st = probe(f)
        tag = (st.get("color_primaries"), st.get("color_transfer"), st.get("color_space"),
               st.get("color_range"))
        notes.append(f"{st.get('codec_name')} {st.get('profile')} {st.get('pix_fmt')} tags {tag}")
        curve = clip_meta.get("curve")
        patches = clip_meta.get("patches", [])
        if check in ("sdr", "sdrlut:look33.cube") or check.startswith("rawlut") or check.startswith("sdrlut"):
            if not sdr_tag_ok(tag):
                errors.append(f"SDR output tagged {tag}")
            elif tag[2] != "bt709":
                notes.append(f"retagged {tag[2]}: the encoder converts with BT.601")
            if st.get("pix_fmt") != "yuv420p":
                errors.append(f"SDR output pix_fmt {st.get('pix_fmt')}")
        if check == "sdr":
            px, w, _ = decode_rgb(f, SDR_MATRICES.get(tag[2], "bt709"))
            worst = compare_patches(px, w, patches, lambda p: expected_sdr(curve, sig_of(p), clip_meta),
                                    0.016, "sdr", errors)
            notes.append(f"patches vs reference max |d| {worst * 255:.2f} codes")
            if still and not still.startswith("error"):
                spx, sw, _ = read_ppm(still)
                worst = compare_patches(spx, sw, patches,
                                        lambda p: expected_sdr(curve, sig_of(p), clip_meta),
                                        0.016, "still", errors)
                notes.append(f"still vs reference max |d| {worst * 255:.2f} codes")
        if check == "tags709":
            if not sdr_tag_ok(tag):
                errors.append(f"SDR parity tags {tag}")
            elif tag[2] != "bt709":
                notes.append(f"retagged {tag[2]}: the encoder converts with BT.601")
        if check.startswith("hdr:") or check.startswith("tagsonly:"):
            out = check.split(":")[1]
            want_trc = {"pq": "smpte2084", "hlg": "arib-std-b67", "graphics": "arib-std-b67"}[out]
            if tag != ("bt2020", want_trc, "bt2020nc", "tv"):
                errors.append(f"keep-HDR tagged {tag}, want bt2020/{want_trc}/bt2020nc/tv")
            if st.get("pix_fmt") != "yuv420p10le" or st.get("profile") != "Main 10":
                errors.append(f"keep-HDR is {st.get('profile')} {st.get('pix_fmt')}")
            bx = boxes(f)
            notes.append(f"boxes {bx}")
            if "colr" not in bx:
                errors.append("no colr box")
            if out == "pq":
                sd = [s.get("side_data_type") for s in st.get("side_data_list", [])]
                fsd = frame_side_data(f)
                notes.append(f"stream side data {sd}; frame SEI {fsd}")
                if "mdcv" not in bx:
                    errors.append("PQ without mdcv box")
                if "Mastering display metadata" not in fsd:
                    errors.append("PQ without mastering display SEI")
            if check.startswith("hdr:") and out in ("pq", "hlg") and patches:
                px, w, _ = decode_rgb(f, "bt2020")
                skip = ()
                if check.endswith(":in709"):
                    skip = tuple(p["name"] for p in patches if p["name"].endswith("2020"))
                tol = 0.008
                if curve == "appleLog":
                    tol = 0.012
                if "lut" in x:
                    # Lifted back through the inverse EETF, whose slope near the
                    # SDR peak magnifies the LUT's half-float entries.
                    tol = 0.012
                if "lut" in x and x["lut"].get("inputSpace", "rec709") == "rec709":
                    lut = load_cube(lut_path(d, x["lut"]["file"]))
                    want = lambda p: expected_hdr_rec709_lut(curve, sig_of(p), clip_meta, out, lut)  # noqa: E731
                else:
                    want = lambda p: expected_hdr(curve, sig_of(p), clip_meta, out)  # noqa: E731
                worst = compare_patches(px, w, patches, want, tol, "hdr", errors, skip)
                notes.append(f"HDR patches vs reference max |d| {worst * 1023:.1f} codes (10-bit)")
            if out == "graphics":
                px, w, _ = decode_rgb(f, "bt2020")
                # SMPTE HD bars: the 75 % white bar of BT.709 SDR -> HLG of 203 cd/m2 * 0.75^2.4.
                notes.append("sdr in hlg: top-left %s" % ["%.3f" % v for v in patch_mean(
                    px, w, {"x": 0, "y": 0, "w": 60, "h": 100})])
        if check.startswith("lut3d") or check.startswith("lut1d"):
            parts = check.split(":")
            kind, base = parts[0], parts[-1]
            cube = ":".join(parts[1:-1])
            base_still = os.path.join(out_dir or d, base + ".still.ppm")
            if not os.path.exists(base_still):
                base_still = os.path.join(out_dir or d, base + ".still.png")
            spx, sw, sh = read_ppm(still)
            strength = 0.5 if kind == "lut3dhalf" else 1.0
            ref = ffmpeg_lut(base_still, lut_path(d, cube), "1d" if kind == "lut1d" else "3d")
            if strength != 1.0:
                bpx, _, _ = read_ppm(base_still)
                ref = [b + (a - b) * strength for a, b in zip(ref, bpx)]
            mx, _, psnr = stats(spx, ref)
            notes.append(f"still vs ffmpeg {('lut1d' if kind == 'lut1d' else 'lut3d tetrahedral')} "
                         f"on the still without it: max {mx:.2f} codes, {psnr:.1f} dB")
            if mx > 2.5 or psnr < 45:
                errors.append(f"LUT differs from ffmpeg: max {mx:.2f} codes, {psnr:.1f} dB")
            full = ffmpeg_lut(None, lut_path(d, cube), "1d" if kind == "lut1d" else "3d",
                              "bt709", os.path.join(d, x["clip"]))
            if strength != 1.0:
                fb, _, _ = decode_rgb(os.path.join(d, x["clip"]), "bt709")
                full = [b + (a - b) * strength for a, b in zip(full, fb)]
            mx2, _, psnr2 = stats(spx, full)
            # The decoders' chroma upsampling differs on the sharp test picture,
            # so the bound is the same comparison without the LUT.
            bpx0, _, _ = read_ppm(base_still)
            plain = decode_rgb(os.path.join(d, x["clip"]), "bt709")[0]
            _, _, psnr0 = stats(bpx0, plain)
            notes.append(f"still vs ffmpeg decode + LUT: max {mx2:.1f} codes, {psnr2:.1f} dB "
                         f"(without the LUT: {psnr0:.1f} dB)")
            if psnr2 < psnr0 - 2.0:
                errors.append(f"still vs ffmpeg decode + LUT {psnr2:.1f} dB, "
                              f"{psnr0 - psnr2:.1f} dB below the comparison without it")
        if check.startswith("rawlut") or check.startswith("sdrlut"):
            cube = check.split(":")[1]
            src = os.path.join(d, x["clip"])
            if check.startswith("rawlut"):
                ref = ffmpeg_lut(None, os.path.join(d, cube), "3d", "bt2020", src)
            else:
                # The SDR render of the HDR patches, then the LUT (Python, tetrahedral).
                ref = None
            spx, sw, _ = read_ppm(still)
            if ref is not None:
                worst = 0.0
                for p in patches:
                    got = patch_mean(spx, sw, p)
                    want = patch_mean(ref, sw, p)
                    worst = max(worst, max(abs(a - b) for a, b in zip(got, want)))
                notes.append(f"LUT on the stored signal vs ffmpeg lut3d: max {worst * 255:.2f} codes")
                if worst > 0.012:
                    errors.append(f"LUT on the stored signal off by {worst * 255:.2f} codes")
            else:
                lut = load_cube(os.path.join(d, cube))
                worst = 0.0
                for p in patches:
                    want = tetra(lut, expected_sdr(curve, sig_of(p), clip_meta))
                    got = patch_mean(spx, sw, p)
                    worst = max(worst, max(abs(a - b) for a, b in zip(got, want)))
                notes.append(f"LUT on the SDR render vs reference: max {worst * 255:.2f} codes")
                if worst > 0.012:
                    errors.append(f"LUT on the SDR render off by {worst * 255:.2f} codes")
        lines.append((name, errors, notes))
        failed += bool(errors)
    for name, errors, notes in lines:
        print(f"{'FAIL' if errors else 'ok  '} {name}")
        for n in notes:
            print("       ", n)
        for e in errors:
            print("     !", e)
    print(f"{len(lines) - failed}/{len(lines)} cases pass")
    return 1 if failed else 0


def load_cube(path):
    n = 0
    data = []
    for line in open(path):
        line = line.split("#")[0].strip()
        if not line:
            continue
        if line.startswith("LUT_3D_SIZE"):
            n = int(line.split()[1])
        elif line[0].isdigit() or line[0] in "-.":
            data.append([float(v) for v in line.split()])
    return n, data


def tetra(lut, rgb):
    n, data = lut
    at = lambda r, g, b: data[(b * n + g) * n + r]  # noqa: E731
    p = [min(max(c, 0.0), 1.0) * (n - 1) for c in rgb]
    i = [min(int(c), n - 2) for c in p]
    f = [p[k] - i[k] for k in range(3)]
    r0, g0, b0 = i
    fr, fg, fb = f
    c000 = at(r0, g0, b0)
    c111 = at(r0 + 1, g0 + 1, b0 + 1)
    if fr >= fg:
        if fg >= fb:
            a, b, w = at(r0 + 1, g0, b0), at(r0 + 1, g0 + 1, b0), (1 - fr, fr - fg, fg - fb, fb)
        elif fr >= fb:
            a, b, w = at(r0 + 1, g0, b0), at(r0 + 1, g0, b0 + 1), (1 - fr, fr - fb, fb - fg, fg)
        else:
            a, b, w = at(r0, g0, b0 + 1), at(r0 + 1, g0, b0 + 1), (1 - fb, fb - fr, fr - fg, fg)
    else:
        if fb > fg:
            a, b, w = at(r0, g0, b0 + 1), at(r0, g0 + 1, b0 + 1), (1 - fb, fb - fg, fg - fr, fr)
        elif fb > fr:
            a, b, w = at(r0, g0 + 1, b0), at(r0, g0 + 1, b0 + 1), (1 - fg, fg - fb, fb - fr, fr)
        else:
            a, b, w = at(r0, g0 + 1, b0), at(r0 + 1, g0 + 1, b0), (1 - fg, fg - fr, fr - fb, fb)
    return [w[0] * c000[k] + w[1] * a[k] + w[2] * b[k] + w[3] * c111[k] for k in range(3)]


def main(a):
    if len(a) >= 2 and a[0] == "clips":
        make_clips(a[1])
        return 0
    if len(a) >= 2 and a[0] == "cases":
        write_cases(a[1])
        return 0
    if len(a) >= 3 and a[0] == "verify":
        out = a[a.index("--out") + 1] if "--out" in a else None
        return verify(a[1], a[2], out)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
