"""Reads the sync bench result of a run that went to the background and came back (a point
per second; the largest gap between points is the time in the background) and says whether
the player plays on after the return:

PLAYS  - the last 4 points are `playing`, the position moves (and, for a preview, frames are
         presented);
FROZEN - the last >= 5 points have the same position (for a preview: `playing` with the same
         position and presented count, the freeze after a suspension);
OTHER  - anything else (too few points, still seeking, an error).

usage: background_check.py <result.json>   (exit status 0 for PLAYS)
"""
import json
import sys


def classify(res):
    s = res.get("series", [])
    if len(s) < 3:
        return "OTHER", f"points={len(s)} error={res.get('error')}"
    gi = max(range(1, len(s)), key=lambda i: s[i]["tSec"] - s[i - 1]["tSec"])
    after = s[gi:]
    tail = after[-4:]
    preview = "presented" in s[0]
    desc = (f"gap {s[gi - 1]['tSec']:.1f}->{s[gi]['tSec']:.1f} s, {len(after)} points after, last "
            f"{[(p['state'], round(p['positionMs']), p.get('presented')) for p in tail]}")
    if len(after) >= 5:
        last5 = after[-5:]
        same = len({p["positionMs"] for p in last5}) == 1
        if preview:
            same = (same and all(p["state"] == "playing" for p in last5)
                    and len({p["presented"] for p in last5}) == 1)
        if same:
            return "FROZEN", desc
    moved = len(tail) == 4 and len({p["positionMs"] for p in tail}) == 4
    playing = all(p["state"] == "playing" for p in tail)
    shown = not preview or (len(tail) == 4 and tail[-1]["presented"] > tail[0]["presented"])
    if moved and playing and shown:
        return "PLAYS", desc
    return "OTHER", desc


if __name__ == "__main__":
    try:
        result = json.load(open(sys.argv[1]))
    except Exception as e:  # no result: the run did not finish
        print("OTHER no result", e)
        sys.exit(1)
    verdict, detail = classify(result)
    print(verdict, f"preset={result.get('preset')}", detail)
    sys.exit(0 if verdict == "PLAYS" else 1)
