#!/usr/bin/env python3
"""Summary of a sync run (S1) from the example app: `p5-sync/result.json` and the logcat.

usage: sync_summary.py <run-dir> [frame-ms]

<run-dir> holds `result.json` (the app's series, one point per 10 s) and, optionally,
`logcat.txt` (`adb logcat -v time`; the sampled `video.preview.sync` lines are there
when the native video log is enabled).
The app's own readout measures, for every frame handed to the display, the sound
heard at its present time (from the audio output's timestamps) minus the frame's
output time. This fits the drift (least squares, ms per minute) to the series' 1 s
means over the whole run and over its second half, so a start-up transient does not
decide it, and judges it against one frame (default 33.3 ms).
"""
import json
import re
import sys
from datetime import datetime
from pathlib import Path


def slope_ms_per_min(points):
    """Least squares slope of (seconds, ms) points, in ms per minute."""
    n = len(points)
    if n < 3:
        return None
    sx = sum(p[0] for p in points)
    sy = sum(p[1] for p in points)
    sxx = sum(p[0] * p[0] for p in points)
    sxy = sum(p[0] * p[1] for p in points)
    den = n * sxx - sx * sx
    return (n * sxy - sx * sy) / den * 60.0 if den else None


def main():
    run = Path(sys.argv[1])
    frame_ms = float(sys.argv[2]) if len(sys.argv) > 2 else 1000.0 / 30.0
    result = run / "result.json"
    if result.exists():
        data = json.loads(result.read_text())
        series = data.get("series", [])
        print(f"preset {data.get('preset')} · {data.get('durationMs')} ms · error {data.get('error')}")
        if series:
            last = series[-1]
            print(
                f"app: {len(series)} points, last t={last['tSec']:.0f} s: offset {last['offsetMs']} ms, "
                f"run mean {last['meanMs']} ms, max |offset| {last['maxAbsMs']} ms, "
                f"drift {last['driftMsPerMin']} ms/min, frames {last['frames']}, "
                f"dropped {last['dropped']}, presented {last['presented']}, underruns {last['underruns']}"
            )
    pts = []
    for p in (json.loads(result.read_text()).get("series", []) if result.exists() else []):
        if p.get("offsetMs") is not None and p["tSec"] >= 15:
            pts.append((p["tSec"], p["offsetMs"]))
    log = run / "logcat.txt"
    if not pts and log.exists():
        pat = re.compile(r"^(\d\d-\d\d \d\d:\d\d:\d\d\.\d+).*video\.preview\.sync n=(\d+) pts=(-?\d+) at=(\d+) heard=(-?\d+) offsetUs=(-?\d+)")
        t0 = None
        for line in log.read_text(errors="replace").splitlines():
            m = pat.match(line)
            if not m:
                continue
            t = datetime.strptime("2000-" + m.group(1), "%Y-%m-%d %H:%M:%S.%f").timestamp()
            t0 = t if t0 is None else t0
            pts.append((t - t0, int(m.group(6)) / 1000.0))
    if pts:
        offs = [p[1] for p in pts]
        half = [p for p in pts if p[0] >= pts[-1][0] / 2]
        print(
            f"fit: {len(pts)} samples over {pts[-1][0]:.0f} s: mean {sum(offs) / len(offs):.1f} ms, "
            f"min {min(offs):.1f}, max {max(offs):.1f} (+ = the sound is ahead)"
        )
        s_all = slope_ms_per_min(pts)
        s_half = slope_ms_per_min(half)
        if s_all is None:
            # A fit needs at least 3 samples (a short run has 1 or 2 after the first 15 s).
            print(f"drift: not fitted ({len(pts)} samples; at least 3 are needed)")
            return
        half_text = f"{s_half:.3f} ms/min" if s_half is not None else f"not fitted ({len(half)} samples)"
        total = s_all * pts[-1][0] / 60.0
        print(f"drift: {s_all:.3f} ms/min over the run, {half_text} over its second half; "
              f"{total:.1f} ms over {pts[-1][0] / 60:.1f} min -> "
              f"{'under' if abs(total) < frame_ms else 'OVER'} one frame ({frame_ms:.1f} ms)")


if __name__ == "__main__":
    main()
