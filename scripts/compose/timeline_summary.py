#!/usr/bin/env python3
"""Summarises a run of run_timeline_bench.sh (S3): the display's frame
statistics per phase (gfxinfo), SurfaceFlinger's latency record at the end of
the steady phase, memory (dumpsys meminfo) and what the app measured itself.

  timeline_summary.py <outdir>
"""
import json
import os
import re
import sys


def gfx(path):
    if not os.path.exists(path):
        return None
    t = open(path, errors="replace").read()
    out = {}
    up = re.search(r"Uptime: (\d+)", t)
    since = re.search(r"Stats since: (\d+)ns", t)
    frames = re.search(r"Total frames rendered: (\d+)", t)
    if up and since and frames:
        window = int(up.group(1)) / 1000.0 - int(since.group(1)) / 1e9
        out["windowS"] = round(window, 2)
        out["fps"] = round(int(frames.group(1)) / window, 1)
    for key, pat in [
        ("frames", r"Total frames rendered: (\d+)"),
        ("janky", r"Janky frames: (\d+) \(([\d.]+)%\)"),
        ("p50", r"50th percentile: (\d+)ms"),
        ("p90", r"90th percentile: (\d+)ms"),
        ("p95", r"95th percentile: (\d+)ms"),
        ("p99", r"99th percentile: (\d+)ms"),
        ("missedVsync", r"Number Missed Vsync: (\d+)"),
        ("slowUi", r"Number Slow UI thread: (\d+)"),
        ("slowDraw", r"Number Slow issue draw commands: (\d+)"),
        ("deadline", r"Number Frame deadline missed: (\d+)"),
    ]:
        m = re.search(pat, t)
        if m:
            out[key] = m.group(1) if key != "janky" else f"{m.group(1)} ({m.group(2)}%)"
    return out


def sf(path, window_ms=2000):
    """fps and frame-time spread from `dumpsys SurfaceFlinger --latency`."""
    if not os.path.exists(path):
        return None
    rows = []
    lines = open(path, errors="replace").read().split("\n")
    if not lines or not lines[0].strip().isdigit():
        return {"error": "no latency record"}
    period = int(lines[0])
    for ln in lines[1:]:
        p = ln.split()
        if len(p) == 3 and p[1] != "9223372036854775807" and int(p[1]) > 0:
            rows.append(int(p[1]))
    if len(rows) < 3:
        return {"error": "too few frames"}
    deltas = [(b - a) / 1e6 for a, b in zip(rows, rows[1:])]
    span = (rows[-1] - rows[0]) / 1e9
    ds = sorted(deltas)
    return {
        "vsyncPeriodMs": round(period / 1e6, 2),
        "frames": len(rows),
        "spanS": round(span, 2),
        "fps": round((len(rows) - 1) / span, 1),
        "p50Ms": round(ds[len(ds) // 2], 1),
        "p95Ms": round(ds[int(len(ds) * 0.95)], 1),
        "maxMs": round(ds[-1], 1),
        "over25Ms": sum(1 for d in deltas if d > 25),
    }


def mem(path):
    if not os.path.exists(path):
        return None
    t = open(path, errors="replace").read()
    out = {}
    for key, pat in [
        ("totalPssKb", r"TOTAL PSS:\s+(\d+)"),
        ("totalRssKb", r"TOTAL RSS:\s+(\d+)"),
        ("nativeHeapKb", r"Native Heap:\s+(\d+)"),
        ("javaHeapKb", r"Java Heap:\s+(\d+)"),
        ("graphicsKb", r"Graphics:\s+(\d+)"),
    ]:
        m = re.search(pat, t)
        if m:
            out[key] = int(m.group(1))
    if "totalPssKb" not in out:
        m = re.search(r"TOTAL\s+(\d+)\s+(\d+)", t)
        if m:
            out["totalPssKb"] = int(m.group(1))
    return out


def main():
    d = sys.argv[1]
    print(open(os.path.join(d, "device.txt")).read().strip() if os.path.exists(os.path.join(d, "device.txt")) else "")
    for phase in ("loading", "steady"):
        print(f"gfxinfo {phase}:", json.dumps(gfx(os.path.join(d, f"gfx_{phase}.txt"))))
    print("SurfaceFlinger (end of steady):", json.dumps(sf(os.path.join(d, "sf_latency_steady.txt"))))
    for name in ("start", "loading", "steady"):
        print(f"meminfo {name}:", json.dumps(mem(os.path.join(d, f"mem_{name}.txt"))))
    rp = os.path.join(d, "result.json")
    if os.path.exists(rp):
        r = json.load(open(rp))
        load = r.get("load") or {}
        print("app: finished", r.get("finished"), "ok", r.get("ok"), "error", r.get("error"))
        print("app: load wall ms", r.get("loadWallMs"), "timing", json.dumps(load.get("timing")))
        print("app: peaks", json.dumps(load.get("peaks")))
        print("app: store", json.dumps(load.get("store")), "final", json.dumps(r.get("finalStore")))
        for b in load.get("thumbBatches") or []:
            print("app: thumbnails", json.dumps(b))
        for k, v in (r.get("phases") or {}).items():
            print(f"app: JS frames {k}:", json.dumps({a: (round(b, 1) if isinstance(b, float) else b) for a, b in v.items()}))
        if load.get("failures"):
            print("app: failures", load["failures"])


if __name__ == "__main__":
    main()
