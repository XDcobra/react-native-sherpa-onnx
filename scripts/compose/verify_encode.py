#!/usr/bin/env python3
"""G4 verifier: checks the compositor's encoder outputs against their sources,
with ffprobe / ffmpeg only (nothing of the SDK).

  verify_encode.py OUT_DIR FIXTURE_DIR [FIXTURE_DIR ...] [--json SUMMARY]

OUT_DIR holds <case>.json (what the harness did: source frames, output pts,
encoder, input mode) and <case>.mp4. Per case with result "ok":
- frame count = the frames pushed (the harness takes source frames
  [start, start + count) in presentation order);
- output pts = source pts - first kept pts (<= 1 us), dts monotonic;
- per-frame content: PSNR-Y of every output frame against its source frame
  (ffmpeg's psnr filter), and a content match (each output frame's luma
  thumbnail is closest to its own source frame among +-3 neighbours);
- colour tags, separately: the bitstream VUI (ffprobe frame fields, from the
  SPS) and the container `colr` atom (read from the file's boxes);
- the sample entry (avc1 / hvc1), profile, pix_fmt.
Cases with result "refused" are reported with their reason (the expected
outcome of the 10-bit refusal cases). Exit code 1 when an "ok" case fails.
"""
import json
import os
import struct
import subprocess
import tempfile
import sys

PSNR_MIN = 30.0      # dB, worst frame (8-bit RGB round trip + a hardware encoder)
PSNR_MEAN = 34.0     # dB
# The colour check: each file converted to RGB with the matrix its own tags
# state (what a player shows), averaged over 64x36 areas, compared per frame.
# Coding noise averages out; a matrix or range mismatch between the pixels
# and their tags is a systematic shift that does not (G4: a BT.601 converter
# tagged BT.709 was 9-14 codes off on the 1080p clip).
# Hard-edged saturated clips shift even through a lossless 8-bit YUV -> RGB ->
# YUV 4:2:0 round trip (chroma interpolation leaves the RGB cube and clips,
# G0), so the bound is above that round trip's own shift (ffmpeg, lossless,
# the source's matrix): what the output adds is judged.
RGB_MEAN_MAX = 3.0   # codes (0..255) above the reference round trip, mean over frames
RGB_FRAME_MAX = 4.0  # codes above it, worst frame
PTS_TOL_US = 1


def run(cmd):
    return subprocess.run(cmd, check=True, capture_output=True).stdout


def probe(path):
    j = json.loads(run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                        "stream=codec_name,codec_tag_string,profile,pix_fmt,width,height,time_base:"
                        "packet=pts,dts,flags", "-of", "json", path]))
    st = j["streams"][0]
    num, den = (int(x) for x in st["time_base"].split("/"))
    pk = [(round(int(p["pts"]) * num * 1e6 / den), round(int(p["dts"]) * num * 1e6 / den))
          for p in j.get("packets", []) if "pts" in p and "dts" in p]
    vui = json.loads(run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-read_intervals",
                          "%+#1", "-show_entries",
                          "frame=color_space,color_primaries,color_transfer,color_range",
                          "-of", "json", path])).get("frames", [{}])
    return st, pk, (vui[0] if vui else {})


def colr_atom(path):
    """The mp4 `colr` nclx box: (primaries, transfer, matrix, full_range) or None."""
    data = open(path, "rb").read()
    i = data.find(b"colr")
    while i >= 4:
        kind = data[i + 4:i + 8]
        if kind == b"nclx":
            p, t, m = struct.unpack(">HHH", data[i + 8:i + 14])
            return {"primaries": p, "transfer": t, "matrix": m, "full": data[i + 14] >> 7}
        i = data.find(b"colr", i + 4)
    return None


def thumbs(path, select=None, n=None):
    vf = "scale=32:18:flags=area,format=gray"
    if select is not None:
        vf = f"select='between(n\\,{select[0]}\\,{select[1]})'," + vf
    raw = run(["ffmpeg", "-v", "error", "-i", path, "-vf", vf, "-fps_mode", "passthrough", "-f", "rawvideo",
               "-"])
    return [raw[k:k + 576] for k in range(0, len(raw), 576)][:n]


def psnr_frames(out, src, start, count):
    """Per-frame PSNR-Y of out vs source frames [start, start + count)."""
    fc = (f"[1:v]select='between(n\\,{start}\\,{start + count - 1})',setpts=N/TB[ref];"
          f"[0:v]setpts=N/TB[o];[o][ref]psnr=stats_file=-")
    txt = subprocess.run(["ffmpeg", "-v", "error", "-i", out, "-i", src, "-filter_complex", fc,
                          "-f", "null", "-"], capture_output=True, text=True).stdout
    vals = []
    for line in txt.splitlines():
        for tok in line.split():
            if tok.startswith("psnr_y:"):
                v = tok.split(":", 1)[1]
                vals.append(200.0 if v == "inf" else float(v))
    return vals


