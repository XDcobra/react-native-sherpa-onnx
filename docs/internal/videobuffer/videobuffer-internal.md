# VideoBuffer — internal notes

Public API: [videobuffer-offline.md](../../videobuffer-offline.md), [videobuffer-streaming.md](../../videobuffer-streaming.md). Implementation plan: [videobuffer-implementation-plan.md](./videobuffer-implementation-plan.md).

## Performance evidence

Device/simulator benches (2026-10-29). Harness code was throwaway (`exp/videobuffer-bench-harness`); these files are the keep.

| Doc | What |
| --- | --- |
| [videobuffer-android-ios-ranking.md](./performance/videobuffer-android-ios-ranking.md) | Cross-platform ranking (durable copy of the Cursor canvas) |
| [videobuffer-device-bench-results.md](./performance/videobuffer-device-bench-results.md) | Android A142P + iOS sim verdicts (360p / 1080p) |
| [videobuffer-bench-results.md](./performance/videobuffer-bench-results.md) / [large](./performance/videobuffer-bench-results-large.md) | Host RGB-layout benches (no decoder) |
| [videobuffer-experiment-findings.md](./performance/videobuffer-experiment-findings.md) | Host experiment write-up |
| [videobuffer-bench-android-live-capture-1080p/](./performance/videobuffer-bench-android-live-capture-1080p/) | Raw Android 1080p + live-capture JSON |
| [videobuffer-bench-ios-sim-360p/](./performance/videobuffer-bench-ios-sim-360p/) / [1080p](./performance/videobuffer-bench-ios-sim-1080p/) | Raw iOS simulator JSON |
| [videobuffer-perf-future-work.md](../../future-work/videobuffer-perf-future-work.md) | Candidate list that the benches ranked |

## Storage

- **Offline:** the file is the source of truth. Create indexes with FFmpeg `libavformat` only (`HAVE_FFMPEG`). MP4/MOV: full sample table at open (`frameCountExact`). Matroska: Cues = keyframes; GOP packets filled on first read.
- **Decoded cache:** NV12 slots in a `FrameSlab` (64-byte align; RAM below mmap threshold, file-backed `MAP_SHARED` above). RGB24 converted once per (frame, size, rotation) under budget. Gray8 is the Y plane.
- **Live ring:** newest HW-encoded H.264 packets in RAM. GOP-granular eviction by bytes and seconds; never splits a GOP.
- **Live spool:** append-only `.vbsp` when retention ≠ `none`. Not MP4 — avformat cannot follow a growing file.

## `.vbsp` v1

Each segment starts at a keyframe.

- File header: magic `VBSP`, version, codec, codec config, track info.
- Record: `[magic u32 VBRC][len u32][pts i64][dts i64][flags u32][crc32 u32][payload]`.

Recovery: scan records, stop at the first bad length/CRC, truncate to the last complete GOP. `ENOSPC` → ring-only + `spoolError`. Overflow → drop-to-next-key + discontinuity.

Retention:

| Mode | Files |
| --- | --- |
| `session` (default) | Temp spool under `sherpa-video`, deleted on release |
| `none` | Ring only |
| `maxDuration` | Rolling: delete oldest segments |
| `path` | Caller-owned directory |

## Invariants

- Live state is CAS `recording → finished`, never back.
- Decoder never receives a non-key first packet.
- Same-GOP forward seek does not flush.
- Pinned frame leases survive LRU eviction and `Release()` until the last lease drops.
- Display matrix rot90 maps to transform **270** (clockwise display).
- Color convert goes only through libyuv (`ColorConvert`). libyuv RGB24 is BGR; wrappers account for that.
- Decode/encode is tiered via `android/src/main/cpp/codec/` (default `preferHardware`): platform HW, platform SW, then bundled FFmpeg (`ffmpeg.h264` / `ffmpeg.hevc` need `ffmpeg-vsw`; `ffmpeg.vp9` decode is in default FFmpeg; encode uses `libvpx-vp9`). See [hw-sw-codec-implementation-plan.md](../codec/hw-sw-codec-implementation-plan.md).

## Ids and cache

- Offline: `vid_off_<uuid>`
- Live: `vid_live_<uuid>`
- Cache dir: Android `context.cacheDir/sherpa-video`; iOS `NSTemporaryDirectory()/sherpa-video`.
- Orphan sweep on init.

## Host tests

- `videobuffer_core_host_test` — no FFmpeg; `FakeDecoderBackend`; synthetic streams.
- `videobuffer_demux_host_test` — system libav; fixtures under `test/fixtures/videobuffer/`.
- Sanitizers: `-DVIDEOBUFFER_SANITIZE=address` (ASan+UBSan) or `=thread` (TSan) on the core executable.
- Optional `videobuffer_vt_host_test` on macOS.
- `compose_host_test`, `compose_shaders_current`, `compose_msl_host_test` — the GPU compositor core; see [compose-internal.md](./compose-internal.md).
