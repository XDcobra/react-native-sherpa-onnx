#!/usr/bin/env python3
"""Generates the bundled colour-probe clips of the GPU compositor (G3).

Each clip is one key frame with a 4 x 4 grid of flat colour patches, encoded
with the colour tags of one (codec, bit depth, matrix, range) case. The
Android probe decodes a clip through the same decoder and SurfaceTexture path
as a real stream with those tags and measures what the driver's external
sampler returns (compose/ExternalColour.h).

The first nine patches are mid-gamut under every candidate matrix and range
(the affine fit); the last seven are the stream's own 100 % colour bars and a
75 % red, which show whether undoing the driver matrix recovers saturated
colours or whether the driver clipped them.

The expected codes per patch come from an independent decode of the encoded
bitstream (ffmpeg), not from the values written, so encoder rounding cannot
leak into the probe.

Writes android/src/main/cpp/video/compose/probe/ProbeClipData.cpp. Needs
ffmpeg with libx264, libx265 and libvpx-vp9. Run from anywhere:
  python3 scripts/compose/make_probe_clips.py
"""

import json
import os
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
OUT = os.path.join(ROOT, "android/src/main/cpp/video/compose/probe/ProbeClipData.cpp")

# Normalised (Y', Cb, Cr): Y' 0..1, Cb / Cr -0.5..0.5.
FIT = [
    (0.12, 0.0, 0.0),
    (0.50, 0.0, 0.0),
    (0.88, 0.0, 0.0),
    (0.50, -0.18, 0.0),
    (0.50, 0.18, 0.0),
    (0.50, 0.0, -0.18),
    (0.50, 0.0, 0.18),
    (0.50, 0.18, 0.18),
    (0.50, -0.18, -0.18),
]
CHECK_RGB = [
    (1.0, 0.0, 0.0),
    (0.0, 1.0, 0.0),
    (0.0, 0.0, 1.0),
    (0.0, 1.0, 1.0),
    (1.0, 0.0, 1.0),
    (1.0, 1.0, 0.0),
    (0.75, 0.0, 0.0),
]

KR_KB = {"bt601": (0.299, 0.114), "bt709": (0.2126, 0.0722), "bt2020": (0.2627, 0.0593)}
# H.273 matrix / primaries / transfer codes and the ffmpeg names.
TAGS = {
    "bt601": dict(matrix=6, primaries=6, transfer=6, ff=("smpte170m", "smpte170m", "smpte170m")),
    "bt709": dict(matrix=1, primaries=1, transfer=1, ff=("bt709", "bt709", "bt709")),
    "bt2020": dict(matrix=9, primaries=9, transfer=14, ff=("bt2020nc", "bt2020", "bt2020-10")),
    "bt2020-hlg": dict(matrix=9, primaries=9, transfer=18, ff=("bt2020nc", "bt2020", "arib-std-b67")),
    "untagged": dict(matrix=2, primaries=2, transfer=2, ff=None),
}


def rgb_to_yuv(rgb, matrix):
    kr, kb = KR_KB[matrix]
    kg = 1.0 - kr - kb
    r, g, b = rgb
    y = kr * r + kg * g + kb * b
    return (y, (b - y) / (2 * (1 - kb)), (r - y) / (2 * (1 - kr)))


def to_codes(yuv, full, bits):
    s = 1 << (bits - 8)
    if full:
        top = (1 << bits) - 1
        return (round(yuv[0] * top), round(yuv[1] * top + 128 * s), round(yuv[2] * top + 128 * s))
    return (round(16 * s + yuv[0] * 219 * s), round(128 * s + yuv[1] * 224 * s),
            round(128 * s + yuv[2] * 224 * s))


def clamp(v, bits):
    return max(0, min((1 << bits) - 1, v))


