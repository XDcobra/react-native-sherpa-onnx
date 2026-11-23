# Media editing extensions: roadmap and example-app coverage

These extensions let an app build a multi-track editor: one video, several audio clips, captions and texts, with preview and export. The rule is native first. Audio and video stay in native memory. JavaScript sends descriptions (segments, mix plans, overlays, canvas) and receives only small data (peaks, sizes, progress). Any native-backed array handed to JavaScript reports its size and offers a copy-into variant.

**An extension is done only when the example app exercises it** (see [Example-app coverage](#example-app-coverage)). The example screens are also how an implementation is checked in the simulator.

## Status

`feature/editor-sdk` is the umbrella branch. Each extension is built on its own `feature/…` or `fix/…` branch from the refactor branch, then merged into the umbrella.

| # | Extension | Status | Needed for a first editor |
|---|---|---|---|
| E1 | `exportVideo` `audio: { buffer }`: an external buffer replaces the source sound | done | yes |
| E2 | `exportVideo` `segments: [{ fromUs, toUs }]`, any order | done | yes |
| E3 | `exportVideo` `overlays: [{ image, fromUs, toUs, x, y, w, h, opacity }]` | done | yes |
| E4 | `exportVideo` `textTracks` (mov_text, subrip, ass, webvtt); FFmpeg 9.1 | done | yes |
| E5 | `VideoPreview` with `audio: { source: 'buffer' }` and the same `segments`, in sync | open | yes |
| E6 | Progress events while saving and encoding | done | yes |
| E7 | Band-limited resampling and range copy | done | yes |
| E8 | `signal` cancel on offline engines | done, except speaker embedding | yes |
| E9 | Timing-true segmented audio → audio runs (`preserveTiming`, segment map) | done | yes |
| E10 | Stereo end to end (stereo sources stay stereo, mono is centred, export writes stereo) | open | yes |
| E11 | `computeAudioPeaks` (min/max per bucket) for timeline waveforms | open | yes (moved up from later) |
| E20 | Blank segments: black picture and silence where nothing is placed | done | yes |
| E21 | **Native mixer**: a mix plan of clips (source range, start, gain, fades, gain automation, ducking, crossfades at seams, mute ranges, speed via E22), rendered live ahead of the playhead or straight into `exportVideo` / `saveAudioAsFile`; the plan can change while playing | open | yes |
| E22 | Time-stretch and pitch per clip in the mix plan (0.25–4×, keep pitch on or off), e.g. signalsmith-stretch (MIT) | open | yes |
| E23 | **Canvas and framing**: `exportVideo({ canvas: { width, height, background: blur or colour }, segments[].crop, segments[].fit })`; a probe returning display size and rotation; `VideoPreviewView` with canvas aspect, per-segment crop, background and an `onVideoSize` event; `getExportOutputSize(options)` | open | yes |
| E12–E19 | Image buffers as bytes, word times in segmented STT, iOS encoding without the global lock plus a memory-pressure event, several videos, still-image segments, stream copy, punctuation token map, decoding a range of an audio file | later | no |

**Fixed on the refactor branch along the way:**
- Rotated clips exported at their coded instead of their upright size (`fix/video-export-rotation`).
- The software VP9 encoder was never found (it was looked up by the configure name `libvpx_vp9` instead of the registered `libvpx-vp9`), and short VP9 exports waited for a codec-config that VP9 does not have (`fix/vp9-encoder-name`).

**Known preview gaps, part of E23:**
- Android `VideoPreviewView` assumes a fixed 16:9 (`videoW/H`).
- The iOS preview has no rotation handling.

**Spikes still open:**
- **S1:** A/V sync with a buffer and drift over 10 minutes on a low-end Android phone. It needs E5.
- **S3:** a 60 fps timeline with thumbnails and waveforms on a low-memory device. It needs E11.
- **S4 / S5:** their device parts (subtitle tracks in players; the cost of blending overlays).

## Order of work

1. **Merge the umbrella** into the refactor branch, after review.
2. **E21 + E10:** the mixer and its stereo format. Preview audio, export audio and every mute or ducking rule depend on them.
3. **E22:** speed inside the mix plan.
4. **E5 + S1:** preview playing the segments with the mixer buffer and blanks; drift measured.
5. **E23:** canvas, crop and background in export and preview, including the preview rotation gaps. This can run alongside steps 2–4, since it touches only the picture path.
6. **E11 + S3:** peaks and the timeline performance check.
7. **Small items:** cancel for speaker embedding, the device parts of S4/S5, and optionally the memory-pressure event from E14.

## Example-app coverage

Every extension is shown in two places:
- **The existing screen of its area.** A user of only that feature finds it there.
- **A dedicated screen** where it works together with the others, as an editor uses it.

Each screen offers fixed **test presets** built on bundled fixtures, plus **readouts** for the values that must be right: output size, duration, sample rate and channels, drift, progress, native memory. A simulator run can then be checked without guessing.

### Existing screens

| Screen | Extensions | What it shows |
|---|---|---|
| File I/O (`screens/fileio`) | E1, E2, E3, E4, E6, E7, E20, E23 export, rotation fix | **exportVideo options:** buffer audio, reordered segments, blank segments, an overlay PNG, text tracks per container, canvas presets (9:16, 1:1, 4:5, 16:9; fill or fit; blur or colour background), per-segment crop, a rotated input. **Range copy** with resampling. **exportVideoFrame** at the canvas size. **Readouts:** output width × height (checked against `getExportOutputSize`), duration, tracks, progress events. |
| Video preview (`screens/video-preview`) | E5, E23 preview, rotation | **Segments and blanks** playing with an external buffer as sound. **Canvas aspect** with per-segment crop and background, for a portrait and a landscape clip. **Readouts:** `onVideoSize`, the playhead against audio time (drift). |
| Audio visualization (`screens/audio-visualization`) | E11 | Peaks at several bucket sizes next to the existing visualisation, for a long file, with a time and memory readout. |
| Offline pipeline / segmentation showcase | E9 | `preserveTiming` and the segment map on a file with pauses; a readout showing the output length is equal to the input length. |
| Diarization / speaker identification | E8 | Cancel during speaker embedding. |

### New screens

**Audio mix** (`screens/audio-mix`): E21, E10, E22.
- **Mix plan:** two speech clips and a stereo music bed, from bundled fixtures, a file or a recording.
- **Per clip:** gain, fade in/out, volume points, mute ranges, tempo with keep pitch on or off.
- **Mix-wide:** ducking of the music under speech; a crossfade at a seam.
- **While playing:** live playback of the mix; changing the plan (gain, a mute, tempo) takes effect without a restart.
- **Output:** render to a file (WAV/M4A).
- **Readouts:** output length, channels, peak and RMS per clip region, native memory in use, underruns.
- **Presets:**
  - "Duck music under speech"
  - "Crossfade seam"
  - "Mute a range"
  - "Half speed, keep pitch"
  - "Mono voice + stereo music"

**Composition** (`screens/composition`): E5 + E21 + E23 together, as an editor uses them.
- **Inputs:** one video (landscape or portrait fixture) plus a mix plan.
- **Content:** segments, blanks, a caption overlay and a text track; a canvas preset with crop per segment.
- **Preview and export** from the same description. A side-by-side check compares a frame from the preview with the same time in the export.
- **Timeline strip** with keyframe thumbnails and E11 peaks, with an fps meter (S3).
- **Long-run drift readout** (S1).

**This screen and Audio mix are test harnesses, not editors.** They show that the APIs work together and nothing more. On purpose they have:
- **Fixed presets.** A preset picks a built-in composition and a few plain controls (a picker, a slider, a switch) change its parameters. There is no free arrangement of clips.
- **A read-only timeline strip.** No drag, trim, split, move, snapping or multi-select.
- **No authoring:** no project files, save or undo, caption or text editing, styling, AI tools, track management or media library.
- **A plain debug look:** lists, readouts and buttons, no polished editing UI.

A feature that needs more than that to be tested gets another preset, not an editing control.

### Fixtures

The existing `test/fixtures/videobuffer` files include `h264_rot90.mp4` and `h264_rot90_wide.mp4`. The example screens also need:
- a short landscape and a short portrait clip with sound;
- a stereo music file;
- two-speaker speech.

All must be small and licensed for redistribution.