MATRIX = {"bt709": "bt709", "smpte170m": "bt601", "bt470bg": "bt601", "bt2020nc": "bt2020"}


def tag_matrix(path, height):
    """The matrix a player applies: the stream's tag, else BT.709 for HD, BT.601 for SD."""
    j = json.loads(run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-read_intervals",
                        "%+#1", "-show_entries", "frame=color_space", "-of", "json", path]))
    cs = (j.get("frames") or [{}])[0].get("color_space")
    return MATRIX.get(cs, "bt709" if height >= 720 else "bt601")


def rgb_thumbs(path, matrix, select=None):
    vf = f"scale=in_color_matrix={matrix}:in_range=tv,format=gbrp,scale=64:36:flags=area,format=rgb24"
    if select is not None:
        vf = f"select='between(n\\,{select[0]}\\,{select[1]})'," + vf
    raw = run(["ffmpeg", "-v", "error", "-i", path, "-vf", vf, "-fps_mode", "passthrough", "-f",
               "rawvideo", "-"])
    n = 64 * 36 * 3
    return [raw[k:k + n] for k in range(0, len(raw), n)]


_REF = {}


def reference_shift(src, start, count, matrix):
    """rgb_shift of a lossless reference round trip of the same frames (cached)."""
    key = (src, start, count, matrix)
    if key not in _REF:
        fd, tmp = tempfile.mkstemp(suffix=".mkv")
        os.close(fd)
        vf = (f"select='between(n\\,{start}\\,{start + count - 1})',setpts=N/TB,"
              f"scale=in_color_matrix={matrix}:in_range=tv,format=gbrp,"
              f"scale=out_color_matrix={matrix}:out_range=tv,format=yuv420p")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", src, "-vf", vf, "-c:v", "ffv1", tmp],
                       check=True)
        _REF[key] = rgb_shift(tmp, src, start, count, matrix, matrix)
        os.unlink(tmp)
    return _REF[key]


def rgb_shift(out, src, start, count, out_matrix, src_matrix):
    """Per-frame mean absolute RGB difference of the area-averaged pictures."""
    o = rgb_thumbs(out, out_matrix)
    r = rgb_thumbs(src, src_matrix, (start, start + count - 1))
    return [sum(abs(a - b) for a, b in zip(x, y)) / len(x) for x, y in zip(o, r)]


def find(name, dirs):
    for d in dirs:
        p = os.path.join(d, name)
        if os.path.exists(p):
            return p
    return None