def run(cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def ffprobe_json(path, entries, extra=()):
    out = subprocess.run(["ffprobe", "-v", "error", *extra, "-of", "json", "-show_" + entries, path],
                         check=True, capture_output=True, text=True).stdout
    return json.loads(out)


def hexdump_bytes(text):
    """Parses ffprobe's -show_data hexdump (offset: 8 groups of 4 hex digits)."""
    data = bytearray()
    for line in text.strip().splitlines():
        parts = line.split(":", 1)
        if len(parts) != 2:
            continue
        hexpart = parts[1][:40]
        data += bytes.fromhex(hexpart.replace(" ", ""))
    return bytes(data)


def make_clip(tmp, codec, bits, tag, full, width, height):
    grid_w, grid_h = width // 4, height // 4
    if tag == "untagged":
        # The SDK reads untagged streams as BT.601 below 720 rows, BT.709 above.
        matrix = "bt709" if height >= 720 else "bt601"
    else:
        matrix = "bt2020" if tag.startswith("bt2020") else tag
    patches = [to_codes(c, full, bits) for c in FIT]
    patches += [to_codes(rgb_to_yuv(rgb, matrix), full, bits) for rgb in CHECK_RGB]
    patches = [tuple(clamp(v, bits) for v in p) for p in patches]
    # Raw 4:2:0 frame (planar, 8-bit or 10-bit little endian).
    ys = [[0] * width for _ in range(height)]
    us = [[0] * (width // 2) for _ in range(height // 2)]
    vs = [[0] * (width // 2) for _ in range(height // 2)]
    for i, (y, u, v) in enumerate(patches):
        px, py = (i % 4) * grid_w, (i // 4) * grid_h
        for r in range(py, py + grid_h):
            for c in range(px, px + grid_w):
                ys[r][c] = y
        for r in range(py // 2, (py + grid_h) // 2):
            for c in range(px // 2, (px + grid_w) // 2):
                us[r][c] = u
                vs[r][c] = v
    fmt = "B" if bits == 8 else "<H"
    raw = bytearray()
    for plane in (ys, us, vs):
        for row in plane:
            for val in row:
                raw += struct.pack(fmt, val)
    name = f"{codec}-{bits}-{tag}-{'full' if full else 'limited'}-{height}"
    yuv_path = os.path.join(tmp, name + ".yuv")
    with open(yuv_path, "wb") as f:
        f.write(raw)
    pix = "yuv420p" if bits == 8 else "yuv420p10le"
    ext = "webm" if codec == "vp9" else "mp4"
    enc_path = os.path.join(tmp, name + "." + ext)
    cmd = ["ffmpeg", "-y", "-hide_banner", "-f", "rawvideo", "-pix_fmt", pix, "-s", f"{width}x{height}",
           "-r", "30", "-i", yuv_path, "-frames:v", "1"]
    # Tags go into the bitstream with the *_metadata filters: an encoder-side
    # -colorspace makes ffmpeg convert the pixels, and the probe needs the
    # written codes untouched.
    t = TAGS[tag]
    meta = []
    if codec in ("h264", "hevc") and t["ff"] is not None:
        meta = [f"{codec}_metadata=colour_primaries={t['primaries']}"
                f":transfer_characteristics={t['transfer']}"
                f":matrix_coefficients={t['matrix']}"
                f":video_full_range_flag={1 if full else 0}"]
    elif codec == "vp9" and t["ff"] is not None:
        vp9_cs = {6: "bt601", 1: "bt709", 9: "bt2020"}[t["matrix"]]
        meta = [f"vp9_metadata=color_space={vp9_cs}:color_range={'pc' if full else 'tv'}"]
    if codec == "h264":
        # No keyint=1: x264 marks intra-only streams with constraint_set3,
        # which the MediaTek decoder rejects as an intra profile.
        cmd += ["-c:v", "libx264", "-profile:v", "high", "-level", "3.0", "-qp", "4", "-pix_fmt", pix,
                "-x264-params", "bframes=0",
                "-bsf:v", ",".join(["filter_units=remove_types=6"] + meta)]
    elif codec == "hevc":
        cmd += ["-c:v", "libx265", "-pix_fmt", pix, "-tag:v", "hvc1",
                "-x265-params", "qp=4:bframes=0:info=0:log-level=error",
                "-bsf:v", ",".join(["filter_units=remove_types=39"] + meta)]
        # A keyint=1 stream would signal an intra (RExt) profile, which
        # hardware decoders that list Main / Main10 reject.
        cmd += ["-profile:v", "main10" if bits == 10 else "main"]
    else:
        cmd += ["-c:v", "libvpx-vp9", "-pix_fmt", pix, "-crf", "4", "-b:v", "0", "-g", "1"]
        if meta:
            cmd += ["-bsf:v", ",".join(meta)]
    cmd += [enc_path]
    run(cmd)
    # The independent decode: patch interior means (4-pixel margin).
    dec_path = os.path.join(tmp, name + ".dec.yuv")
    # Native decoder output, no conversion (no -pix_fmt: the scaler would
    # convert a full-range stream to limited).
    got = ffprobe_json(enc_path, "streams", ("-select_streams", "v:0"))["streams"][0]
    if got["pix_fmt"] not in (pix, "yuvj420p"):
        sys.exit(f"{name}: decodes as {got['pix_fmt']}")
    run(["ffmpeg", "-y", "-hide_banner", "-i", enc_path, "-f", "rawvideo", dec_path])
    with open(dec_path, "rb") as f:
        dec = f.read()
    step = 1 if bits == 8 else 2

    def sample(plane_off, plane_w, x, y):
        o = plane_off + (y * plane_w + x) * step
        return dec[o] if bits == 8 else struct.unpack_from("<H", dec, o)[0]

    cw, ch = width // 2, height // 2
    u_off = width * height * step
    v_off = u_off + cw * ch * step
    expected = []
    margin = 4
    for i in range(len(patches)):
        px, py = (i % 4) * grid_w, (i // 4) * grid_h
        acc = [0.0, 0.0, 0.0]
        n = 0
        for r in range(py + margin, py + grid_h - margin):
            for c in range(px + margin, px + grid_w - margin):
                acc[0] += sample(0, width, c, r)
                acc[1] += sample(u_off, cw, c // 2, r // 2)
                acc[2] += sample(v_off, cw, c // 2, r // 2)
                n += 1
        expected.append(tuple(a / n for a in acc))
    # What the SDK's demuxer hands a decoder: the extradata and one packet.
    streams = ffprobe_json(enc_path, "streams", ("-show_data", "-select_streams", "v:0"))
    extradata = hexdump_bytes(streams["streams"][0].get("extradata", ""))
    packets = ffprobe_json(enc_path, "packets", ("-show_data", "-select_streams", "v:0"))
    pkts = packets["packets"]
    if len(pkts) != 1:
        sys.exit(f"{name}: expected one packet, got {len(pkts)}")
    sample_bytes = hexdump_bytes(pkts[0]["data"])
    return dict(name=name, codec=codec, bits=bits, tag=tag, full=full, width=width, height=height,
                config=extradata, sample=sample_bytes, expected=expected, written=patches,
                grid=(grid_w, grid_h), size=os.path.getsize(enc_path))


def make_detail_clip(tmp, codec, bits, size, frames=1):
    """A few textured frames (testsrc2) encoded the way real encoders do
    (rate control with adaptive QP, B-frames), tagged BT.2020, with every code
    of every frame from an independent decode: do the decoder and the
    SurfaceTexture path reproduce a real 10-bit stream to the code? Flat
    patches only show the response."""
    name = f"{codec}-{bits}-detail-{size}"
    pix = "yuv420p" if bits == 8 else "yuv420p10le"
    ext = "webm" if codec == "vp9" else "mp4"
    enc_path = os.path.join(tmp, name + "." + ext)
    w, h = size, size * 3 // 4
    cmd = ["ffmpeg", "-y", "-hide_banner", "-f", "lavfi", "-i", f"testsrc2=s={w}x{h}:r=30",
           "-frames:v", str(frames), "-pix_fmt", pix, "-g", "30"]
    if codec == "hevc":
        cmd += ["-c:v", "libx265", "-tag:v", "hvc1", "-profile:v", "main10" if bits == 10 else "main",
                "-x265-params", "bframes=2:info=0:log-level=error",
                "-bsf:v", "filter_units=remove_types=39,hevc_metadata=colour_primaries=9"
                ":transfer_characteristics=14:matrix_coefficients=9:video_full_range_flag=0"]
    else:
        cmd += ["-c:v", "libvpx-vp9", "-crf", "30", "-b:v", "0",
                "-bsf:v", "vp9_metadata=color_space=bt2020:color_range=tv"]
    run(cmd + [enc_path])
    dec_path = os.path.join(tmp, name + ".dec.yuv")
    run(["ffmpeg", "-y", "-hide_banner", "-i", enc_path, "-f", "rawvideo", dec_path])
    with open(dec_path, "rb") as f:
        dec = f.read()
    step = 2 if bits > 8 else 1
    n = len(dec) // step
    codes = [struct.unpack_from("<H", dec, i * 2)[0] if step == 2 else dec[i] for i in range(n)]
    frame_codes = w * h + 2 * (w // 2) * (h // 2)
    if n != frame_codes * frames:
        sys.exit(f"{name}: decoded {n} codes, expected {frame_codes * frames}")
    streams = ffprobe_json(enc_path, "streams", ("-show_data", "-select_streams", "v:0"))
    extradata = hexdump_bytes(streams["streams"][0].get("extradata", ""))
    pkts = ffprobe_json(enc_path, "packets", ("-show_data", "-select_streams", "v:0"))["packets"]
    tb = streams["streams"][0]["time_base"].split("/")
    us = lambda t: round(int(t) * int(tb[0]) * 1_000_000 / int(tb[1]))
    packets = [dict(data=hexdump_bytes(p["data"]), pts=us(p["pts"]),
                    key="K" in p.get("flags", "")) for p in pkts]
    return dict(name=name, codec=codec, bits=bits, width=w, height=h, config=extradata,
                packets=packets, frames=frames, codes=codes)


def c_u16(name, data):
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(str(v) for v in data[i:i + 16]) + ",")
    return f"const uint16_t {name}[] = {{\n" + "\n".join(lines) + "\n};\n"


def c_bytes(name, data):
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    body = "\n".join(lines) if lines else "    0x00,"
    return f"const uint8_t {name}[] = {{\n{body}\n}};\n"


def main():
    specs = []
    for codec in ("h264", "hevc", "vp9"):
        for tag in ("bt601", "bt709", "bt2020"):
            for full in (False, True):
                specs.append((codec, 8, tag, full, 128, 128))
        specs.append((codec, 8, "untagged", False, 128, 128))
        if codec != "vp9":
            specs.append((codec, 8, "untagged", False, 1280, 720))
    specs.append(("hevc", 10, "bt2020", False, 128, 128))
    specs.append(("hevc", 10, "bt2020-hlg", False, 128, 128))
    specs.append(("hevc", 10, "untagged", False, 128, 128))
    specs.append(("vp9", 10, "bt2020", False, 128, 128))
    clips = []
    details = []
    with tempfile.TemporaryDirectory() as tmp:
        for codec in ("hevc", "vp9"):
            details.append(make_detail_clip(tmp, codec, 10, 128))
        for s in specs:
            clips.append(make_clip(tmp, *s))
            c = clips[-1]
            dev = max(abs(e[k] - w[k]) for e, w in zip(c["expected"], c["written"]) for k in range(3))
            print(f"{c['name']}: {c['size']} bytes, max |decoded - written| {dev:.2f} codes",
                  file=sys.stderr)
    out = []
    out.append("// Generated by scripts/compose/make_probe_clips.py. Do not edit.\n")
    out.append("// The colour-probe clips (compose/probe/ProbeClips.h).\n\n")
    out.append('#include "compose/probe/ProbeClips.h"\n\n')
    out.append("namespace sherpa_onnx {\nnamespace video {\nnamespace compose {\n\nnamespace {\n\n")
    codec_enum = {"h264": "VideoCodec::H264", "hevc": "VideoCodec::Hevc", "vp9": "VideoCodec::Vp9"}
    for i, c in enumerate(clips):
        out.append(c_bytes(f"kConfig{i}", c["config"]))
        out.append(c_bytes(f"kSample{i}", c["sample"]))
        out.append(f"const ProbePatch kPatches{i}[] = {{\n")
        gw, gh = c["grid"]
        for j, (e, w) in enumerate(zip(c["expected"], c["written"])):
            x, y = (j % 4) * gw, (j // 4) * gh
            fit = "true" if j < len(FIT) else "false"
            out.append(f"    {{{x}, {y}, {gw}, {gh}, {{{e[0]:.4f}f, {e[1]:.4f}f, {e[2]:.4f}f}}, {fit}}},"
                       f"  // written {w[0]} {w[1]} {w[2]}\n")
        out.append("};\n\n")
    out.append("const ProbeClip kClips[] = {\n")
    for i, c in enumerate(clips):
        t = TAGS[c["tag"]]
        rng = 0 if c["tag"] == "untagged" else (2 if c["full"] else 1)
        out.append(f'    {{"{c["name"]}", {codec_enum[c["codec"]]}, {c["width"]}, {c["height"]}, {c["bits"]}, '
                   f'{{{t["primaries"]}, {t["transfer"]}, {t["matrix"]}, {rng}}}, '
                   f'kConfig{i}, {len(c["config"])}, kSample{i}, {len(c["sample"])}, '
                   f'kPatches{i}, {len(c["expected"])}}},\n')
    out.append("};\n\n")
    for i, d in enumerate(details):
        out.append(c_bytes(f"kDetailConfig{i}", d["config"]))
        for j, pk in enumerate(d["packets"]):
            out.append(c_bytes(f"kDetailPacket{i}_{j}", pk["data"]))
        out.append(f"const ProbePacket kDetailPackets{i}[] = {{\n")
        for j, pk in enumerate(d["packets"]):
            out.append(f"    {{kDetailPacket{i}_{j}, {len(pk['data'])}, {pk['pts']}, "
                       f"{'true' if pk['key'] else 'false'}}},\n")
        out.append("};\n")
        out.append(c_u16(f"kDetailCodes{i}", d["codes"]))
    out.append("const ProbeDetailClip kDetails[] = {\n")
    for i, d in enumerate(details):
        out.append(f'    {{"{d["name"]}", {codec_enum[d["codec"]]}, {d["width"]}, {d["height"]}, {d["bits"]}, '
                   f'kDetailConfig{i}, {len(d["config"])}, kDetailPackets{i}, {len(d["packets"])}, '
                   f'{d["frames"]}, kDetailCodes{i}}},\n')
    out.append("};\n\n}  // namespace\n\n")
    out.append("const ProbeDetailClip* ProbeDetailClips(int* count) {\n"
               "  *count = static_cast<int>(sizeof(kDetails) / sizeof(kDetails[0]));\n"
               "  return kDetails;\n}\n\n")
    out.append("const ProbeClip* ProbeClips(int* count) {\n"
               "  *count = static_cast<int>(sizeof(kClips) / sizeof(kClips[0]));\n"
               "  return kClips;\n}\n\n")
    out.append("}  // namespace compose\n}  // namespace video\n}  // namespace sherpa_onnx\n")
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w") as f:
        f.write("".join(out))
    total = sum(len(c["config"]) + len(c["sample"]) for c in clips)
    print(f"wrote {OUT}: {len(clips)} clips, {total} bytes of bitstream", file=sys.stderr)


if __name__ == "__main__":
    main()
