#!/usr/bin/env python3
"""Synthetic HDR / Log test clips for E25 (colour), and their reference values.

Every clip shows one test pattern: patches of known display light in BT.2020
RGB (a grey scale from 0 to 4000 cd/m2, BT.709 colour bars at HDR reference
white, BT.2020 colours outside BT.709, a ramp strip), encoded with a curve:

  hlg10.mp4      HEVC Main10, HLG, BT.2020 (VUI + colr)
  pq10.mp4       HEVC Main10, PQ, BT.2020, mastering display + content light
                 level in the bitstream (SEI)
  pq10_box.mp4   PQ with the mastering display and content light level in the
                 container only (mdcv / clli boxes, no SEI)
  pq10_vui.mp4   PQ tagged in the VUI only (no colr box)
  dv84.mp4       an HLG base with a Dolby Vision configuration box (dvvC,
                 profile 8, compatibility 4): what an 8.4 file looks like to a
                 player that ignores the RPU (no RPU NAL units are written)
  sdr709.mp4     8-bit H.264 BT.709 (the SDR control)
  applelog_signal.yuv  (raw) Apple Log signal frames for the Apple encoder tool

The pattern is made in plain Python (no numpy): the ITU formulas of
BT.2100 (PQ, HLG with its OOTF at 1000 cd/m2) and the H.273 / BT.2020 Y'CbCr
matrix, 10-bit limited range. `patches.json` next to the clips lists every
patch (rectangle, display light, signal codes) for the checks.

Usage: make_hdr_clips.py <out dir>
"""

import json
import math
import os
import struct
import subprocess
import sys

W, H = 640, 360
FPS = 30
FRAMES = 30

# --- ITU formulas -------------------------------------------------------------

PQ_M1 = 2610 / 16384
PQ_M2 = 2523 / 4096 * 128
PQ_C1 = 3424 / 4096
PQ_C2 = 2413 / 4096 * 32
PQ_C3 = 2392 / 4096 * 32


def pq_inverse_eotf(nits):
    y = max(0.0, min(1.0, nits / 10000.0)) ** PQ_M1
    return ((PQ_C1 + PQ_C2 * y) / (1 + PQ_C3 * y)) ** PQ_M2


HLG_A = 0.17883277
HLG_B = 1 - 4 * HLG_A
HLG_C = 0.5 - HLG_A * math.log(4 * HLG_A)


def hlg_oetf(e):
    e = max(0.0, e)
    return math.sqrt(3 * e) if e <= 1 / 12 else HLG_A * math.log(12 * e - HLG_B) + HLG_C


def hlg_inverse_ootf(rgb_nits, peak=1000.0):
    gamma = 1.2 + 0.42 * math.log10(peak / 1000.0)
    yd = 0.2627 * rgb_nits[0] + 0.6780 * rgb_nits[1] + 0.0593 * rgb_nits[2]
    if yd <= 0:
        return (0.0, 0.0, 0.0)
    k = (yd / peak) ** ((1 - gamma) / gamma) / peak
    return tuple(k * c for c in rgb_nits)


# Apple Log (Apple Log Profile white paper; constants as published).
AL_R0 = -0.05641088
AL_RT = 0.01
AL_C = 47.28711236
AL_BETA = 0.00964052
AL_GAMMA = 0.08550479
AL_DELTA = 0.69336945


def apple_log_encode(r):
    if r >= AL_RT:
        return AL_GAMMA * math.log2(r + AL_BETA) + AL_DELTA
    if r >= AL_R0:
        return AL_C * (r - AL_R0) ** 2
    return 0.0


def bt709_to_2020_linear(rgb):
    # BT.2087 matrix (linear BT.709 -> linear BT.2020).
    m = ((0.6274, 0.3293, 0.0433), (0.0691, 0.9195, 0.0114), (0.0164, 0.0880, 0.8956))
    return tuple(sum(m[r][c] * rgb[c] for c in range(3)) for r in range(3))


