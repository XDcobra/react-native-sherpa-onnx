#!/usr/bin/env python3
"""G6 preview bench: the display's own frame record of a measured span.

Reads the `latency_<case>.txt` files `run_preview_bench.sh` wrote
(`dumpsys SurfaceFlinger --latency <layer>` per SurfaceView layer of the app,
taken right after the case's measured span, cleared right before it) and the
bench's `result.json`, and prints per case: frames the display presented,
their rate, the median frame interval, and the late intervals (longer than
1.5 x the clip's frame interval: a frame shown late or one missing), next to
the renderer's own counters.

usage: preview_latency.py <bench-out-dir> [--fps 30] [--json out.json]
"""
import json
import os
import statistics
import sys

PENDING = 9223372036854775807


def parse_latency(path):
    """{layer: [(desired, actual, ready), ...]} with only completed frames."""
    layers = {}
    cur = None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("== "):
                cur = line[3:]
                layers[cur] = []
                continue
            parts = line.split()
            if cur is None or len(parts) != 3:
                continue
            try:
                d, a, r = (int(p) for p in parts)
            except ValueError:
                continue
            if 0 in (d, a, r) or PENDING in (d, a, r):
                continue
            layers[cur].append((d, a, r))
    return layers


def summarize(frames, fps):
    if len(frames) < 2:
        return {"frames": len(frames)}
    actual = sorted(f[1] for f in frames)
    iv = [(b - a) / 1e6 for a, b in zip(actual, actual[1:])]
    span = (actual[-1] - actual[0]) / 1e9
    frame_ms = 1000.0 / fps
    late = [x for x in iv if x > 1.5 * frame_ms]
    return {
        "frames": len(frames),
        "fps": round((len(frames) - 1) / span, 2) if span > 0 else 0,
        "medianMs": round(statistics.median(iv), 2),
        "late": len(late),
        "worstMs": round(max(iv), 1),
    }


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    out = argv[0]
    fps = 30.0
    js = None
    if "--fps" in argv:
        fps = float(argv[argv.index("--fps") + 1])
    if "--json" in argv:
        js = argv[argv.index("--json") + 1]
    result = {}
    rp = os.path.join(out, "result.json")
    if os.path.exists(rp):
        with open(rp) as f:
            for r in json.load(f).get("results", []):
                result[r["name"]] = r
    rows = []
    names = sorted(
        n[len("latency_"):-len(".txt")]
        for n in os.listdir(out)
        if n.startswith("latency_") and n.endswith(".txt")
    )
    order = list(result.keys())
    names.sort(key=lambda n: order.index(n) if n in order else len(order))
    for name in names:
        layers = parse_latency(os.path.join(out, f"latency_{name}.txt"))
        best = max(layers.items(), key=lambda kv: len(kv[1]), default=(None, []))
        s = summarize(best[1], fps)
        r = result.get(name, {})
        rs = (r.get("snapshot") or {}).get("stats", {}).get("renderer") or {}
        row = {
            "case": name,
            "renderer": rs.get("kind"),
            "decoders": ",".join(f"{d.get('provider')}/{d.get('path')}" for d in rs.get("decoders", [])),
            "display": s,
            "own": {
                "presented": r.get("presented"),
                "dropped": r.get("dropped"),
                "fps": round(r["fps"], 2) if r.get("fps") is not None else None,
                "gpuMs": rs.get("gpuMsPerFrame"),
                "renderMs": rs.get("renderMsPerFrame"),
            },
            "parity": r.get("parity"),
            "thumbnails": r.get("thumbnails"),
            "ok": r.get("ok"),
            "error": r.get("error"),
        }
        rows.append(row)
        d = row["display"]
        o = row["own"]
        print(
            f"{name:10s} {str(row['renderer']):10s} display: {d.get('frames', 0):3d} frames "
            f"{d.get('fps', 0):6.2f} fps median {d.get('medianMs', 0):6.2f} ms late {d.get('late', 0):2d} "
            f"worst {d.get('worstMs', 0):6.1f} ms | own: presented {o['presented']} dropped {o['dropped']} "
            f"fps {o['fps']} gpu {o['gpuMs']} render {o['renderMs']} | {row['decoders']}"
            + (f" | parity {row['parity']}" if row["parity"] else "")
            + (f" | thumbs {row['thumbnails']}" if row["thumbnails"] else "")
            + ("" if row["ok"] in (True, None) else f" | FAIL {row['error']}")
        )
    if js:
        with open(js, "w") as f:
            json.dump(rows, f, indent=1)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
