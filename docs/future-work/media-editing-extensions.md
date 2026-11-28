# Media editing extensions: roadmap and example-app coverage

These extensions let an app build a multi-track editor: several videos and images, audio clips, captions and texts, with preview and export.

The rule is native first:
- Audio and video stay in native memory.
- JavaScript sends descriptions (segments, mix plans, scenes, canvas, colour, text) and receives only small data (peaks, sizes, progress).
- Any native-backed array handed to JavaScript reports its size and offers a copy-into variant.

**One GPU picture path.** Everything the user sees goes through one compositor in a shared C++ core: export, preview, composited stills and timeline thumbnails. It uses OpenGL ES 3.0 on Android and Metal on iOS.
- The CPU path (libyuv) stays for ML inputs, camera frames and work iOS does not allow on the GPU in the background.
- Compositor features have no CPU fallback.

**An extension is done only when the example app exercises it** (see [Example-app coverage](#example-app-coverage)). The example screens are also how an implementation is checked on devices.

## Branches

- **`feature/editor-sdk` is the integration branch** for this work.
  - Each extension is built on its own `feature/…` branch off it and merged back with `--no-ff`.
  - A bug in an extension gets a `fix/…` branch off it.
- **A bug in an existing release feature** is fixed on a `fix/…` branch off `refactor/refactor-before-release-1-0` and merged there. The refactor branch is then merged into `feature/editor-sdk`.
- `feature/editor-sdk` is merged into the refactor branch once the set is complete and reviewed.

## Status

| # | Extension | Status |
|---|---|---|
| E1 | `exportVideo` `audio: { buffer }`: an external buffer replaces the source sound | done (a one-clip mix since E21; mono or stereo) |
| E2 | `exportVideo` `segments: [{ fromUs, toUs }]`, any order | done (midpoint frame rule, whole-frame seams) |
| E3 | `exportVideo` `overlays: [{ image, fromUs, toUs, x, y, w, h, opacity }]` | done (drawn by the GPU compositor since G5) |
| E4 | `exportVideo` `textTracks` (mov_text, subrip, ass, webvtt); FFmpeg 9.1 | done |
| E5 | `VideoPreview` playing the same description as the export, with the mixer as sound | done: `createVideoPreviewPlayer(video, { composition })` and `player.updateComposition` ([guide](../videopreview.md#composition)); canvas and framing (E23), layers (E24) and the looks (E25: `colorOverride`, `lut`) are part of the composition; texts (E26) are a player option, on the composition's output timeline |
| E6 | Progress events while saving and encoding | done |
| E7 | Band-limited resampling and range copy | done |
| E8 | `signal` cancel on offline engines | done: `identify` and `extractFromOfflineAudio` stop in native code too; one model run is not interruptible |
| E9 | Timing-true segmented audio → audio runs (`preserveTiming`, segment map) | done |
| E10 | Stereo end to end | done: clip tracks, stereo AudioBuffers and files keep two channels through decode, mix, export and the mixer's live output; mono stays mono |
| E11 | `computeAudioPeaks` (min/max per bucket) | done: `react-native-sherpa-onnx/audiopeaks` ([guide](../audiopeaks.md)); streamed decode of files, video tracks and AudioBuffers, bounded memory, JSI copy-into |
| E20 | Blank segments: black picture and silence | done (whole frames) |
| G | **GPU compositor**: the scene model, GLES 3.0 / Metal backends, decoder and encoder surfaces without copies; export, preview, stills and thumbnails moved onto it | done: G0 spike; G1 core (scene model, `SceneBuilder`, colour and blend model, shaders) and G2 backends (renderer, GLES 3.0 and Metal `GpuDevice`, golden tests on both) done; G3 inputs without copies (decoders into SurfaceTexture with a per-decoder colour probe, VideoToolbox pixel buffers through the texture cache, plane upload for FFmpeg frames) done; G4 outputs without copies (encoder input Surface on Android 8+ with a per-encoder colour probe, VideoToolbox pool buffers, PBO / blit readback for libvpx and Android 7, asynchronous stills, the encode pipeline) done; G5 the export on the compositor (decode-ahead, pipelined encode, every export with its full colour description, the driver's chroma siting measured, iOS background pause and `BGContinuedProcessingTask`, `exportVideoFrame` as a composited still; the CPU compositing removed from the export) done; G6 the preview on the compositor (`renderer: 'compositor'`, presented at the player's clock on the display's vsync, readouts, `captureFrame`, `renderVideoThumbnails`; the legacy renderers stay selectable until the reference phone shows the compositor at least as smooth at 1080p and 4K) done ([internals](../internal/videobuffer/compose-internal.md)) |
| E21 | **Native mixer**: a mix plan of clips (source range, start, gain, fades, automation, ducking, crossfades, mute ranges, pan), live and offline, changeable while playing | done: `react-native-sherpa-onnx/audiomix` ([guide](../audiomix.md)), the export's sound (track, buffer, `audio: { mix }`); the preview plays a mixer as its sound (`attachToPreview`, or `composition.audio` with segments and blanks, E5) |
| E22 | Time-stretch and pitch per clip (0.25–4×, keep pitch on or off), signalsmith-stretch (MIT) | done: `speed` / `keepPitch` per clip in the mixer ([guide](../audiomix.md)); stretched once when the plan is prepared, so the render stays cheap; live, offline and export alike |
| E23 | **Canvas and framing**: canvas size and background (blur or colour), per-segment crop and fit, `probeVideo`, `getExportOutputSize`, preview `onVideoSizeChanged` | done: `canvas` / `fit` / `crop` on `exportVideo`, `exportVideoFrame`, `renderVideoThumbnails` and `createVideoPreviewPlayer` (blur on the GPU, one scene for export and preview), `probeVideo`, `getExportOutputSize`, the preview view at the picture's aspect ([guide](../videobuffer-offline.md)) |
| E24 | **Layers**: several videos and images at once (box, rotation, crop, shape, border, opacity, z); image and video sources per main-track segment; `getMaxConcurrentVideoDecoders` | done (with E12, E15, E16): `layers` and `segments[].source` on `exportVideo`, `exportVideoFrame`, `renderVideoThumbnails` and the composition preview; images decoded natively with EXIF orientation; one decode session per video under the decoder budget; layer sound in the mix; `getMaxConcurrentVideoDecoders` ([guide](../videobuffer-offline.md#layers-several-videos-and-still-images)) |
| E25 | **Colour**: HDR→SDR tone mapping, keep HDR (10-bit, HLG/PQ), Log footage, `.cube` LUTs from a FileSource with strength, `getHdrExportSupport` | done except two parts (open, see the end of this row): SDR by default (BT.2390 EETF on the largest channel, BT.709 colours kept in the gamut step), `dynamicRange: 'keepHdr'` (HEVC Main10 HLG / PQ with the colour tags and, for PQ, `mdcv` / `clli`; Android through `FEATURE_HdrEditing` encoders), Dolby Vision 8.4 read as its HLG base and regenerated on Apple, Apple Log (Samsung Log and Apple Log 2 by the maker's LUT), `.cube` 1D / 3D LUTs per segment and layer, `colorOverride`, `getHdrExportSupport`, the preview's `dynamicRange` (HDR on iOS EDR screens) ([guide](../videobuffer-offline.md#colour-hdr-log-and-luts)). Open: an Android HDR preview surface (EGL BT.2020 HLG / PQ), and a P010 readback for 10-bit encoders without `FEATURE_HdrEditing` |
| E26 | **Text in the compositor**: captions and texts rendered natively (styles, box, stroke, word highlighting), identical in preview and export | done: `texts` in `exportVideo`, `exportVideoFrame` and the preview (CoreText on iOS, `StaticLayout` on Android, one atlas cache per text and style, words highlighted by time; in a keep-HDR export at graphics white, 203 cd/m²) ([guide](../videobuffer-offline.md)) |
| E14 | Memory-pressure event: Android `onTrimMemory`, iOS memory warning and dispatch-source levels, with the SDK dropping its unpinned decoded frames, decode sessions and idle decoders first | done: `react-native-sherpa-onnx/memory` ([guide](../memory-pressure.md)) |
| E13 | Word times kept in segmented STT | deferred: the editor design lists it for its second stage; nothing in the first stage needs it |
| E17 | Stream copy without re-encoding when nothing is drawn | deferred: a speed and quality optimisation; every export re-encodes today and is correct |
| E18 | Punctuation returns a token map | deferred: the app maps the punctuated text back itself until then |
| E19 | Decode a time range of an audio file | deferred: a convenience; E7 already cuts a range out of a decoded buffer |

**Fixed on the refactor branch along the way:**
- **Export geometry and range:**
  - Rotated clips were exported at their coded size.
  - The software VP9 encoder was never found.
  - A range export kept one frame too many, and its audio was offset.
- **Decoded-frame cache and timestamps:**
  - Export frames were lost from the decoded-frame cache.
  - The VideoToolbox output pts were rounded.
- **Encoder and container output:**
  - Short exports failed on hardware encoders.
  - Android HEVC exports had empty samples.
  - VideoToolbox HEVC samples were misread as Annex-B.
  - HEVC is now tagged `hvc1`.
- **Decoding:**
  - Android had no FFmpeg fallback for streams MediaCodec cannot decode (10-bit, tiny frames).
- **Preview:**
  - The preview had no FFmpeg path.
  - A surface became unusable after FFmpeg drew on it.
  - Silent clips ran ahead on iOS.
  - The clock stalled after a seek past the audio end.

## Order of work

The detailed plan, including the device split per step, is kept with the project.

| Step | Content |
|---|---|
| P1 | Merge the refactor branch into `feature/editor-sdk`. Segments adopt the midpoint frame rule, and each piece's audio is cut at its kept frame edges. |
| P2 | GPU compositor, in sub-steps:<br>G0: a passthrough spike<br>G1: the scene, colour and blend model, and shaders (one GLSL source, cross-compiled to GLSL ES 3.00 and MSL)<br>G2: the backends<br>G3 / G4: inputs and outputs without copies<br>G5: the export moves over, at parity with the CPU path first<br>G6: the preview moves over, removing the old renderers only after device performance matches |
| P3 | E21 + E10 |
| P4 | E22 |
| P5 | E5 + S1 |
| P6 | E23 |
| P7 | E24 + S6 |
| P8 | E26 |
| P9 | E25 |
| P10 | E11 + S3 |
| P11 | Small items: cancel for speaker embedding, the device parts of S4/S5, E14 |
| P12 | Final review and device matrix |

**Colour and blend model,** fixed in G1 so later steps only fill it in:
1. Each draw is converted to the output space: decode its transfer, apply the colour operations, convert the gamut, then encode with the output transfer (BT.709 for SDR; HLG or PQ when keeping HDR).
2. Blending happens on the encoded values.
3. SDR graphics on HDR output sit at the BT.2408 graphics white (203 cd/m²).
4. The canvas target is RGBA8 for 8-bit output. For 10-bit output it is RGBA16F where it can be rendered to, and RGB10_A2 otherwise.

**Platform constraints that shape the design:**
- **Android decoder output** reaches GLES through `SurfaceTexture`, which covers API 24.
  - With `GL_EXT_YUV_target`, raw YUV is sampled and converted with our own matrix, which also covers BT.2020.
  - Without the extension, a start-up probe per decoder measures the driver's matrix. The driver's matrix is used where it matches the stream, the shader undoes it where it does not, and sources that still do not fit take the upload path.
- **Keeping HDR on Android** needs API 33+ and an HEVC encoder with `FEATURE_HdrEditing` (HLG-only: API 35 with `FEATURE_HlgEditing`). The encoder input surface is RGBA1010102 with no EGL colorspace attribute.
- **iOS does not allow GPU work in the background.** An export pauses when the app leaves the foreground and resumes afterwards. A VideoToolbox session invalidated in the meantime is recreated. Apps can run the export in a `BGContinuedProcessingTask` with GPU resources where the device supports it.
- **Dolby Vision recordings** (profile 8.4) are processed as their HLG base layer. The dynamic metadata is dropped, or on iOS optionally regenerated.
- **3D LUTs** use tetrahedral interpolation in the shader. Hardware trilinear filtering uses low-precision weights and causes banding on 10-bit content.

**Spikes still open:**
- **S1:** A/V sync and drift over 10 minutes: done on a low-end device (drift well under a frame over 10 minutes, no dropped frame, no underrun); the reference phones are open.
- **S3:** a timeline of a 10 minute project with thumbnails and peaks at the display's rate: done on a low-end device ([numbers](../audiopeaks.md)); the reference phones are open.
- **S4 / S5:** done: subtitle tracks in the system players (mp4 / mov selectable everywhere, mkv / webm only in players that open those containers); the blending cost on the GPU (a few percent of the export time for several overlays).
- **S6:** three 720p layers plus compositing at 30 fps: done on a low-end device (no dropped frame; the decoder budget reports the device's real limit); the reference phones are open.

## Example-app coverage

Every extension is shown in two places:
- **The existing screen of its area.** A user of only that feature finds it there.
- **A dedicated screen** where it works together with the others, as an editor uses it.

Each screen offers fixed **test presets** built on bundled fixtures, plus **readouts** for the values that must be right: output size, duration, sample rate and channels, drift, progress, native memory, decoders in use, frame rate. A device run can then be checked without guessing.

### Existing screens

| Screen | Extensions | What it shows |
|---|---|---|
| File I/O (`screens/fileio`) | E1–E4, E6, E7, E10, E20, E21, G, E23, E24, E25 export | **exportVideo options:**<ul><li>buffer audio</li><li>mix audio (`audio: { mix }`)</li><li>reordered segments and blanks</li><li>an overlay PNG</li><li>text tracks per container</li><li>codec and `maxSide`</li><li>canvas presets</li><li>layers</li><li>Keep HDR</li><li>a LUT picker</li></ul>**exportVideoFrame** as a composited still.<br>**Readouts:**<ul><li>output size (checked against `getExportOutputSize`)</li><li>duration and frame count</li><li>tracks and colour tags</li><li>the track list of the system player and whether each subtitle track can be selected (S4)</li><li>audio codec, rate and channels</li><li>progress events</li></ul> |
| Video preview (`screens/video-preview`) | G, E5, E23, E25 preview | **Plays** segments and blanks with the mixer as sound.<br>**Canvas aspect** with crop and background, for portrait and landscape clips.<br>**Readouts:**<ul><li>renderer (fps, dropped frames, GPU time, decoders)</li><li>`onVideoSizeChanged`</li><li>colour</li><li>drift</li></ul> |
| Audio visualization (`screens/audio-visualization`) | E11 | Peaks at several bucket sizes, for a long file, with a time and memory readout. |
| Speech enhancement (`screens/enhancement`, an audio→audio run with segmentation) | E9 | A "Keep timing" switch (`preserveTiming`) and the segment map; readouts of input and output length, which are equal with the switch on. |
| Speaker identification (`screens/speaker-identification`) | E8 | "Identify, cancel at 25%": times one identify, then aborts a second one a quarter of the way in; shows when the reject came and its `name` / `code`. |

### New screens

**Audio mix** (`screens/audio-mix`): E21, E10, E22.
- **Presets:**
  - "Duck music under speech"
  - "Crossfade seam"
  - "Mute a range"
  - "Half speed, keep pitch" (E22)
  - "Double speed, no pitch keep" (E22)
  - "Mono voice + stereo music"
  - A load test with 4, 8 or 16 clip lanes over 10 minutes (render time per block, underruns).
  - The same load test with 4 or 8 lanes time-stretched.
- **Live:** plays the mix while the plan changes (one knob per preset), with no restart; can play as the sound of the video preview.
- **Output:** renders to a file.
- **Readouts:** length, channels, peak and RMS per region, native memory, underruns.

**Composition** (`screens/composition`): G, E5, E21, E23, E24, E25, E26 together.
- **Presets:**
  - "Segments + blank"
  - "Overlay"
  - "Rotated clip"
  - "Segments + blank + music bed"
  - "Vertical with blur"
  - "Facecam over gameplay (circle, top right)"
  - "Side by side"
  - "Grid of 4"
  - "Image layer with opacity"
  - "Two videos one after another"
  - "Captions box"
  - "Word highlight"
  - "Text with stroke"
  - "HDR clip → SDR"
  - "HDR keep"
  - "Log + LUT"
- **Preview and export** come from the same description. A side-by-side check compares a preview frame with the same time in the export.
- **Timeline strip:** thumbnails and peaks, with an fps meter (S3): done, see [audiopeaks.md](../audiopeaks.md).
- **Drift readout** over a long run (S1).
- **Memory-pressure readout** (E14): the last signal, its level, what the SDK dropped and the frame-cache bytes before and after; a button decodes frames first so that there is something to drop.

**These two screens are test harnesses, not editors.** They show that the APIs work together and nothing more. On purpose they have:
- **Fixed presets.** A preset picks a built-in composition, and a few plain controls (a picker, a slider, a switch) change its parameters. There is no free arrangement of clips.
- **A read-only timeline strip.** No drag, trim, split, move, snapping or multi-select.
- **No authoring:** no project files, save or undo, caption or text editing, styling UI, AI tools, track management or media library.
- **A plain debug look:** lists, readouts and buttons, no polished editing UI.

A feature that needs more than that to be tested gets another preset, not an editing control.

### Fixtures

The existing `test/fixtures/videobuffer` files include rotated, 10-bit, tiny and B-frame clips. The example screens also need:
- a short landscape and a short portrait clip with sound;
- a stereo music file;
- two-speaker speech;
- a facecam-style clip and a still image;
- short HLG and PQ clips;
- a log-encoded clip;
- a `.cube` file.

For E25 these are synthetic: HLG, PQ and Apple Log test patterns made by `scripts/compose/make_hdr_clips.py` and two generated 17³ LUTs, bundled in the example app's `test_videos`.

All must be small and licensed for redistribution. Real HDR and log recordings from phones are used for device checks only, not bundled.