def rgb_to_ycbcr10(rgb_signal):
    kr, kb = 0.2627, 0.0593
    kg = 1 - kr - kb
    r, g, b = (max(0.0, min(1.0, v)) for v in rgb_signal)
    y = kr * r + kg * g + kb * b
    cb = (b - y) / (2 * (1 - kb))
    cr = (r - y) / (2 * (1 - kr))
    return (round(64 + 876 * y), round(512 + 896 * cb), round(512 + 896 * cr))


# --- The pattern ---------------------------------------------------------------

GREYS = [0, 1, 10, 26, 100, 203, 400, 1000, 2000, 4000]  # cd/m2
BARS = [  # BT.709 primaries at HDR reference white (203 cd/m2), 75 % bars
    ("white75", (0.75, 0.75, 0.75)), ("yellow", (0.75, 0.75, 0.0)),
    ("cyan", (0.0, 0.75, 0.75)), ("green", (0.0, 0.75, 0.0)),
    ("magenta", (0.75, 0.0, 0.75)), ("red", (0.75, 0.0, 0.0)),
    ("blue", (0.0, 0.0, 0.75)), ("black", (0.0, 0.0, 0.0)),
]
WIDE = [  # BT.2020 colours outside BT.709 (linear BT.2020, times 100 cd/m2)
    ("r2020", (1.0, 0.0, 0.0)), ("g2020", (0.0, 1.0, 0.0)), ("b2020", (0.0, 0.0, 1.0)),
    ("orange2020", (1.0, 0.45, 0.0)), ("teal2020", (0.0, 0.8, 0.6)),
]


def patch_list():
    """(name, x, y, w, h, linear BT.2020 RGB in cd/m2)."""
    out = []
    pw = W // len(GREYS)  # 64
    for i, n in enumerate(GREYS):
        out.append((f"grey{n}", i * pw, 0, pw, 112, (float(n),) * 3))
    bw = W // len(BARS)  # 80
    for i, (name, rgb) in enumerate(BARS):
        # 75 % of BT.709 SDR at reference white: signal 0.75 -> linear (BT.1886)
        lin = tuple(203.0 * (v ** 2.4) for v in rgb)
        out.append((f"bar_{name}", i * bw, 112, bw, 112, bt709_to_2020_linear(lin)))
    ww = W // len(WIDE)  # 128
    for i, (name, rgb) in enumerate(WIDE):
        out.append((name, i * ww, 224, ww, 96, tuple(100.0 * v for v in rgb)))
    return out


def encode_patch(curve, nits):
    if curve == "pq":
        return tuple(pq_inverse_eotf(c) for c in nits)
    if curve == "hlg":
        clipped = tuple(min(c, 1000.0) for c in nits)
        scene = hlg_inverse_ootf(clipped, 1000.0)
        return tuple(hlg_oetf(e) for e in scene)
    raise ValueError(curve)


