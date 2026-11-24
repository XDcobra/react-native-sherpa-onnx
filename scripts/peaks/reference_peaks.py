#!/usr/bin/env python3
"""Reference peaks for the host tests, computed without the SDK.

ffmpeg decodes the file to float32 PCM at its own sample rate and channel
count; the buckets are then assigned with a different formula than the SDK's
(the SDK walks bucket boundaries, this assigns every frame its bucket index).

  reference_peaks.py <audio file> <bucketUs> <channels 1|2> [<fromUs> <toUs>]

Prints, for the golden files the tests read:

  <sampleRate> <sourceChannels> <bucketUs> <channels> <bucketCount> <frames>
  <min> <max>        one line per bucket and output channel, "%.9g"

A bucket is the frames whose index f satisfies
bucket = ceil((f + 1) * 1e6 / (bucketUs * rate)) - 1, f counted from the
first frame of the range. 1 channel is the plain average of the source
channels; 2 channels is left / right (a mono source repeats).

Needs only the Python standard library and ffmpeg / ffprobe on the PATH.
"""
import array
import subprocess
import sys


def probe(path):
    out = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "a:0", "-show_entries",
         "stream=sample_rate,channels", "-of", "csv=p=0", path],
        check=True, capture_output=True, text=True).stdout.strip().split(",")
    return int(out[0]), int(out[1])


def decode(path):
    raw = subprocess.run(
        ["ffmpeg", "-v", "error", "-i", path, "-vn", "-f", "f32le",
         "-acodec", "pcm_f32le", "-"],
        check=True, capture_output=True).stdout
    a = array.array("f")
    a.frombytes(raw)
    if sys.byteorder == "big":
        a.byteswap()
    return a


def main():
    path = sys.argv[1]
    bucket_us = int(sys.argv[2])
    out_ch = int(sys.argv[3])
    from_us = int(sys.argv[4]) if len(sys.argv) > 4 else 0
    to_us = int(sys.argv[5]) if len(sys.argv) > 5 else -1
    rate, src = probe(path)
    pcm = decode(path)
    frames = len(pcm) // src
    first = round(from_us * rate / 1e6)
    last = frames if to_us < 0 else min(frames, first + round((to_us - from_us) * rate / 1e6))
    n_num = bucket_us * rate
    stride = 1000000
    mins = {}
    maxs = {}
    count = 0
    for f in range(first, last):
        rel = f - first
        # ceil((rel + 1) * 1e6 / n_num) - 1 in integers
        b = ((rel + 1) * stride + n_num - 1) // n_num - 1
        base = f * src
        if out_ch == 1:
            if src == 1:
                vals = (pcm[base],)
            else:
                # float32 sum then multiply, like the SDK (exact for 16-bit sources)
                s = 0.0
                for c in range(src):
                    s += pcm[base + c]
                vals = (s / src,)
        else:
            vals = (pcm[base], pcm[base + (1 if src > 1 else 0)])
        for c, v in enumerate(vals):
            key = (b, c)
            if key not in mins:
                mins[key] = v
                maxs[key] = v
            else:
                if v < mins[key]:
                    mins[key] = v
                if v > maxs[key]:
                    maxs[key] = v
        if b + 1 > count:
            count = b + 1
    print(rate, src, bucket_us, out_ch, count, last - first)
    for b in range(count):
        for c in range(out_ch):
            print("%.9g %.9g" % (mins[(b, c)], maxs[(b, c)]))


if __name__ == "__main__":
    main()