def check(case, out_dir, dirs):
    r = {"name": case["name"], "result": case["result"], "why": case.get("why", "")}
    for k in ("encoder", "decoder", "input", "decodePath", "fps", "configAfterFrames",
              "configByFlush", "compensated", "probe", "serial", "ms", "presentMs", "waitMs",
              "maxInFlight", "acquireMs", "renderMs"):
        if k in case:
            r[k] = case[k]
    if case["result"] != "ok":
        return r, case["result"] == "fail"
    out = os.path.join(out_dir, case.get("file", case["name"] + ".mp4"))
    src = find(case["fixture"], dirs)
    st, pk, vui = probe(out)
    r["stream"] = {k: st.get(k) for k in ("codec_name", "codec_tag_string", "profile", "pix_fmt",
                                          "width", "height")}
    r["vui"] = vui
    r["colr"] = colr_atom(out)
    errors = []
    expected = [p - case["srcPts"][0] for p in case["srcPts"]]
    pts = sorted(p for p, _ in pk)
    r["frames"] = len(pts)
    if len(pts) != case["count"]:
        errors.append(f"frames {len(pts)} != {case['count']}")
    else:
        worst = max(abs(a - b) for a, b in zip(pts, expected)) if pts else 0
        r["ptsMaxErrUs"] = worst
        # WebM / Matroska store milliseconds: 0.5 ms of rounding is the container's.
        tol = 500 if out.endswith((".webm", ".mkv")) else PTS_TOL_US
        if worst > tol:
            errors.append(f"pts off by {worst} us")
    dts = [d for _, d in pk]
    if any(b < a for a, b in zip(dts, dts[1:])):
        errors.append("dts not monotonic")
    if case["codec"] == "vp9":
        if st.get("codec_name") != "vp9":
            errors.append(f"codec {st.get('codec_name')}")
    else:
        expect_tag = "hvc1" if case["codec"] == "hevc" else "avc1"
        if st.get("codec_tag_string") != expect_tag:
            errors.append(f"sample entry {st.get('codec_tag_string')} (want {expect_tag})")
    if case.get("bits", 8) == 10:
        if "10" not in (st.get("pix_fmt") or "") or st.get("profile") != "Main 10":
            errors.append(f"10-bit output is {st.get('profile')} / {st.get('pix_fmt')}")
    if src:
        ps = psnr_frames(out, src, case["start"], case["count"])
        if ps:
            r["psnrY"] = {"min": round(min(ps), 2), "mean": round(sum(ps) / len(ps), 2), "n": len(ps)}
            if min(ps) < PSNR_MIN or sum(ps) / len(ps) < PSNR_MEAN:
                errors.append(f"psnr-y min {min(ps):.2f} mean {sum(ps) / len(ps):.2f}")
        h = int(st.get("height") or 0)
        om, sm = tag_matrix(out, h), tag_matrix(src, h)
        sh = rgb_shift(out, src, case["start"], case["count"], om, sm)
        ref = reference_shift(src, case["start"], case["count"], sm) if sh else []
        if sh and ref:
            mean, rmean = sum(sh) / len(sh), sum(ref) / len(ref)
            r["rgbShift"] = {"mean": round(mean, 2), "max": round(max(sh), 2),
                             "refMean": round(rmean, 2), "outMatrix": om, "srcMatrix": sm}
            if mean > rmean + RGB_MEAN_MAX or max(sh) > max(ref) + RGB_FRAME_MAX:
                errors.append(f"colour as tagged (out {om}, source {sm}) off by {mean:.2f} codes "
                              f"(worst frame {max(sh):.2f}; reference round trip {rmean:.2f})")
        o = thumbs(out)
        s = thumbs(src, (max(0, case["start"] - 3), case["start"] + case["count"] + 2))
        base = case["start"] - max(0, case["start"] - 3)
        mism = 0
        for i, ot in enumerate(o):
            own = base + i
            if own >= len(s):
                break

            def dist(k):
                return sum(abs(a - b) for a, b in zip(ot, s[k]))
            d_own = dist(own)
            for k in range(max(0, own - 3), min(len(s), own + 4)):
                if k != own and dist(k) + 576 * 0.5 < d_own:  # clearly closer to another frame
                    mism += 1
                    break
        r["contentMismatches"] = mism
        if mism:
            errors.append(f"{mism} frames match another source frame")
    else:
        errors.append("source fixture not found on the host")
    if not vui.get("color_space") or vui.get("color_space") == "unknown":
        r["vuiNote"] = "no colour description in the bitstream VUI"
    r["errors"] = errors
    r["pass"] = not errors
    return r, bool(errors)


def main():
    args = sys.argv[1:]
    summary = None
    if "--json" in args:
        i = args.index("--json")
        summary = args[i + 1]
        del args[i:i + 2]
    out_dir, dirs = args[0], args[1:]
    results, bad = [], 0
    for f in sorted(os.listdir(out_dir)):
        if not f.endswith(".json"):
            continue
        case = json.load(open(os.path.join(out_dir, f)))
        if not isinstance(case, dict) or "name" not in case:
            continue  # a summary of an earlier run
        r, failed = check(case, out_dir, dirs)
        bad += failed
        results.append(r)
        line = f"{r['name']:<34} {r['result']:<8}"
        if r["result"] == "ok" and "stream" not in r:
            pass
        if r["result"] == "ok":
            line += (f" {'PASS' if r['pass'] else 'FAIL'} frames={r.get('frames')} "
                     f"tag={r['stream']['codec_tag_string']} {r['stream']['profile']} "
                     f"{r['stream']['pix_fmt']} psnrY={r.get('psnrY')} rgb={r.get('rgbShift')} mism={r.get('contentMismatches')} "
                     f"vui={r['vui'].get('color_space')}/{r['vui'].get('color_primaries')}/"
                     f"{r['vui'].get('color_transfer')}/{r['vui'].get('color_range')} colr={r['colr']} "
                     f"fps={r.get('fps', 0):.1f} input={r.get('input')} enc={r.get('encoder')}")
            if r["errors"]:
                line += " ERRORS " + "; ".join(r["errors"])
        else:
            line += " " + r["why"]
        print(line)
    if summary:
        json.dump(results, open(summary, "w"), indent=1)
    print(f"{len(results)} cases, {bad} failed")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