def frame_yuv(curve, ramp_curve=None):
    """One yuv420p10le frame of the pattern; the strip at the bottom is a signal ramp."""
    y = [0] * (W * H)
    u = [0] * ((W // 2) * (H // 2))
    v = [0] * ((W // 2) * (H // 2))
    patches = []
    for (name, x0, y0, pw, ph, nits) in patch_list():
        sig = encode_patch(curve, nits)
        code = rgb_to_ycbcr10(sig)
        patches.append({"name": name, "x": x0, "y": y0, "w": pw, "h": ph,
                        "nits": list(nits), "signal": list(sig), "codes": list(code)})
        for yy in range(y0, y0 + ph):
            row = yy * W
            for xx in range(x0, x0 + pw):
                y[row + xx] = code[0]
        for yy in range(y0 // 2, (y0 + ph) // 2):
            row = yy * (W // 2)
            for xx in range(x0 // 2, (x0 + pw) // 2):
                u[row + xx] = code[1]
                v[row + xx] = code[2]
    # Ramp strip: grey signal 0..1 across the width.
    for yy in range(320, H):
        for xx in range(W):
            y[yy * W + xx] = round(64 + 876 * xx / (W - 1))
    for yy in range(160, H // 2):
        for xx in range(W // 2):
            u[yy * (W // 2) + xx] = 512
            v[yy * (W // 2) + xx] = 512
    data = struct.pack(f"<{len(y)}H", *y) + struct.pack(f"<{len(u)}H", *u) + \
        struct.pack(f"<{len(v)}H", *v)
    return data, patches


def ffmpeg_encode(raw, out, x265_params, tags, extra=()):
    # The raw frames are BT.2020 Y'CbCr already: the input is tagged so, or
    # ffmpeg's format negotiation converts them from its default matrix to the
    # output's tags (it does since FFmpeg 7.1).
    cmd = ["ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
           "-f", "rawvideo", "-pix_fmt", "yuv420p10le", "-s", f"{W}x{H}", "-r", str(FPS),
           "-colorspace", "bt2020nc", "-color_range", "tv", "-color_primaries", "bt2020",
           "-i", "-", "-frames:v", str(FRAMES), "-c:v", "libx265", "-preset", "medium",
           "-x265-params", x265_params, "-pix_fmt", "yuv420p10le", "-tag:v", "hvc1",
           *tags, *extra, out]
    p = subprocess.run(cmd, input=raw * FRAMES, capture_output=True)
    if p.returncode != 0:
        sys.exit(f"ffmpeg failed for {out}: {p.stderr.decode()}")


# --- mp4 box editing (insert boxes into the video sample entry) ----------------

CONTAINERS = {b"moov", b"trak", b"mdia", b"minf", b"stbl"}


def _boxes(buf, start, end):
    i = start
    while i + 8 <= end:
        size, typ = struct.unpack(">I4s", buf[i:i + 8])
        hdr = 8
        if size == 1:
            size = struct.unpack(">Q", buf[i + 8:i + 16])[0]
            hdr = 16
        elif size == 0:
            size = end - i
        yield i, size, typ, hdr
        i += size


def insert_into_sample_entry(path, extra, drop=()):
    """Appends `extra` (bytes of whole boxes) to the hvc1 sample entry and
    removes child boxes named in `drop`; fixes the sizes on the way up. The
    moov must come after mdat (ffmpeg's default), so no chunk offset moves."""
    buf = bytearray(open(path, "rb").read())
    top = list(_boxes(buf, 0, len(buf)))
    names = [t for (_, _, t, _) in top]
    if names.index(b"moov") < names.index(b"mdat"):
        raise SystemExit("moov before mdat: chunk offsets would move")

    def edit(start, end, chain):
        for (off, size, typ, hdr) in list(_boxes(buf, start, end)):
            if typ in CONTAINERS:
                delta = edit(off + hdr, off + size, chain + [off])
                if delta is not None:
                    return delta
            if typ == b"stsd":
                # full box (4) + entry count (4), then the sample entries
                for (eoff, esize, etyp, ehdr) in _boxes(buf, off + 16, off + size):
                    if etyp != b"hvc1":
                        continue
                    body_start = eoff + ehdr + 78  # VisualSampleEntry fields
                    removed = 0
                    for (coff, csize, ctyp, _) in reversed(list(_boxes(buf, body_start, eoff + esize))):
                        if ctyp in drop:
                            del buf[coff:coff + csize]
                            removed += csize
                    at = eoff + esize - removed
                    buf[at:at] = extra
                    delta = len(extra) - removed
                    for o in chain + [off, eoff]:
                        s = struct.unpack(">I", buf[o:o + 4])[0]
                        buf[o:o + 4] = struct.pack(">I", s + delta)
                    return delta
        return None

    if edit(0, len(buf), []) is None:
        raise SystemExit(f"no hvc1 sample entry in {path}")
    open(path, "wb").write(bytes(buf))


def hvcc_without_sei(path):
    """The file's hvcC box rebuilt without its SEI arrays (NAL types 39 / 40)."""
    b = open(path, "rb").read()
    i = b.find(b"hvcC")
    size = struct.unpack(">I", b[i - 4:i])[0]
    c = b[i + 4:i - 4 + size]
    head, n, p, arrays = c[:22], c[22], 23, []
    for _ in range(n):
        t = c[p] & 0x3F
        count = struct.unpack(">H", c[p + 1:p + 3])[0]
        q = p + 3
        for _ in range(count):
            q += 2 + struct.unpack(">H", c[q:q + 2])[0]
        if t not in (39, 40):
            arrays.append(c[p:q])
        p = q
    return box(b"hvcC", head + bytes([len(arrays)]) + b"".join(arrays))


def box(typ, payload):
    return struct.pack(">I4s", 8 + len(payload), typ) + payload


def mdcv_box():
    # SMPTE ST 2086 (ISO/IEC 23001-8 order: G, B, R; x, y in 0.00002 units;
    # luminance in 0.0001 cd/m2): P3-D65 primaries, 1000 cd/m2 peak, 0.0001 black.
    p = struct.pack(">HHHHHHHHII", 13250, 34500, 7500, 3000, 34000, 16000,
                    15635, 16450, 10000000, 1)
    return box(b"mdcv", p)


def clli_box(max_cll, max_fall):
    return box(b"clli", struct.pack(">HH", max_cll, max_fall))


def dvvc_box(profile=8, level=3, compat=4):
    # Dolby Vision configuration record (ETSI GS CCM 001 / Dolby ISOBMFF spec).
    b0 = 1  # dv_version_major
    b1 = 0  # minor
    v = (profile << 9) | (level << 3) | (1 << 2) | (0 << 1) | 1  # rpu, no el, bl
    rest = bytes([compat << 4]) + bytes(19)
    return box(b"dvvC", bytes([b0, b1]) + struct.pack(">H", v) + rest)


# --- main -------------------------------------------------------------------------

def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    meta = {"width": W, "height": H, "fps": FPS, "frames": FRAMES, "clips": {}}
    tags_hlg = ["-color_primaries", "bt2020", "-color_trc", "arib-std-b67",
                "-colorspace", "bt2020nc", "-color_range", "tv"]
    tags_pq = ["-color_primaries", "bt2020", "-color_trc", "smpte2084",
               "-colorspace", "bt2020nc", "-color_range", "tv"]
    base = "qp=4:keyint=30:repeat-headers=1:aud=0:log-level=error"
    vui_hlg = "colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc:range=limited"
    vui_pq = "colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:range=limited"
    sei = ("master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)"
           "L(10000000,1):max-cll=1000,400:hdr10=1")

    raw_hlg, p_hlg = frame_yuv("hlg")
    raw_pq, p_pq = frame_yuv("pq")
    ffmpeg_encode(raw_hlg, f"{out}/hlg10.mp4", f"{base}:{vui_hlg}", tags_hlg)
    meta["clips"]["hlg10.mp4"] = {"curve": "hlg", "patches": p_hlg}
    ffmpeg_encode(raw_pq, f"{out}/pq10.mp4", f"{base}:{vui_pq}:{sei}", tags_pq)
    meta["clips"]["pq10.mp4"] = {"curve": "pq", "patches": p_pq, "masterPeak": 1000,
                                 "maxCll": 1000, "maxFall": 400}
    sei4000 = ("master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)"
               "L(40000000,50):max-cll=4000,400:hdr10=1")
    ffmpeg_encode(raw_pq, f"{out}/pq10_4000.mp4", f"{base}:{vui_pq}:{sei4000}", tags_pq)
    meta["clips"]["pq10_4000.mp4"] = {"curve": "pq", "patches": p_pq, "masterPeak": 4000,
                                      "maxCll": 4000, "maxFall": 400}
    # The HDR10 SEI in the access units only (the hvcC rebuilt without it), as
    # phone encoders write it.
    ffmpeg_encode(raw_pq, f"{out}/pq10_au.mp4", f"{base}:{vui_pq}:{sei}", tags_pq)
    insert_into_sample_entry(f"{out}/pq10_au.mp4", hvcc_without_sei(f"{out}/pq10_au.mp4"),
                             drop=(b"hvcC",))
    meta["clips"]["pq10_au.mp4"] = {"curve": "pq", "patches": p_pq, "masterPeak": 1000,
                                    "maxCll": 1000, "maxFall": 400}
    ffmpeg_encode(raw_pq, f"{out}/pq10_box.mp4", f"{base}:{vui_pq}", tags_pq)
    insert_into_sample_entry(f"{out}/pq10_box.mp4", mdcv_box() + clli_box(1000, 400))
    meta["clips"]["pq10_box.mp4"] = {"curve": "pq", "patches": p_pq, "masterPeak": 1000,
                                     "maxCll": 1000, "maxFall": 400}
    ffmpeg_encode(raw_pq, f"{out}/pq10_vui.mp4", f"{base}:{vui_pq}", [],
                  ["-movflags", "-write_colr"])
    insert_into_sample_entry(f"{out}/pq10_vui.mp4", b"", drop=(b"colr",))
    meta["clips"]["pq10_vui.mp4"] = {"curve": "pq", "patches": p_pq}
    ffmpeg_encode(raw_hlg, f"{out}/dv84.mp4", f"{base}:{vui_hlg}", tags_hlg)
    insert_into_sample_entry(f"{out}/dv84.mp4", dvvc_box())
    meta["clips"]["dv84.mp4"] = {"curve": "hlg", "patches": p_hlg, "dolbyVision": 8}

    # SDR control: BT.709 bars and greys.
    p = subprocess.run(["ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-f", "lavfi",
                        "-i", f"smptehdbars=size={W}x{H}:rate={FPS}", "-frames:v", str(FRAMES),
                        "-vf", "setparams=colorspace=bt709:color_primaries=bt709:"
                        "color_trc=bt709:range=tv", "-c:v", "libx264", "-qp", "4",
                        "-pix_fmt", "yuv420p", f"{out}/sdr709.mp4"],
                       capture_output=True)
    if p.returncode != 0:
        sys.exit(p.stderr.decode())
    meta["clips"]["sdr709.mp4"] = {"curve": "sdr"}

    # Apple Log signal (BT.2020 primaries, scene light; 0.18 = mid grey) for the
    # Apple encoder tool: the grey scale as reflectance 0 .. 8.
    al = []
    refl = [0.0, 0.01, 0.05, 0.18, 0.5, 1.0, 2.0, 4.0, 8.0, 12.0]
    pw = W // len(refl)
    ycodes = [0] * (W * H)
    for i, r in enumerate(refl):
        s = apple_log_encode(r)
        c = rgb_to_ycbcr10((s, s, s))
        al.append({"name": f"refl{r}", "x": i * pw, "y": 0, "w": pw, "h": H,
                   "reflectance": r, "signal": [s, s, s], "codes": list(c)})
        for yy in range(H):
            for xx in range(i * pw, (i + 1) * pw):
                ycodes[yy * W + xx] = c[0]
    chroma = [512] * ((W // 2) * (H // 2))
    with open(f"{out}/applelog_signal.yuv", "wb") as f:
        f.write(struct.pack(f"<{len(ycodes)}H", *ycodes) +
                struct.pack(f"<{len(chroma)}H", *chroma) * 2)
    meta["clips"]["applelog"] = {"curve": "appleLog", "patches": al}

    with open(f"{out}/patches.json", "w") as f:
        json.dump(meta, f, indent=1)
    print("clips in", out)


if __name__ == "__main__":
    main()
