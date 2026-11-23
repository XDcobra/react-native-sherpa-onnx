# Changelog

## [Unreleased]

### BREAKING CHANGES

* **ocr:** Line-level results (`ppocr`, `doctr`, `paddleocr_vl` spotting) come back in reading order and in paragraphs: columns are read one after the other, the lines of a paragraph are joined by a space (hyphenated line ends rejoined), paragraphs and frames are separated by a blank line (`\n\n`). Spans keep their boxes with ranges into the new text. `doctr` word boxes are grouped into lines first. `recognize(…, { readingDirection: 'rtl' })` reads columns right to left (manga). Text and UTF-16 offsets differ from earlier builds for the same image.
* **ocr:** PP-OCR lines now contain their spaces. Models trained with `use_space_char` have one class after the YAML dictionary (a space), which the decoder dropped, so `Hello World` came back as `HelloWorld`.
* **document:** FB2 and MOBI / AZW3 text keeps titles and headings, nested sections, separators and images in the text, and reads metadata (FB2 `title-info`, MOBI EXTH); FB2 whitespace collapses like EPUB. KF8 image pages decode the right resource. Extracted text and offsets differ for the same file.
* **document:** EPUB / FB2-in-XHTML / MOBI text extraction now collapses whitespace inside blocks (runs of spaces, tabs and newlines from pretty-printed XHTML become one space), drops spaces around `<br>` line breaks, and keeps `<pre>` text unchanged. Extracted text, UTF-16 offsets and markup spans can differ from earlier builds for the same file. This is part of the reader structure rules (`docs/reader.md`).
* **textbuffer:** LiveText segment `meta` is now a Fabric-safe **JSON tree** (`Record<string, JsonValue>`). Nested objects/arrays round-trip through Android emit, iOS passthrough, JS `sanitizeJsonMeta`, and `getLiveTextBufferSegments({ includeMeta })`. Soft limits: depth ≤ 4, array length ≤ 64, keys/level ≤ 64 (excess dropped). Apps that relied on silent dropping of nested keys will now see those keys. **KWS** and other scalar-only producers need no change.
* **audio-tagging:** Live overload `meta.events` is a nested array of `{ name, index, prob }`. The previous JSON-string workaround is removed (no string parse).
* **tts:** `startPcmPlayer`, `writePcmChunk`, `stopPcmPlayer` removed from `StreamingTtsEngine`. Use standalone `createPcmPlayer` from `react-native-sherpa-onnx/pcm` or `playback: true` on streaming options.
* **turbo-module:** `startTtsPcmPlayer`, `writeTtsPcmChunk`, `stopTtsPcmPlayer` replaced by `createPcmPlayer`, `writePcmChunk`, `pausePcmPlayer`, `resumePcmPlayer`, `destroyPcmPlayer` with `playerId`.
* **tts:** `GeneratedAudio.samples` (number[]) has been removed. PCM data is now held in a native sink and not transferred over the bridge by default.
  - Use `audio.numSamples` instead of `audio.samples.length` for sample count.
  - Use `await audio.getSamples()` to retrieve PCM as `Float32Array` (lazy, on-demand).
  - Use `saveAudio()` for file export — it now uses a sink-native path (no JS round-trip).
  - `audio.generation` is a monotonic ID for stale-detection (throws if a new synthesis was run on the same engine).
* **alignment:** `alignTextToAudio` in-memory input now requires `Float32Array` (`{ samples: Float32Array; sampleRate }`) instead of `number[]`.
* **tts/alignment:** estimated subtitle integration no longer uses `exportChunkTimelineOnly`; alignment now runs through native-first standalone APIs.
* **alignment/turbo-module:** removed legacy low-level methods `alignAccurateFromPath`, `alignAccurateFromFloat32`, and compatibility alias `getAlignmentAudioMetrics`.

### Features

* **videobuffer:** `exportVideo` `segments` take blanks, `{ blankUs }`: a gap of black picture anywhere on the output timeline (also alone), silent with the clip's own sound, covered by a sound buffer; overlays show on it. Blanks only need no decoder.
* **videobuffer:** `exportVideo` writes `textTracks`: switchable subtitle streams with language, title and default flag (mov_text in mp4/mov, subrip / ass / webvtt in mkv, webvtt in webm), cues on the output timeline. Needs an FFmpeg build with the subtitle encoders, as in the SDK prebuilts from `9.1-1` on (`VIDEO_ENCODER_UNAVAILABLE` otherwise).
* **videobuffer:** `exportVideo` builds the file from `segments` of the clip (any order, output timeline from 0), takes its sound from the clip track (cut like the picture), none, or a mono offline AudioBuffer (`audio: { source: 'buffer', buffer }`), and blends `overlays` (PNG with alpha, timed on the output timeline, rectangle as fractions of the frame) into the picture before encoding. Audio is now written alongside the video instead of after it. Progress carries a `phase` (`audio` / `video` / `finishing`), only fires on change, never goes back, and reaches 100 once after the file is complete.
* **audiobuffer:** Rate conversion of whole buffers (`createOfflineAudioBufferFromOffline`, `createOfflineAudioBufferFromLive`, `createOfflineAudioBufferFromSamples`, `createOfflineAudioBufferFromRanges`) is band-limited (libswresample) on both platforms instead of linear, so content above the new Nyquist frequency no longer folds back as aliasing; output length is `round(n × out / in)`, aligned with the input. `createOfflineAudioBufferFromOffline` takes `rangeMs` to copy only part of the source, read in place.
* **enhancement / separation / pipeline:** Segmented audio→audio runs return a `timeline` (per segment: input range in samples and ms, `outputStartSample`, `numSamples`, `skipped`). New `preserveTiming` keeps the output on the input's timeline, exactly as long as the input: time no segment covers (and a skipped segment) is the untouched input (`fill: 'input'`, default) or silence (`'silence'`), seams are crossfaded (`crossfadeMs`, default 10), overlapping segments are crossfaded over their overlap.
* **audiobuffer:** `copyOfflineAudioBufferSamplesInto(buffer, startFrame, dest)` copies samples into an existing `Float32Array` without allocating, for loops that read many windows.
* **ffmpeg:** FFmpeg 9.1 prebuilts (`ffmpeg-*-v9.1-2`) with the subtitle encoders (mov_text, subrip, ass, webvtt) used by `exportVideo` text tracks and the `adts` muxer for `.aac` audio files. The version string reads `n9.1` (the release workflows fetch the FFmpeg tag).
* **reader:** New `react-native-sherpa-onnx/reader` subpath (New Architecture only). It has three parts:
  - `loadReaderDocument` / `createReaderDocument` turn an EPUB into a reader document with stable block IDs (`s11.b42`), a `textHash` per block and a `documentKey`.
  - `insertSection` / `removeSection` add app sections; `getReaderBlocks` and `remapLocator` read blocks and remap stored positions.
  - `<ReaderView>` is a native, virtualized Fabric list on iOS and Android with React Native inserts in the reading flow. It reports reading events (visible range, furthest position, section end, jump, tap) and has a `scrollTo` command.
  - `highlights` marks any number of ranges at once (background, underline or text color, overlapping, across blocks); `follow` keeps one in view (`keepVisible`, `center`, `off`) and pauses while the user scrolls (`onFollowChange`, `resumeFollow()`).
  - `mapTextRanges` / `locatorAtTextOffset` map text-buffer ranges onto reader locators; blocks report their `textRange`.
  - `createReadAloudTimeline` + `useReadAloudHighlights` highlight the sentence / word being spoken from a TTS timeline (exact sentences, estimated or aligned words, custom word splitter).
  - See `docs/reader.md`.
* **reader:** Every format the SDK reads, best effort:
  - `loadReaderDocument` opens EPUB, FB2, MOBI / AZW3, PDF (text layer: paragraphs, headings by font size, running headers and page numbers hidden, bookmarks as contents, page labels), scanned PDF and CBZ comics. Page documents have one section per page whose first block is the page image (block type and section kind `page`); `createReaderDocument({ pages })` builds one from an image buffer.
  - `<ReaderView pageDisplay>`: `'text'`, `'image'` (full-width pages, the page's text counts as visible where it is on the page), `'imageAndText'` or `'auto'`. Page heights are known before a page is rendered; comic pages and PDF pages are decoded on demand.
  - `getReaderToc(doc)`: contents with levels (EPUB, FB2, PDF bookmarks).
  - OCR text for page images: `recognizeReaderPages(doc, ocr, { scope: 'around' | 'all' | { sections }, force })` recognizes page by page and attaches the text (`s{n}.b0.t{j}` blocks with headings, running headers flagged and their places on the page); `onProgress` reports per page whether the model returned text (`hasText`); `attachReaderPageText` attaches a finished OCR buffer.
  - Highlights, search hits and read-aloud on page images are drawn over the page, from the OCR or PDF line boxes (words estimated within a line).
  - `createReaderTextSlice(doc, { from, maxLength })` puts the text from a position on (file text, OCR text, app sections; across page breaks) into a new text buffer for TTS; `createReadAloudTimeline` / `mapTextRanges` take the slice.
  - `saveReaderRecognition` / `loadReaderRecognition`: recognized pages in a sidecar file, written and read natively (`ERR_READER_SIDECAR_INVALID`, `ERR_READER_SIDECAR_MISMATCH`).
  - See `docs/reader.md`.
* **reader:** Text selection, sentences and margin markers:
  - `<ReaderView selectable>`: native long-press selection inside a block (iOS `UITextView`, Android `TextView` in the list); `selectionSnap: 'none' | 'sentence' | 'block'` widens it while the user selects.
  - `selectionMenuItems: { id, title, systemImage? }[]` adds app actions before the system items (iOS 16+ edit menu, Android selection `ActionMode`); `onSelectionAction({ itemId, blockId, start, end, text, sentenceStart, sentenceEnd })`.
  - `getReaderSentences(doc, blockIds)`: sentence ranges per block from one shared C++ splitter (boundaries of the default text segmentation), the same rules the view uses for snapping and `sentenceStart` / `sentenceEnd`.
  - The sentence rules keep built-in English / German abbreviations (`Mr.`, `e.g.`, `z.B.`, `Nr. 5`), initials (`J. R. R. Tolkien`) and German ordinals (`1. Januar`) inside a sentence.
  - `markers: { id, blockId, start?, end?, accessibilityLabel? }[]` with `renderMarker(id)`: the app's own React view in the trailing margin, centered on a block's first line or on the line of a range's end. The SDK has no marker look of its own. Marker views are virtualized (only markers in and around the visible range are mounted, reported by the native list), move with their rows and are re-placed without relayout. `onMarkerPress({ id, blockId })` fires for a tap on the view outside its own pressable children and for VoiceOver / TalkBack activation; each view is one accessibility button. Without `renderMarker` markers are not shown.
  - `onTap` reports `offset`, the UTF-16 offset of the tapped character in the block (absent on rows without text); a tap on a marker view fires `onMarkerPress` instead.
  - `markerHitSize` (default 44 pt iOS / 48 dp Android): square hit area centered on each marker view. On iOS it now also works where it reaches into the neighbouring row (UIKit hit-tests row by row, so those taps went to the row); the nearest marker wins, and over selectable text a long press still selects.
  - See `docs/reader.md`.
* **reader:** Italic and bold are kept for EPUB, MOBI / AZW3 and FB2: each text block carries style runs (`ReaderBlock.styles`: `{ start, end, italic?, bold? }`, UTF-16 in the block text, from `getReaderBlocks(…, { includeText: true })`) and `<ReaderView>` draws them with the italic / bold faces of the theme font (synthetic when a custom family has none). The text, `textHash`, block IDs, offsets and `structureVersion` are unchanged.
* **reader:** `onVisibleRangeChange` reports every block with a part in the reading area: `first` is the block with the line at the reading top (where `scrollTo` puts a line and `firstOffset` is measured, so a saved position restores to the same line), `last` includes a block cut off at the bottom. The furthest position, section ends and jumps keep the 50 % rule. On iOS, `scrollTo` with an offset puts the line at the reading top (below the vertical margin), as on Android.
* **pdf:** `extractPdfTextLayer(source, out, { layout: 'paragraphs' })` joins lines into paragraphs and attaches a reading structure (headings, running headers and page numbers, bookmarks, metadata, page labels).
* **document:** `extractDocumentImages(…, { strategy: 'lazy-lru' })` decodes comic pages on demand; frame info has `expectedWidth` / `expectedHeight` before a frame is decoded.
* **tts:** `synthesize(…, { timeline: true })` returns where each text segment landed in the output audio (UTF-16 range, start sample, sample count).
* **document:** `extractDocumentText` attaches a reading structure (sections, blocks, TOC titles, `dc:` metadata) to EPUB text buffers and returns its summary as `structure`. `extractDocumentImages(source, { scope: 'all' })` also decodes the images inside EPUB text sections.
* **diarization:** Opt-in per-segment silhouette `confidence` (`clustering.computeConfidence`, default **false**, upstream parity). Ported into the shared offline C++ core — not via Kotlin `OfflineSpeakerDiarization`.
* **pcm:** Standalone PCM player: `createPcmPlayer({ sampleRate, feed, ttsInstanceId? })` — play any mono float PCM, not just TTS output. Import from `react-native-sherpa-onnx/pcm`.
* **pcm:** Player controls: `pause()`, `resume()`, `destroy()` on `PcmPlayer`.
* **pcm:** `createPcmPlayer(audioBuffer, { startMs, autoplay })`: `startMs` starts playback at a position (clamped to the buffer; nothing before it is heard, the first `onPosition` reports it). `autoplay: false` creates the player paused there and `resume()` starts it. Default: start at once from the beginning, as before.
* **tts:** Native streaming playback: `generateSpeechStream(text, opts, handlers, { playback: true })` — zero-bridge-PCM playback.
* **tts:** `emitChunks` option on `generateSpeechStream`: opt out of chunk callbacks when only playback is needed.
* **tts:** `autoDestroy` option on `generateSpeechStream`: auto-destroy the internal player after stream ends (default `true`).
* **tts:** `TtsStreamController.player` — access the native playback player for pause/resume during streaming.
* **tts:** Batch playback: `tts.playFromSink(generation)` — play last synthesis result directly from native sink; now returns `TtsBatchPlaybackController` with a `player` handle for `pause()`/`resume()`/`destroy()`. *(breaking: return type changed from `void`)*
* **tts:** Native PCM sink architecture — batch synthesis results stay in native memory (Android `FloatArray`, iOS `std::vector<float>`) until explicitly requested.
* **tts:** `getTtsSamples(instanceId, generation)` — new native method to retrieve PCM from the sink on demand.
* **tts:** `saveTtsAudioFromSink(instanceId, generation, ...)` — save audio directly from native sink to file/SAF without JS PCM round-trip.
* **tts:** `GeneratedAudio.getSamples()` — async method returning `Float32Array` from native sink.
* **tts:** `GeneratedAudio.numSamples` / `GeneratedAudio.generation` — metadata fields available synchronously after synthesis.
* **alignment:** native-first standalone APIs: `alignTextToAudioFromPath`, `alignTextToAudioFromPcm`, `alignTextToTtsSink`, and `getAudioDuration`.
* **alignment:** new JS helper `alignTextToTtsSink(text, generatedAudio, options)` for zero PCM bridge round-trip when aligning TTS output.
* **alignment:** unified shared C++ alignment engine for proportional, estimated, and accurate modes (single segmentation/timing implementation across Android and iOS).
* **alignment:** optional offline `onProgress` on `AlignTextToAudioOptions` with `OrchestrationProgress` payload. Progress fires at the start of each alignment step and uses mode-specific `totalSegments` semantics documented in alignment offline docs.
* **vad:** offline segmented mode (`segmentation.mode: 'auto'`) now includes orchestrator-style progress plus phase-3 edge-case hardening: deterministic zero-result behavior for no-speech segmentation, documented fail-fast/no-retry policy, and explicit callback error propagation semantics.
* **separation:** `createSeparation`, `detectSeparationModel`, and `assertSeparationCustomConfig` for Spleeter and UVR model families (Android & iOS).
* **separation:** Offline batch `separate(OfflineAudioBuffer, OfflineAudioBuffer[], options?)` with optional offline segmentation (`mode: 'auto'`, progress, error recovery).
* **separation:** Live overload `separate(LiveAudioBuffer, LiveAudioBuffer[], options)` returning `SeparationPipelineHandle` — mandatory `continuous_frames` segmentation policy; no separate `createStreamingSeparation` factory.
* **separation:** Example app `SeparationScreen` — batch + file/mic live overload, phased progress, stop/restart. Known MVP limits: mono-downmixed stem outputs (stereo stems planned); boundary artifacts possible on segmented live runs (see future-work overlap/crossfade doc).
* **offline engines:** `signal?: AbortSignal` on offline `transcribe`, `enhance`, `separate`, `punctuate` and `synthesize`. It is checked before the call and before each segment and retry; a segment already running in native code finishes first. On abort the SDK releases its temporary buffers, the output buffer stays empty and the promise rejects with `code: 'ORCHESTRATION_CANCELLED'`, `name: 'AbortError'` (`isOrchestrationCancelledError`).
* **offline engines:** `OrchestrationProgress` for audio input has `currentSegmentStartMs` / `currentSegmentEndMs`: where the current segment is in the input audio.
* **stt:** Offline `transcribe(…, { onSegment })` is called as each part finishes with `{ segmentIndex, segmentCount, startMs, endMs, durationMs, text, speechSegmentId?, textSegmentId? }`. With segmentation off it is called once. Errors thrown by the callback are ignored.
* **offline engines:** The same `signal?: AbortSignal` on offline audio tagging `tag`, language identification `identify` / `labelOfflineSegments`, speaker identification `enrollOfflineSegments` / `labelOfflineSegments` / `verifyOfflineSegments`, `alignTextToAudio` and offline VAD `process`. Checked before the call and before each segment (alignment: each anchor and retry). Target segment buffers stay empty, temporary buffers and link maps are released; `enrollOfflineSegments` removes the speakers it already enrolled; a live VAD `segmentOut` keeps what was appended. Segmented language-ID and speaker-label calls with a signal run span by span instead of one native pass.
* **audiobuffer:** `createOfflineAudioBufferFromRanges(source, ranges, { gapMs, targetSampleRateHz, signal, onProgress })` copies time ranges of a mono offline buffer into a new offline buffer, e.g. only the speech parts. Ranges are clamped, sorted and merged; `gapMs` inserts silence between them. The copy runs in bounded chunks through a spool file. The result has a `mapping` (`sourceStartMs`, `sourceEndMs`, `outputStartMs`, `outputEndMs`) to translate result times back to the source. No range left rejects with `AUDIO_INVALID_ARGUMENT`; abort rejects with `ORCHESTRATION_CANCELLED` and releases the accumulator and its spool. See `docs/audiobuffer-offline.md`.
* **audiobuffer:** `createOfflineAudioBufferFromDifference(mix, part, { gain })` creates a new offline buffer with `mix − gain × part`, sample by sample, in the shared native audio buffer code (Android and iOS). Both sources need the same sample rate and channel count (`AUDIO_SAMPLE_RATE_MISMATCH`, `AUDIO_CHANNEL_COUNT_MISMATCH`); the shorter one counts as silence past its end. Use it for "everything except the isolated voice": the original mix minus the extracted voice. See `docs/audiobuffer-offline.md`.
* **audio-tagging:** Offline segment events have `segmentCount`, `startMs`, `endMs` (like STT `onSegment`); `totalSegments`, `startTime`, `endTime` (seconds) are deprecated. `onProgress` has `currentSegmentStartMs` / `currentSegmentEndMs`.

### Bug Fixes

* **videobuffer:** `exportVideo` to mkv/webm wrote the video and audio tracks with FlagDefault 0 (no default track), because FFmpeg's Matroska muxer takes the flag from the stream as-is. Both are now marked default, as in mp4/mov.
* **videobuffer:** `exportVideo` with `fromUs > 0` started the video at `fromUs` but the sound at 0, so picture and sound were out of step by `fromUs`. The output timeline now starts at 0 for both.
* **videobuffer:** `exportVideo` to mkv/webm failed with `VIDEO_ENCODE_FAILED` when the sound was above 48 kHz (e.g. 96 kHz): resampling down to Opus' 48 kHz produced short frames that libopus rejects. Audio now goes through a FIFO into whole encoder frames.
* **audiobuffer:** On Android, `createOfflineAudioBufferFromLive` with a different `targetSampleRateHz` kept the full-rate intermediate buffer alive until the app released everything. It is released after resampling.
* **android:** In app release builds with R8, progress and decoded-chunk callbacks that native code calls by name (`onProgress`, `onChunk`, `onVisualizationProgress`) were removed, and `VideoBufferService`, `ImageBufferService`, `OcrNative` and `SegmentBufferEventBridge` were renamed. File decode, decode / save / video / TTS / diarization / document / visualization progress, live video and image events, OCR progress and segment events then failed at runtime. The SDK's consumer rules keep them now; `yarn check:android-jni-keep-rules` fails when native code looks up a name that no rule keeps.
* **package:** The npm package now contains every file an app build reads from `third_party/`: the iOS FFmpeg tags (`IOS_RELEASE_TAG`, `IOS_VSW_RELEASE_TAG`), `ANDROID_VSW_RELEASE_TAG`, the libyuv, pdfium and onnxruntime tags, and the ONNX Runtime headers the iOS pod compiles against. Without them an installed package built iOS without FFmpeg (the setup script skipped it, the podspec then dropped `HAVE_FFMPEG`) and did not compile on iOS at all (`onnxruntime_cxx_api.h` missing). `npm pack` now checks the sources first (`prepack`), `yarn check:package-files` checks the packed file list, and CI fetches only `include/` of the pinned ONNX Runtime commit before packing.
* **android:** Minified release apps (R8 full mode) crashed at startup in `androidx.startup`: Play asset delivery pulls WorkManager 2.9 with Room 2.5, whose `WorkDatabase_Impl` lost its constructor. The SDK now depends on `androidx.work:work-runtime:2.12.0` and keeps Room database classes in its consumer rules. Apps need compileSdk 35+ and AGP 8.6+ for that WorkManager.
* **audio:** `saveAudioAsFile` / audio conversion to `m4a` failed with the SDK's FFmpeg (`ENCODE_FORMAT_INIT_FAILED: Failed to allocate output context`): the muxer was guessed from the file name, and only `ipod` claims `.m4a`, which the prebuilts do not build. The container now comes from `format` (`m4a` → mp4 muxer with the `M4A ` brand, `aac` → `adts`, `opus` / `ogg` → ogg, …). AAC also failed to open (`ENCODE_CODEC_INIT_FAILED`): the encoder capability probe was compiled out (`#if defined` on an enum value), so AAC got 16-bit samples instead of float. `aac` needs the `adts` muxer (SDK prebuilts from `9.1-2`); without it the save rejects with `ENCODE_FORMAT_UNSUPPORTED` instead of failing obscurely.
* **audiobuffer:** Arrays from `getOfflineAudioBufferSamplesSlice` / `getLiveAudioBufferSamplesSlice` (and visualization frames) are native memory that the JS engine did not know the size of, so dropped slices piled up (over 300 MB for 60 ten-second windows on a phone) before a garbage collection ran. Their size is now reported as external memory pressure.
* **tts:** Android system TTS: `onIsLanguageAvailable` answered `LANG_AVAILABLE` for a request with an unknown three-letter country (e.g. `deu` / `AUT` with only `de-DE` installed), because the unmapped country was treated as no country. The two-letter form (`de` / `AT`) already answered `LANG_NOT_SUPPORTED`. Both now do.
* **tts:** Android system TTS: a synthesis request with a country that cannot be resolved (e.g. `deu` / `AUT` or `de` / `AT` with only `de-DE` installed) was matched to the bare language and synthesized with the `de` voice, because the unresolvable country was treated as no country. It now matches no voice. Requests without a country are unchanged. iOS has no system TTS mapping.
* **textbuffer:** Android: `TextSpoolReplay.extractCheckpointText` (the JVM replay helper for `fullIfSpooled`) returned `,` instead of the checkpoint text, because it searched for the closing quote of the value starting after the whole text. A replay then let any journal partial replace the committed transcript. It now reads the value up to its closing quote and honors escapes. The production replay lives in the C++ TextRegistry and was not affected.
* **video:** `exportVideo` with `codec: 'hevc'` to MP4 / MOV is tagged `hvc1` (parameter sets only in the `hvcC` box, none in the samples) instead of FFmpeg's default `hev1`. Apple players (QuickTime, Photos, Safari, AVPlayer) and many upload pipelines need `hvc1`. VPS / SPS / PPS that an encoder repeats in front of key frames are dropped from the samples for these two containers; Matroska / WebM output is unchanged.
* **video:** `exportVideo` with `codec: 'hevc'` (and H.264 from a length-prefixed encoder) could write a file that played its first frames and then no more, with no error. A sample whose first NAL unit is 256 to 511 bytes long starts `00 00 01 xx`, which the framing check took for an Annex-B start code, so the sample was "converted" and its NAL units came out corrupt (reserved NAL types, 5 of 150 frames decodable at 1280x720 on iOS; smaller sizes happened not to hit it). The framing of a sample is now known from the encoder's own codec config (Annex-B for MediaCodec and FFmpeg, length-prefixed for VideoToolbox) and only converted when the muxer wants the other one. The shared length-prefix check (`LooksAvcc`, `LooksLengthPrefixed`, used by the Android decoders) now walks the whole sample before it decides it is Annex-B.
* **video:** Android: video that MediaCodec cannot decode now decodes with the SDK's FFmpeg decoder instead of failing with `decoder produced no target frame` after about 2.4 s. 10-bit HEVC (Main10, as recorded by many phones in HDR) and tiny clips (e.g. 16x32 H.264) failed in `exportVideoFrame`, `exportVideo` and frame iteration. "Software decode" now means FFmpeg, as on iOS and the host: the Google MediaCodec software decoders (`c2.android.*`, `OMX.google.*`) only come after it. They rejected these streams or accepted packets without ever emitting frame 0. The stream's bit depth is part of the decoder choice, so 10-bit skips the 8-bit hardware decoders. A hardware decoder that fails on a stream (no frame, input errors) hands over to FFmpeg once, with a `codec.midstream` log line. Cancels and range errors no longer use up that one switch. FFmpeg narrows 10-bit 4:2:0 to 8-bit NV12 (limited range 64..940 becomes 16..235; the transfer curve is not touched, so HDR PQ / HLG sources are not tone-mapped). A decoder that cannot decode a stream now fails with `VIDEO_CODEC_UNSUPPORTED` and the decoder's name instead of `VIDEO_DECODE_FAILED`, and the export's decoder info names the decoder that ran after a switch.
* **video:** Android: `VideoPreviewView` showed nothing for 10-bit HEVC (Main10) and for tiny clips (e.g. 16x32 H.264). The preview chose its decoder without the stream's bit depth and ranked the Google MediaCodec software decoders ahead of FFmpeg, so it picked an 8-bit decoder for a 10-bit stream, or `OMX.google.h264.decoder`, which accepts packets and never emits frame 0; the preview could only draw MediaCodec output. The preview now plans like decode (hardware, then the bundled FFmpeg decoder, the Google software decoders last, 10-bit skips 8-bit decoders), and has a CPU renderer for FFmpeg frames (converted to RGBA and posted to the same surface) used only when MediaCodec cannot show the stream; normal clips keep the zero-copy MediaCodec path. A MediaCodec decoder that takes packets and emits no frame for 2 s, or fails to open, hands over to FFmpeg once, resuming at the current position, with a `video.preview decoder=... switching to ...` log line. 10-bit is narrowed to 8-bit as in decode (no HDR tone mapping). iOS already played both through the system decoder and is unchanged.
* **video:** `VideoPreviewPlayer.seekTo` with the default `exact` mode showed the wrong picture on Android and iOS. Decoding started at the keyframe closest to the target, which can come after it (a seek to 1.567 s in a clip with keyframes every second showed the keyframe at 2.0 s), and a decoded frame was hidden or shown by its position in the stream, so with B-frames a picture before the target (a seek to 100 ms showed the frame at 33 ms) or the one after it was shown. An exact seek now decodes from the keyframe at or before the target and shows the frame nearest to it, the same frame an exported still at that time is, and nothing else. A paused picture is also no longer advanced by the next decoded frame (a seek to 1.567 s paused on the frame after the target). `keyframe` and `closestKeyframe` seeks are unchanged.
* **video:** `exportVideoFrame` and image buffers made with `sampling: 'times'` returned the frame that covers the time (the last one starting at or before it), not the nearest one as documented. A time rounded to whole milliseconds usually lies a little before the frame it names, so `1033000` µs gave the frame at 1000 ms instead of the one at 1033.3 ms. The frame nearest to the time is now returned (the midpoint rule used for `fromUs` / `toUs`), which is also the frame an exact preview seek shows. `fps` and `strideUs` sampling are unchanged.
* **video:** Android: after the preview drew a stream through FFmpeg (10-bit HEVC, tiny clips), the next clip on the same view could no longer use the hardware decoder and played through FFmpeg on the CPU (`configure surface` failed). The FFmpeg renderer posted frames with `ANativeWindow_lock`, which keeps the surface connected as a CPU producer and MediaCodec cannot configure on it. FFmpeg frames are now drawn through EGL/GLES (RGBA texture, same libyuv colour matrix, range and rotation; mirror in the shader), and the EGL surface is destroyed when the renderer closes, which disconnects the producer. The preview player also closes the old renderer before it opens the next one and releases the window reference it took from `nativeAttachSurface` (it was never released).
* **video:** iOS: releasing a preview player could crash the app (`EXC_BAD_ACCESS` in `objc_retain` under `DecodedSampleBufferRenderer::Flush`). The preview renderers kept a bare pointer to the view's display layer; when the view was unmounted while the player was released, the release flushed a freed layer. Both iOS preview renderers now hold their own reference to the layer for as long as they can flush it.
* **video:** Android: the `*.secure` MediaCodec decoders and encoders (and any codec that requires the secure-playback feature) are no longer registered in the codec catalog, so no decode, encode or display plan can pick them; they only work with protected surfaces and DRM. Unused code is gone with them: `VideoCodecCatalog.find()`, `nativeSetHwCodecs` and the global hardware codec name setters of the MediaCodec decoder and encoder (a decoder or encoder without a planned codec name already failed with `unavailable`).
* **video:** Android: the end of a stream no longer fails a healthy decode that is merely slow. Queuing the end-of-stream marker gave up after 100 tries (about a second) when the decoder's input slots were still full of the packets fed ahead; it now keeps collecting output while the decoder produces, and fails only after 3 s without output and without a free slot.
* **video:** iOS: the `VideoPreviewView` picture ran ahead of the reported position for every clip without an audio track (the example showed `00:00:13` burned into the picture at position 0:03, then the picture froze at the last frame). The display layer follows the audio synchronizer; a silent clip had no synchronizer, so the layer had no timebase and showed each frame as soon as it was enqueued. Not specific to 10-bit HEVC: 8-bit H.264 and HEVC with and without B-frames behaved the same, and clips with audio were in sync. A preview without audio now gets a standalone `AVSampleBufferRenderSynchronizer` as its media clock and the display layer joins it (live previews are unchanged).
* **video:** Android: `VideoPreviewView` froze after a seek past the end of the audio track in a clip whose audio ends before its video (the clock stopped, the picture and position stayed on the first frame, and pause / play did not recover it; seeking back before the audio end did). The audio feeder reports its end once, immediately after such a seek, and the controller discarded it when the first picture was shown, so the position kept following an audio estimate that never advances. The audio end now carries the seek generation and survives the first frame. iOS follows the audio synchronizer and was not affected.
* **video:** Android: a hardware H.264 stream with B-frames (720p High profile) showed nothing in `VideoPreviewView` and exported at about half the speed of the same clip decoded in software. A MediaCodec decoder behind a reordering stream emits its first frame only after it has been given 10 to 18 packets (measured on a MediaTek decoder). The preview renderer stopped feeding at 4 packets in flight, and counted a packet as in flight until its frame was released, so the decoder never emitted and after 2 s the silence watchdog switched to FFmpeg; the export session submitted one lookahead packet per 20 ms output wait, so every frame cost two wait timeouts. The preview now feeds the decoder until it refuses input (a burst of packets per pump, the end-of-stream marker is retried when the input was full), and the export session feeds ahead before it waits and treats a full decoder input queue (`VIDEO_TRY_AGAIN`) as a signal to collect output, not as a failure. The silence watchdog still reports a decoder that never emits, but only after it was given 32 packets, refused input, or the stream ended, so a slow feed of a deep reorder is not a failure. The 150-frame 720p B-frame clip exports in 2.9 s instead of 6.3 s. The MediaCodec renderer's feed, hold and watchdog logic moved into a host-testable `SurfaceCodecRenderer` over a small codec port, with a fake decoder that withholds output. iOS shares the decode session and is unchanged in behaviour.
* **video:** Android: the codec planner picked the legacy OMX codec names (`OMX.MTK.VIDEO.DECODER.AVC`, `OMX.MTK.VIDEO.ENCODER.HEVC`) ahead of the Codec2 ones (`c2.mtk.avc.decoder`, ...) although both exist. Providers of the same tier and rank were ordered by the byte order of their names, where `OMX` sorts before `c2`; nothing in the design asked for it. Google recommends Codec2 and vendors may drop OMX, so within a tier `c2.*` now comes before `OMX.*`, the OMX name stays as the next candidate, and the `*.secure` variants (protected content, one instance, 1080p) come after the regular ones instead of between them. Applies to decode, preview and export, and no longer depends on the order the platform lists the codecs in.
* **video:** Android: `exportVideo` of a clip of only a few frames (a range of one to a few frames, or a very short source) failed with `VIDEO_ENCODE_FAILED: encoder produced no config` when MediaCodec's hardware encoder was used, for H.264 and HEVC. The export waited for the encoder's codec config (SPS / PPS) before writing the container header, but a hardware encoder only releases it, together with its first packets, once it has seen as many frames as its pipeline is deep, or after end of stream. The export now keeps encoding while it holds the packets back, ends the stream when all frames are in and still no config has arrived, and takes the config from wherever the encoder delivers it, a codec-config buffer or the `csd-0` / `csd-1` of its output format. The wait is bounded (60 frames or 32 MiB of held packets, then the export fails with the same error) so a broken encoder cannot make it buffer a whole clip. VP9 has no codec config and still does not wait for one. iOS was not affected.
* **video:** Android: `exportVideo` with `codec: 'hevc'` wrote files that could not be decoded. MediaCodec's HEVC encoder gives VPS / SPS / PPS and every sample in Annex-B, and the SDK rewrote the samples to length-prefixed but kept the Annex-B parameter sets as the muxer extradata. FFmpeg's MP4 / MKV muxers take Annex-B extradata to mean Annex-B samples and rewrote the already length-prefixed ones to nothing, so the file listed every frame (`out frames: 150`) with empty samples and no decoder, the SDK's own or any other, could show a frame (`decoder produced no target frame`, or `sample offset` on tiny clips). Samples now use the same framing as the extradata the muxer gets (H.264 and VideoToolbox HEVC stay length-prefixed with avcC / hvcC). Files written by the old build stay empty. Android decoding of HEVC and H.264 from MP4 / MKV also reads the NAL length width from the avcC / hvcC record (`lengthSizeMinusOne`) instead of assuming 4 bytes.
* **video:** `exportVideo` with `fromUs` / `toUs` keeps exactly the frames in the range. A frame is in `[fromUs, toUs)` when its midpoint is, so the output length is the range rounded to whole frames, ranges that share a boundary hold every frame once, and a range shorter than one frame keeps the frame at `fromUs`. Before, the frame at or before `fromUs` was included and the frame at `toUs` too, so a trim gave one frame too many (376 instead of 375 frames from 7.5 s of a 20 s 30 fps clip). The output now starts at time 0 with its first frame, and the audio is cut at the same frame edges; before, the video kept its source timestamps while the audio started at 0, so a trimmed clip with sound was out of sync by `fromUs`. Image buffers made from a video range use the same rule.
* **videobuffer:** `exportVideo` `segments` follow the same frame rule as `fromUs` / `toUs`, and every segment lasts whole frames. A range keeps the frames whose midpoint is in `[fromUs, toUs)`, so segments that share a boundary, also one inside a frame, hold every frame exactly once, and a range shorter than a frame keeps the frame at `fromUs`. Before, a range kept the frame covering its start, so a frame at a seam inside it was in both ranges, and that first frame was cut short on the output. On the output, each range now lasts from its first kept frame to the end of its last one, and its sound is cut at those edges, so picture and sound stay aligned at every seam; before, the sound was cut at the requested times. Blanks are rounded to whole frames at the output frame rate the same way (frame k is in the blank when its midpoint is before `blankUs`, at least one frame) instead of ending with a shorter black frame. Overlays, text cues and a buffer sound are timed on this whole-frame output timeline, and the file is as long as its frames.
* **video:** iOS: frames decoded with VideoToolbox keep their exact timestamp. The output time was converted through floating-point seconds and truncated (2033333 µs came back as 2033332 µs), so from about 2 s into a 30 fps clip a frame was mapped to the frame before it and the next one was never found. `exportVideo` of longer clips failed with "decoded frame missing" or "decoder produced no target frame" at any resolution, with or without B-frames. Timestamps are now rescaled in integers.
* **video:** `exportVideo` no longer fails on clips of about 5 s or more with "decoded frame missing" or "decoder produced no target frame" (`VIDEO_FRAME_OUT_OF_RANGE` / `VIDEO_DECODE_FAILED`), most often with B-frames. When the decoded-frame cache evicted one frame to stay in its memory budget, it freed the memory of every frame that no lease held, so cached frames, including the one just decoded for the export, stayed listed but were gone. Eviction now frees only the frame it drops. The frame a request asks for is held from decode until it is handed out. A frame that was decoded and then evicted is decoded again instead of being waited for. A forward pass no longer flushes the decoder at each keyframe. Export reads each frame once and drops it after encoding, so its cache use stays at the decoder's look-ahead window whatever the clip length, and it no longer fills the memory budget that other open video buffers share. The file that backs cached frames reuses freed space instead of growing with every frame.
* **video:** WebM / MKV VP9 export finds the software VP9 encoder. The lookup used the configure name `libvpx_vp9`, but FFmpeg registers the encoder as `libvpx-vp9`, so the encoder always counted as unavailable (`ffmpeg.vp9` reported disabled and VP9 export failed). It is now found by codec id. VP9 export also no longer waits for a codec-config the codec does not have, which made short clips fail with "encoder produced no config" because libvpx buffers frames until flush.
* **detect:** More packs get languages from their name. `ll_CC` locales always count, so Swedish Piper voices (`vits-piper-sv_SE-*`) get `sv`. Written-out language names count (`korean`, `thai`, `russian`, `cantonese` → `yue`), `giga-am` no longer reads as Amharic (GigaAM packs get `ru`), and as a last fallback the name of a single-language corpus gives the language (`wenetspeech`, `gigaspeech`, `vctk`, `ljs`). New `sttPacks` entries in `catalog/model-language-catalog.json` add sourced lists for Parakeet TDT v2 / v3, Nemotron 3.5 ASR streaming and the icefall multidataset pack. The Omnilingual packs and `streaming-zipformer-ctc-small-2024-03-18` stay without languages (no sourced list).
* **punctuation:** Streaming (CNN-BiLSTM) punctuation with `segmentation.mode: 'auto'` ends each sentence with a mark. The worker punctuates one segment at a time and the model rarely marks the last word it gets, so the last sentence stayed open ("… I want to go running") and sentence-boundary segments could end with a comma. Segments the engine cut at a sentence boundary and the tail it flushes at finalize are now closed with a full stop on Android and iOS (a trailing comma becomes one). Length-limit cuts, `mode: 'off'` input and sentence-boundary probing are unchanged.
* **stt:** Segmented offline `transcribe()` (`segmentation.mode: 'auto'`) no longer drops tokens, timestamps and durations. `textOut` gets the tokens of all parts in text order, with timestamps in seconds from the start of the whole input (part-relative time plus the part start). Timestamps and durations are written only when every part has one per token, so the arrays never disagree in length. `onSegment` payloads and the text segments of `textOut` carry the same per-part `tokens` / `timestamps`. `populateOfflineTextBufferIfEmpty` now accepts `tokens`, `timestamps` and `durations` in its options on Android and iOS.
* **stt:** Segmented offline `transcribe()` keeps `lang`, `emotion` and `event` (SenseVoice, Whisper). Each part's values are on its `onSegment` payload and its text segment in `textOut`. `textOut` gets one value per field: the one that covers the most audio time across the parts (earliest part on a tie), empty when no part has one.
* **reader:** Dragging the scroll indicator is a jump, not reading: `onJump` fires once with `cause: 'drag'` when the view comes to rest, from where the drag started, whatever the distance and speed. A slow drag through the book no longer advances the furthest position or fires `onSectionEnd` chapter by chapter. `ReaderJumpCause` gains `'drag'`. See `docs/reader.md`.
* **audio:** `saveAudioAsFile` now calls `onProgress`. Android and iOS send `encode` events while frames are written (when the percent moves by 1 or after 100 ms, at most 99 %) and one `finalize` event at 100 % before the promise resolves. Before, no progress events were sent. See `docs/audio-conversion.md`.
* **audio:** iOS `saveAudioAsFile` no longer runs on the module thread or holds the buffer registry lock while encoding. Decode, release and player calls no longer wait for a running save, several saves can run at once, and aborting `signal` now stops a running save on iOS.
* **audio:** iOS `releasePipelineAudioBuffer` no longer frees an offline buffer's samples while a save or another holder still reads them; the memory is freed when the last holder is done. On Android, releasing an offline buffer during a save now rejects the save with `AUDIO_SAVE_BUFFER_NOT_FOUND` instead of resolving with a truncated file.
* **video:** The audio decoder labelled its first sample one priming length too early, which put the clip's own sound about 21 ms early (1024 samples for AAC from FFmpeg's encoder; MP3, Opus and the Apple AAC encoder by their own priming length) in `exportVideo` to MP4 and MKV, whole clip or range, and shifted the audio that `VideoAudioExtractor` returns and the preview's audio clock by the same amount. The decoder dropped the encoder priming but gave the first sample it kept the pts of the packet that carried the priming; the range trim then cut a second priming length. The sample after the dropped ones now carries its own time, so a sound that sits at source time t is at output time t. The priming is dropped only when the decode starts at the first packet of the stream; a decode that starts further in (a seek, or the pre-roll before a range) no longer drops real samples in its place, which also fixes AAC written with a priming of more than one packet (iPhone). Sources without priming metadata (typical phone recordings) were right already and stay so.
* **video:** The Opus decoder no longer also drops its own pre-skip (read from the stream header): the SDK drops the priming once, for every codec, so Opus clips lost 312 samples twice.
* **video:** Matroska / WebM: the first audio packet (negative pts, it carries the Opus or MP3 priming) was missing from the audio index because the index scan sought through the video stream, and Matroska drops every block before the seek target. The scan seeks through the audio stream now.
* **video:** Matroska / WebM: a clip with B-frames (H.264 or HEVC; any 3 s clip from a phone or an encoder that uses them) failed to export, to give a frame (`exportVideoFrame`) and to iterate with `VIDEO_DECODE_FAILED ... no frame for the requested time`; MP4 / MOV and clips without B-frames were fine. Matroska stores presentation times only, so FFmpeg reports no dts for the first packets of a reordered stream, and the demuxer turned each missing dts into 0, which put those packets in the wrong decode order. And reading a packet seeked to its pts and took the first packet at or after it, but packets come in decode order, so for a B-frame that was another frame. The scan now gives every packet a dts that increases along the file (the missing ones continue the stream's spacing backwards), and a packet is found by its offset in the file. Full exports, ranges, single frames and preview seeks of such clips are frame-exact like MP4.
* **build:** Android: a local FFmpeg build in `third_party/ffmpeg_prebuilt/android` (git-ignored, so it survives a branch switch) is linked only when its FFmpeg version is the one the branch expects (`ANDROID_RELEASE_TAG`, `FFMPEG_VERSION` or `ffmpegVersion`, as Gradle resolves it). CMake used to prefer it over the FFmpeg release even with `sherpaOnnxEnableVideoSwDecoders=true`, where Gradle never takes FFmpeg from there, so a library linked against an older local build was packaged next to the release's FFmpeg and failed at load with `UnsatisfiedLinkError: swr_free`; without the option Gradle copied an older local build into `jniLibs` under the branch's version stamp. A mismatching build is now ignored with a warning that names both versions, and the FFmpeg release is used. Gradle also re-resolves FFmpeg when the headers in `src/main/cpp/include/ffmpeg` are of another version than the stamp says.
* **build:** iOS: `setup-ios-framework.sh` no longer keeps an `FFmpeg.xcframework` that its version stamp contradicts. The audio-only and video-SW builds share one directory but have separate stamps, so after switching the video-SW option the other stamp still matched the tag and the wrong framework stayed. The installed `VERSION.txt` is now checked against the wanted flavor and the stamp.

### Migration Guide

```diff
 // Before
-const audio = await tts.generateSpeech('Hello');
-console.log(audio.samples.length); // number[]
-const pcm = audio.samples;

 // After
+const audio = await tts.generateSpeech('Hello');
+console.log(audio.numSamples);           // number (immediate)
+const pcm = await audio.getSamples();    // Float32Array (lazy)
```

For file saving, prefer `saveAudio()` which now avoids the JS round-trip entirely:
```ts
await tts.saveAudio(audio, '/path/to/output.wav');
```

## [0.4.2](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.4.1...v0.4.2) (2026-04-04)


### Bug Fixes

* **alignment-path:** add support for model paths in alignment result handling ([742f8ad](https://github.com/XDcobra/react-native-sherpa-onnx/commit/742f8ad19c61a2909994ccd34a343cd0283545f5))
* **alignment:** add validation for required model, audio, and text paths in alignment processing ([fdb315d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fdb315db79bd01b6bfd89e4df27e639e72aee095))
* **example:** update subtitle estimation logic to use timingMode for improved accuracy in TTSScreen ([04e0cd9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/04e0cd9ffe8a6061139d479511d574d44da298eb))
* **tts:** update TTS JNI integration to use boxed Integer for callback compatibility ([0d93e7b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0d93e7bebe9d67311c5746244e75b5145e8eefdb))


### Features

* **alignment-ios:** add alignment functionality and character granularity option for TTS subtitles ([ad6e3cb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ad6e3cb76274589592051c68f8863a0b7df592e3))
* **alignment-kotlin:** implement CTC forced alignment helper for audio transcription ([4859590](https://github.com/XDcobra/react-native-sherpa-onnx/commit/48595907719c22cbae93742928beb17c4ed8d352))
* **alignment:** add detectAlignmentModel function and update related types and paths ([37aa88a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/37aa88a5acb0f8e204f0e5d696e3e18c1c979d59))
* **alignment:** add download functionality for alignment model and related types ([0ab53a5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0ab53a5eabafbb4d015e1d3ba3b55766ba8c4065))
* **alignment:** add runCTCForcedAlignment method to interface for audio transcription ([2fc0b70](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2fc0b70b673f8f6c7918caa080e9170464843a45))
* **alignment:** implement alignment auto model detection and validation functionality ([8a7e8bc](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8a7e8bcbf0928bf3f7a5cd1b72c08d5da8ccfbd7))
* **alignment:** implement alignment auto model detection and validation functionality for ios ([36cc213](https://github.com/XDcobra/react-native-sherpa-onnx/commit/36cc2131e0a71775e4c9f4af60c0e0731ce5b8ea))
* **alignment:** implement subtitle model management and update download functionality ([3ced43b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3ced43b868a1befe47bf19e938ba0e08a74bf9ea))
* **build:** add support for ONNX Runtime versioning and patching in iOS framework build process ([6c5d6e0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6c5d6e09f40a707a101b6afced59c782a4d1f657))
* **example:** add GenerateTimestampScreen for generating subtitles from audio files ([4198735](https://github.com/XDcobra/react-native-sherpa-onnx/commit/419873598263ecefe94945778bc498d4eb184e5f))
* **example:** enhance alignment model loading and selection process with improved state management and asset handling ([f84f5bf](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f84f5bfbe70c4c93b4ebe0ba7cf2fddfabb8fc40))
* **example:** redesign model selection and initialization process with enhanced UI and state management ([ad327eb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ad327ebb80c642652b81d002623518a8f52cd276))
* **generate-timestamp:** enhance UI styles and integrate model download functionality ([8d30329](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8d30329cd09534db2e78eee4c16c1d91140f801d))
* **ios:** add text processing utilities for improved subtitle timing and segmentation in SherpaOnnx+TTS ([df71606](https://github.com/XDcobra/react-native-sherpa-onnx/commit/df7160627188fee0f0c0fb80e00f4032fad5afc7))
* **kotlin:** implement text segmentation and subtitle generation in SherpaOnnxTextSegmenter, enhancing TTS functionality with accurate and word-level subtitle options ([eed5cec](https://github.com/XDcobra/react-native-sherpa-onnx/commit/eed5cec5a9fe9c3d3a2c6b78b689ddbf71d32a1e))
* **stt:** add support for token and segment timestamps in Whisper model options for ios ([5e919a1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5e919a172cc64b5c5ac295368edd96d0f86c5b9b))
* **tts:** enhance subtitle generation with new options and methods for improved timing and granularity ([9ba2d98](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9ba2d986721708ed9add71bc45670944dfec32b5))
* **tts:** implement accurate subtitle generation with forced alignment and character granularity support ([d96e106](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d96e106e19d40ebc09d6897c6398fbd0da2f3904))
* **wav2vec2:** add additional model entries to sources.csv for various ONNX formats ([f13a43b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f13a43b5a2ac74b6ef568ae45b9da8da9813dbba))
* **wav2vec2:** add CSV-driven model release asset pipeline and GitHub Actions workflow for building and publishing models ([f0cdd69](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f0cdd69d11355158dd0060cd1ec266e2752e9293))

## [0.4.1](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.4.0...v0.4.1) (2026-04-02)


### Bug Fixes

* **tts:** update TTS JNI integration to use boxed Integer for callback compatibility ([60c9eea](https://github.com/XDcobra/react-native-sherpa-onnx/commit/60c9eeaac910ecf2838ac849b3415b7e4713fb85))

# [0.4.0](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.9...v0.4.0) (2026-04-02)


### Bug Fixes

* address PR review comments - types paths, detectEnhancementModel, AAR header idempotency, docs ([6e9bed4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6e9bed4e601ec992ac81ed16553be170da1edad6))


### Features

* **asset-helper:** add model detection for speech enhancement in SherpaOnnxAssetHelper ([f914f79](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f914f797a59f79efe6d8d6cffbc26ce618384381))
* **asset-helper:** enhance model detection to classify 'gtcrn' and 'dpdfnet' as enhancements ([97d492d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/97d492d3390124203e2e12963bcc68c27297ba5d))
* **build:** enhance build script to dynamically detect onnxruntime_version from upstream scripts and ensure consistency across builds ([cf825bf](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cf825bf5944eb5d5d15dfb0dfefd0d658e2f6c20))
* **ci:** extend model CSV checks and collection scripts to include speech enhancement models ([64f56f3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/64f56f38bc0cbe3c0a3b4962d3395abca839855a))
* **enhancement:** implement speech enhancement functionality with model detection and processing in Android ([90611d9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/90611d9ba0127bb95862fc6315f2a56e938906bf))
* **example:** implement speech enhancement screen with model selection and audio playback features ([ef3ebad](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ef3ebad11779245bb817badbde48f7ebc920a0e7))
* **js:** add comprehensive speech enhancement methods and streaming support ([24ac986](https://github.com/XDcobra/react-native-sherpa-onnx/commit/24ac9869d09c9bbbb98774746754d5a0a417ee69))
* **licenses:** add CSV files for speech enhancement models' license status in Android and iOS ([e46dc6a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e46dc6a7a194194a09a6f16183e8c8f40bc2717b))
* **licenses:** include speech enhancement model licenses in getModelLicenses function ([d42b2f5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d42b2f5c3574fd20e413267a90609c7c9ff1c2bb))
* **model-detection:** add enhancement model detection, validation, and processing wrappers for iOS ([c926a5d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c926a5d22e70b4429817c98e59ba702594c77055))
* **model-detection:** add new source files for enhancement and validation in model detection ([e25605d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e25605d9e08cbc9548fa83a0c0e8faf32fbe3071))
* **model-detection:** introduce enhancement model detection and validation with JNI integration ([c187493](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c187493d51416404f65ba3c4c6cbe59aebfdd030))
* **podspec:** add enhancement directory to iOS podspec for improved functionality ([6056f63](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6056f638038783ed1d45e3b1147833b4b5dbd0d6))
* **release:** update Android release tag format and include ORT headers in AAR ([c7c5b5c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c7c5b5ca7b4bf8e5217229d74061dc1de2d959e8))

## [0.3.9](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.8...v0.3.9) (2026-03-28)


### Bug Fixes

* **resources:** switch to resource bundles for reliable asset packaging; enhance asset path resolution in iOS implementation ([57b1753](https://github.com/XDcobra/react-native-sherpa-onnx/commit/57b1753b0263a3104e812791df67c3337232dbfa))
* **tts:** enhance VITS initialization to handle missing phonemization data gracefully and add lexicon support ([bed7762](https://github.com/XDcobra/react-native-sherpa-onnx/commit/bed77622b912d3007680c4910fddbee16ec6fe7c))


### Features

* **error-handling:** enhance error handling and return structure in STT and TTS initialization methods ([87f56cb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/87f56cb72e6eb18ca91cb018cee2c926306d4e97))
* **extraction-notification:** add extraction progress notifications for archive extraction in Android ([e7fac4f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e7fac4f31ffc8db47ff75272c24bb4720040ef9c))
* **extraction-notification:** enhance extraction methods with notification options for user feedback on Android ([914bb2b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/914bb2b2413aa2fbabfd8905267dec3739393c67))
* **extraction-notification:** implement distinct extraction methods for tar.bz2 and tar.zst with improved notification handling ([7d9fbae](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7d9fbaef76307cdeb4ad6017804f0d15fc031d9b))
* **extraction-notification:** update extraction methods to include notification parameters for user feedback ([07cffb8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/07cffb8897c36c5deaa97e8882402de0118126f2))
* **ios:** add Qwen3-ASR model options to STT initialization and configuration ([6defc32](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6defc3273f31634473add9329fb34d187d167259))
* **jni:** add Qwen3-ASR model support with tokenizer and capability checks ([05979d1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/05979d10e86f1228759dcbb6b892b7dbd35c03cb))
* **js:** integrate Qwen3-ASR model type and options into STT configuration ([bf3cbb3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/bf3cbb36da45bfe02ec2282e7f1212f02426603e))
* **kotlin:** extend Qwen3-ASR model configuration with maxNewTokens and additional parameters ([7e7fb3d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7e7fb3d1f7e0459243284d5d60c8d9badbf9a0ea))
* **licenses:** update Qwen3-ASR model license status to Apache 2.0 in Android and iOS CSV files ([81e1a21](https://github.com/XDcobra/react-native-sherpa-onnx/commit/81e1a21f4f090be8609aaef6978fbe4b9c1b72f3))
* **mm:** implement Qwen3-ASR model support with tokenizer options and validation requirements ([345ae8a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/345ae8a8cb818c3021c7109d12312b6f48232eec))

## [0.3.8](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.7...v0.3.8) (2026-03-25)


### Bug Fixes

* **auto-detect:** enhance model detection logic for Supertonic TTS by excluding additional components and ensuring VITS requirements ([f107cd1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f107cd1b61578ed23d5b6f1957fc3af8161e425a))
* **download:** improve error handling for background downloader configuration failures ([2bc1b7b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2bc1b7bbcc8321c4978dabe0601c74c7f143ce32))


### Features

* **auto-detect:** add support for Supertonic TTS model detection and paths ([6918ca0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6918ca0cdc7e5f26929e671aed740697da2c3c05))
* **download:** add configuration for background downloader notifications and enhance download task management ([5c49864](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5c49864892ccde365014117bf845ae6fd2865b14))
* **supertonic:** implement support for Supertonic TTS model in Android and iOS ([dc87a9f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/dc87a9feee61d073fae231a81e804f14c45eea03))
* **supertonic:** update TypeScript definitions and interfaces to fully support Supertonic TTS model ([c9e6cfe](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c9e6cfe8d1f30d1d79ab5f178788a22a1c188d16))

## [0.3.7](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.6...v0.3.7) (2026-03-24)


### Bug Fixes

* address all review feedback - AbortSignal leaks, startedAt preservation, retry abort, per-path cancel, patch verification ([4f2b8c9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/4f2b8c940f9bb7b77b385a5ca6b2e2543c640d91))
* address PR review comments - path validation, CSV parsing, concurrent safety, doc anchors ([0faddc4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0faddc45101a6b9e419100b74fe1c9bf59a37bb5))
* **audio:** enhance swr_convert input handling in decodeAudioFileToFloatMono for improved audio conversion accuracy ([5203d6c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5203d6cebe60245593996be9b4571e0de13d9f30))
* **audio:** update swr_convert input handling to use extended_data for improved audio conversion accuracy ([e1ab02b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e1ab02b710fe7ab17a73e345628a801bdb3ffa41))
* **ci:** prevent overwriting model license CSVs when syncing between Android and iOS directories ([380bb46](https://github.com/XDcobra/react-native-sherpa-onnx/commit/380bb465bd2781e838a931e468f12acf624bf5d8))
* **download:** handle promise rejection in resumeDownload to prevent unhandled errors ([a8a344f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a8a344ffd1f711ff0fd24b8156569b673cfc52b3))
* **download:** implement recursive directory removal for native asset extraction and model deletion ([53a2797](https://github.com/XDcobra/react-native-sherpa-onnx/commit/53a2797df48e7edebc5bcc1b57dfaf286f9db1f4))
* **licenses:** prevent re-downloading archives for CSV rows with unknown license types when a license file is present but not usable from Hugging Face ([cbb313e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cbb313e414d9aa59ee104453cfdca7041e8e2f6e))
* **numSteps:** clarify default numSteps for Zipvoice and Pocket in README and documentation, ensuring consistency across platforms ([c5a5ccb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c5a5ccb762cbacc3621c936d0a50f36f843ce6b5))
* **options:** set model specific options for voice cloning models ([2ad7c3e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2ad7c3e02f784f6e91c0c09a9ef05865e66ad565))
* **test:** update Zipvoice handling in KNOWN_ISSUES and model detection tests to clarify lexicon requirements and error handling ([412b960](https://github.com/XDcobra/react-native-sherpa-onnx/commit/412b960cadf1f2b053121a197eb241335d01e6fc))
* **tts:** improve error handling for reference audio in Zipvoice and Pocket TTS, ensuring non-empty referenceText and clarifying requirements for voice cloning ([b1d0255](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b1d0255575e7d7ed8afe06b8a9a341ab44ac7b13))
* **tts:** mark ttsInitState as volatile in TtsEngineInstance for thread safety ([5306411](https://github.com/XDcobra/react-native-sherpa-onnx/commit/53064118da99b9113b349fe6354118a1207d7273))
* **tts:** update Zipvoice requirements to enforce lexicon presence and clarify dataDir usage in TTS model validation ([9e0a961](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9e0a961b56c7ab49bde941128c09b3a46764f963))


### Features

* **assets:** add readAssetFileAsUtf8 method for reading asset files in Android and iOS ([fe33084](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fe3308471bd2b9850ff98f51277d3b63e08f6921))
* **decode_audio:** add decodeAudioFileToFloatSamples function to decode audio files to mono float samples with optional resampling ([f0bdbf7](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f0bdbf7bdff585e3d095c807956ef735bbb3cacf))
* **decode_audio:** add method to decode audio files to float samples with target sample rate in SherpaOnnx ([ec834b3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ec834b371e673d94d7a6e9548124f5931bd25a53))
* **decode_audio:** implement decodeAudioFileToFloatSamples method in SherpaOnnxModule for audio decoding to float samples with target sample rate ([c3b25c8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c3b25c8e78087086cdfe573048d45490cfe2b272))
* **dither:** add dither parameter to STT configuration for improved audio processing ([87c4f57](https://github.com/XDcobra/react-native-sherpa-onnx/commit/87c4f57b9834829af2422d3aaff081075b87866e))
* **download:** add highlevel ensureModelByCategory function for streamlined model management, including download, extraction, and state handling ([747ad98](https://github.com/XDcobra/react-native-sherpa-onnx/commit/747ad98d61b39cef1960ac9143ea0f5547914889))
* **download:** enhance model download options and improve path resolution ([cc270f2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cc270f2ba5a401a9124455e2a1c49c42111ab657))
* **download:** implement bulk purge functionality and active model operations ([91fa977](https://github.com/XDcobra/react-native-sherpa-onnx/commit/91fa977fc99841e89772cd994585a74193dd6f48))
* **example:** enhance TTSScreen with new state variables and debounced parameter updates for TTS model options ([3b46b2b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3b46b2be7916ac26f7ba1ac171923f22c0941a96))
* **extraction:** implement per-source-path cancellation for concurrent extractions and enhance documentation ([43adc19](https://github.com/XDcobra/react-native-sherpa-onnx/commit/43adc1921c0bc8f139acc0c67026611455abf54f))
* **ios:** implement voice cloning support for Zipvoice and Pocket models, including validation for reference audio and text requirements ([fba5650](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fba56503418da7f85fe68a9cf37a5a9a31f09743))
* **licenses:** add automated license status CSV generation for ASR and TTS models ([a97badb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a97badb4cb70c2c546b75c49cde2be49639ad620))
* **licenses:** add script to update commercial use status in model license CSVs based on predefined mappings ([6d79c19](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6d79c19d6e14b6c3c3722c73979e6879c97bacf7))
* **licenses:** add third-party license files for FFmpeg, libarchive, ONNX Runtime, Opus, Sherpa ONNX, Shine, and Zstandard ([3117c98](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3117c98600f30ae1f5e57cd16c2ac6faa6409759))
* **licenses:** enhance CSV generation scripts with detailed logging and error handling for ASR and TTS models ([5d16a57](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5d16a5718fe184cc0de5137e4b1cd43f0fdd575d))
* **licenses:** enhance model license CSV script to fetch license information from Hugging Face MODEL_CARD for vits-piper assets ([f093c5e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f093c5eaaf54f1a26f1dd1209197d8c27febacac))
* **licenses:** improve model license CSV script with enhanced logging and handling of empty values ([b5745f9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b5745f99c248a78cb94a387bb87669483f1feaa6))
* **licenses:** update model license CSV script to support fetching license information from README.md in addition to MODEL_CARD for eligible assets ([089201a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/089201a5b25ebf7b263d9cddfc17a8a5b1c3e22f))
* **qnn:** include QNN model licenses in the license retrieval process and add expected CSV structure ([67dd38b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/67dd38b7149d9daefd05bd0db7d1ee5ac0604107))
* **sherpa-onnx:** add iOS build script and update framework tagging for sherpa-onnx integration ([0f5ae25](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0f5ae25e489cf8f10b841404150aacc3995be147))
* **stt:** enhance detectSttModel with error handling and hardware-specific checks for improved validation feedback ([183821a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/183821ad30f7d726c0f628dc2e895b01f68c7c45))
* **tts:** add error handling to detectTtsModel for improved validation feedback ([60843b2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/60843b223123a2f64fe92de49398796842a88d72))
* **tts:** enhance TTS initialization logging and error handling, including detailed error messages for model detection and instance creation failures ([923cd8a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/923cd8af7c56b47b606de1655d9d488751ce59f7))

## [0.3.6](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.5...v0.3.6) (2026-03-17)


### Bug Fixes

* **archive:** resolve Promise on failure, dedicated stream close callback, consistent progress semantics ([22f1df0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/22f1df0adc0821c48f951deff9b7dc00bc9b5c7e))
* **ci:** resolve NDK root path in Android build workflow to ensure correct toolchain usage ([de9ad6c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/de9ad6ced4abea63cb917c6c31dd3b414a56d45a))
* **gradle:** pinned and unified gradle version to 8.13 ([0bfbd01](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0bfbd01e4024017eed2c4515cbca0f2345aacf1b))


### Features

* **android:** implement extraction and cancellation for .tar.zst files in SherpaOnnxArchiveHelper and SherpaOnnxModule ([fa1b4be](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fa1b4be39d134cdd9164b0b292a15b4c7d3bf402))
* **archive:** implement stream extraction for tar archives with JNI support ([4e72f77](https://github.com/XDcobra/react-native-sherpa-onnx/commit/4e72f7786c3fc42ec328e06f4cf352e842604c68))
* **ios:** add extraction and cancellation methods for .tar.zst files in SherpaOnnxModule and update supported events ([68f0f9e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/68f0f9e81374bb3391eb96f9c54428c0103ed070))
* **ios:** add methods for listing and extracting bundled archive asset paths for .tar.zst and .tar.bz2 formats ([6a39ae7](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6a39ae70d588041fdbcf007cbdcb4d4c0d903302))
* **jni:** add support for extracting .tar.zst files and enhance extraction documentation ([de60ef8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/de60ef8acc291d42be27cad3f8d781e6c429890b))
* **js:** add methods for listing and extracting .tar.zst and .tar.bz2 archives from Android assets and filesystem ([e2e9c20](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e2e9c20630bf7be3a7118dcc7fc987fdbd8a882e))
* **js:** implement extractTarZst function and cancellation method for .tar.zst files in NativeSherpaOnnx ([69e7334](https://github.com/XDcobra/react-native-sherpa-onnx/commit/69e7334447e688162ed1f8cd455728aa2e0ac023))
* **kotlin:** add methods to extract and list bundled archive asset paths for .tar.zst and .tar.bz2 formats ([8d15d99](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8d15d99dd6a088c326d00c791e5faca7d3c356bb))
* **libarchive:** enable zstd support in build scripts for iOS and Android ([73ada1c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/73ada1ccd5eab6f027a7c41e7e9fc7ac2765dd7b))
* **package:** add extraction module to package.json for TypeScript and JavaScript integration ([3aa0949](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3aa094926b5c1f047a1870600d190d997040ab4d))
* **zstd:** add build scripts for zstd on iOS and Android platforms ([de7ebde](https://github.com/XDcobra/react-native-sherpa-onnx/commit/de7ebdef56127c742a7ef773d83dca5ca4c6088d))
* **zstd:** add extractTarZst and ExtractZstProgressEvent exports ([01b1bdd](https://github.com/XDcobra/react-native-sherpa-onnx/commit/01b1bddbdcd87130bbd7cd282fd6be3b031fce63))
* **zstd:** enhance build script for zstd by adding host-tag detection and toolchain validation ([1137835](https://github.com/XDcobra/react-native-sherpa-onnx/commit/11378352d1044da55aa69da79d359c2a5284c749))

## [0.3.5](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.4...v0.3.5) (2026-03-13)


### Bug Fixes

* **podspec:** exclude vendored framework headers and update library search paths for iOS builds ([3d3540b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3d3540b324772b1e0ab1376099816dd16e64fc2d))

## [0.3.4](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.3...v0.3.4) (2026-03-10)


### Bug Fixes

* address PR review comments - JNI ref leaks, Kokoro/Kitten model check, lexicon single path, FindLexiconCandidates correctness ([dd3b3c9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/dd3b3c9a139fd27ba218912b6435ad5eda2f7ab8))
* address review comments from PR [#33](https://github.com/XDcobra/react-native-sherpa-onnx/issues/33) ([9efadb9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9efadb937be6e09dd9a3537caf3d2033eb4def24))
* **audio_conversion:** enhance audio conversion API to support content URIs on Android and improve error handling ([6d910fc](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6d910fc3d45921fdf5dd555fd36117e4f63ac3dd))
* **audio_conversion:** optimize accumulation buffer management to reduce memory overhead during audio conversion ([28ef0ed](https://github.com/XDcobra/react-native-sherpa-onnx/commit/28ef0ed1a5f859fcbe2db2bd5656cfa6c30451b5))
* **audio_conversion:** update AVAudioConverter input status constants for consistency and clarity ([0d5abd2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0d5abd20cc7d12c84f280381a8ace9151f8a09d3))
* **build-opus:** ensure Opus configure script generation and install autotools dependencies for iOS builds ([d4a76ed](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d4a76ed4287183b2c485093b2833b66c0863ee05))
* **docs:** ensure proper resource release in transcribeFile method and improve error handling ([c25de1d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c25de1d14e08fe3e585ed80488b15b0e349b27f7))
* **docs:** standardize arrow notation in comments and documentation for consistency ([363abe1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/363abe19b98aa2c42d67ad9df1e4addd410f1d39))
* **ffmpeg-build:** fixed build script for ffmpeg xcframework to include libshine ([ec398ac](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ec398ac41f32b8e90d519158b4f6e9f613227130))
* **ffmpeg:** unified library name for ffmpeg ([0fee16c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0fee16c48823136711413317990b0c772f9abb7a))
* **gradle:** qualify `exec` calls with `project.` in the prebuilt download script ([7521314](https://github.com/XDcobra/react-native-sherpa-onnx/commit/752131422b64fd3c5e69e0fe10c871ccd93f5274))
* **lib-update:** fixed automatic update for libarchive and ffmpeg ([14223a4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/14223a4cc1b228978db9de4ac5c03193f60a1be1))
* **libshine:** enable macOS support ([cd60285](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cd602855926dcbde8d6bc00c30751a79a7cb7d5b))
* **ort:** version management ([8a075d9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8a075d9d4afed63c8faaa1d73a17b6dc31885539))


### Features

* **build-number:** add support for ios framework buildnumber ([82f04c3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/82f04c3a3256d136b1ca2a9a083af12c4018cd5c))
* **build-opus:** added build script for ios xcframework ([4b7b02c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/4b7b02c23955d75f0a6f9fc33779c6bc436f89e3))
* **build-opus:** added build script for opus for android ([32b56cf](https://github.com/XDcobra/react-native-sherpa-onnx/commit/32b56cf108476df2cd23c2896f63b187bb7560d7))
* **bzip2:** enable BZip2 for libarchive and update iOS framework disable logic ([3ac40b8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3ac40b84ec57ac275caad3d6a76fafb58fc8499e))
* **ci:** added full workflow simulating a fresh app installation including our sdk ([2b46400](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2b464001b20a6bd53274f4eb82f0a0a6074c06fb))
* **device_info:** implement getDeviceQnnSoc method for Android and iOS to retrieve SOC model information ([e71964d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e71964da93584d57817642714f733f20dc8cffd1))
* **disable:** setup disable flag for libarchive ([3127c04](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3127c04367dced8b3b90ed690c70bff46a334de7))
* **ffmpeg-build:** add libopus to ffmpeg build script ([34fcfa9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/34fcfa9702dffe89eec703874fe2c6b73b4fdad7))
* **ffmpeg-ios:** added missing support for audio conversion for ios ([2f9d36a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2f9d36a9831dad1e4e74bf1f8907028c72dfb0c0))
* **ffmpeg:** add build script for minimal FFmpeg iOS framework ([7d833ef](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7d833efe8257cd205a3b5ac5328a10a8d44077b6))
* **ffmpeg:** add opus support to FFmpeg build for iOS ([bba2d5b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/bba2d5b8f58c755dc7be68676dc245a8cfefff10))
* **ffmpeg:** analog to android you can now disable ios build with ffmpeg included ([c77d8f9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c77d8f973564319070b6d7018bc63d5710327ce7))
* **file_management:** add copyFileToContentUri method for Android to facilitate saving local files to SAF URIs ([d1193dd](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d1193dd5ee030f03b980c08afd252a2e4129a00e))
* **libshine:** create build script ([2e62ee8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2e62ee89aaf13812d57da3f53ac8752c26532c87))
* **m4a:** add support for m4a bidirectional convertion ([fc30445](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fc30445fa73f9fa8ac6ba7f328af6c64c6073f81))
* **model_detection:** implement ApplyQnnBinaryModel function to enhance model asset detection for QNN-capable devices ([c387f5c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c387f5ccc60761837cd115135e1a6d9b3ac51afe))
* **model_management:** add Qnn category support and implement device SOC retrieval for QNN models ([9ce6ce6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9ce6ce6f331c826850fd0bc73e18bd03583ac5b2))
* **model-detection:** add support for lexicon file detection and language candidate retrieval in TTS model detection ([cb55e73](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cb55e73b7c290a0ae2cbb24ccdfad92dad5da09b))
* **model-detection:** enhance TTS model detection logic for Matcha and Zipvoice variants ([227bf07](https://github.com/XDcobra/react-native-sherpa-onnx/commit/227bf07726093eda48e4009a35b1568f5d54f9f2))
* **model-detection:** implement FindDirectoryUnderRoot function to locate directories under a specified root in the file tree ([cd0af1a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cd0af1affc0ec07c5e5ada6782e2e3ce63f028f6))
* **model-detection:** implement vocoder fallback for Matcha TTS model detection when no separate vocoder is provided ([b92efac](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b92efac3a09fd2a3f6db461385663c22d69d981b))
* **opus:** add opus and its audio types to the sdk ([415ee09](https://github.com/XDcobra/react-native-sherpa-onnx/commit/415ee093aa912240eb5755f6c266f3d0c89c6fbd))
* **pocket-tts:** add support for Pocket TTS model with reference audio requirement and enhance error handling ([fffb180](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fffb180a59b780a17e3bd949997f078caedc2793))
* **podspec:** added ffmpeg support ([6530814](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6530814400ca47d72908fce834b737012df5da91))
* **validation_android:** add validation for STT and TTS model paths ([1dfe107](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1dfe107b438fa9aa4701965375a9932f4e0839b0))
* **validation_ios:** implement validation for STT and TTS model paths to ensure required files are present ([b56e909](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b56e9095f5cb514bf7537f2c8f7218d18af28631))

## [0.3.3](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.2...v0.3.3) (2026-03-04)


### Bug Fixes

* apply all PR review comments ([5754a32](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5754a327398822ab95ec79b357a5f7ce59a72eb0))
* **audio:** ensure processSttAudioChunk accepts only number[] for compatibility with serialization across platforms ([d4a0abb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d4a0abb008951c0963566964cd8c766765ff203a))
* **build-scripts:** add support for Android build by duplicating prebuilt onnxruntime library to match hardcoded version requirement ([3e157eb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3e157eb2b39f96b408125a8f1ebf39fdd2a9c190))
* **detect_paraformer:** enhance paraformer model detection and handling for streaming scenarios ([c14abac](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c14abacf23597a50da432cfd7c0fbf8d6f79860c))
* **kotlin:** defer recognizer creation to main looper to prevent SIGSEGV during model switching ([3528a36](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3528a36346c061bd7811232d20f9f478089b19dc))
* **model-detection:** enhance Fire Red ASR and CTC detection logic to support single-file models and improve model resolution ([e0701f9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e0701f9cd50f5aec62c8dc0d84062e1043c65a62))
* **model-detection:** enhance model detection logic for zipformer and improve handling of paraformer and CTC models ([3946931](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3946931798d356a0466cc49cf325612f34dde215))
* **model-detection:** refine tone CTC detection logic and enhance model resolution for T-One and other CTC models ([e835d6b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e835d6b5ca51b5f1e1f8b4b8d81c2e2c1a7231e9))
* **model-detection:** update FireRed ASR detection logic to include conditions for Whisper encoders and decoders ([9cca5d8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9cca5d825a19f3b22efde407cf67717180ff11ea))
* **podspec:** add iOS framework setup script execution and include AVFoundation framework ([c5fb8c9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c5fb8c955fe6eb0483c30bc8478e037c73c1b645))
* **review:** apply PR review feedback - debug logging guards, zipformer_ctc collection, version backfill, background init thread, rename IsOnnxFile ([052a1ca](https://github.com/XDcobra/react-native-sherpa-onnx/commit/052a1caa3b346c1a46722525205b5e6976e39ebd))
* **setup-ios-framework:** improve version checking logic to avoid stale framework downloads ([7ea9e34](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7ea9e341233968589fa9cae55697a37cd9f8be63))
* **version_extraction:** update paths to tag files for sherpa-onnx, ffmpeg, and libarchive to use module root ([d9a9abc](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d9a9abc965ef1bae61459231f0e44de3d03847d2))


### Features

* **js_bridge:** update modelType options to include 'moonshine_v2' ([c146376](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c146376b7513a3ce5265da1b7b1a8e7ce058d0e8))
* **model_detection:** add android support for Moonshine v2 and exclude files by name in ONNX detection ([a60417a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a60417a5ee3d93ab5fb7318c271e21455863e7fb))
* **model_detection:** add ios support for Moonshine v2 and exclude files by name in ONNX detection ([eb8a2a1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/eb8a2a14de6651dcadc3e937adf4f7b526911d9a))
* **model-detection:** add detection for VAD and TDNN models with appropriate error handling as unsupported models ([eac22fc](https://github.com/XDcobra/react-native-sherpa-onnx/commit/eac22fc51baa07e511ddbe6a938cf833e74725c6))
* **model-detection:** added guardrails and support for detecting hardware-specific models and return appropriate error messages ([b69db76](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b69db765658525c317f9c7a0b77b962292f95b19))
* **pcm-live-stream:** add PCM live stream creation and data handling functions, including base64 decoding and event listeners ([4820223](https://github.com/XDcobra/react-native-sherpa-onnx/commit/482022314bba0228de75883d7efe18a13b7e42d7))
* **pcm-live-stream:** enhance PCM live stream functionality with dynamic capture rate selection and resampling support ([96413bb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/96413bb70321e0121e9c228de3d6dafd7eb4d465))
* **pcm-live-stream:** implement PCM live stream capture for Android and iOS, including start/stop methods and event emissions ([ebd24b8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ebd24b87838c2b9a7f7a2c4834e7608e8cbe4090))
* **pcm-live-stream:** updated example app to use own streaming api ([dca367f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/dca367fd41c47373faccf1f9e96355374ef9a923))


### Performance Improvements

* **audio:** optimize base64 PCM decoding to use Float32Array for improved performance and reduce GC pressure; update callback types for onData method ([d56832a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d56832aa2847f7450143a598a1f09d3de12a95e0))

## [0.3.2](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.1...v0.3.2) (2026-03-01)


### Bug Fixes

* address PR review comments - ordering bugs, iOS defaults, perf, i18n, peerDeps, signing ([b443d58](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b443d584978678426064d42725950bb2d45a0d96))


### Features

* **bridge_spec:** extend interface with new streaming STT and TTS methods, including initialization, processing, and endpoint detection ([25a4ee9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/25a4ee9b1451c319bb075107d2bfb7feb1bd116b))
* **ffmpeg_flag:** introduced a gradle flag to disable the ffmpeg library to solve double linking issues ([dc2db8e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/dc2db8e6d9655631868be17c7b0b6cb6719b1251))
* **kotlin_helper:** implement SherpaOnnxOnlineSttHelper for streaming STT, including model path resolution and configuration management ([12b402a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/12b402aafc8fb8898943f713b9a6e91efe3b98d9))
* **libarchive_flag:** add support to disable libarchive in the Android build via gradle properties ([63779d9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/63779d9f5589c4e71c37cf5051f6b3f658cdf826))
* **module_wiring:** integrate online STT functionality and enhance TTS methods with request ID support ([9d51c4a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9d51c4a2f30dbb7f8f9807e164d06a3999e56643))
* **online_stt_ios:** implement Online STT functionality with initialization, stream management, and waveform processing ([c2c3aa3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c2c3aa3c3ed2462eed4225d34ab79939a779955c))
* **online_stt:** refactor initializeOnlineStt to initializeOnlineSttWithOptions for improved parameter handling and flexibility ([8e6f763](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8e6f763b1a1cea06fbdff888f1bf1c7e6dc24c24))
* **online_tts_ios:** update TTS streaming implementation to unify native helper for Android and iOS, adding request ID support for event routing ([36a81f0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/36a81f0ccdf2d5460db178e05bb0eb68d082f7bd))
* **stt_auto_detect:** add support for Tone CTC model detection and auto detect for online stt models ([d4d7b00](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d4d7b00c79c7474a03e8c7f33cbcc2739d02a3ed))
* **stt_live:** implement live transcription functionality with audio input management and UI updates ([042a0f6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/042a0f64b57a6b56f6dcbff14388c6a105429663))
* **stt_streaming:** add streaming STT functionality with initialization and processing methods ([2bf0dc7](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2bf0dc72f67ecb6a13a63cb6b2784f8dd803f003))
* **tts_streaming:** enhance TTS stream handling with request ID support and improved unsubscribe logic ([8d35f22](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8d35f221b5f03b7b221a1452ccc14323e69376b3))
* **tts_streaming:** enhance TTS streaming implementation with new streaming engine support and improved state management ([ea3d9f5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ea3d9f5f445f8c4da37ef5febfab2fd697376e6d))
* **tts_streaming:** introduce streaming TTS engine with support for incremental speech generation and PCM playback ([2158f97](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2158f97ee195110c6b5848c98dce2e2247b38b32))
* **types:** add streaming STT and TTS types, including model configurations and endpoint detection options ([76ea2b0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/76ea2b02a5b3578a378210e5e337f92a59ec3a98))

## [0.3.1](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.3.0...v0.3.1) (2026-02-27)

# [0.3.0](https://github.com/XDcobra/react-native-sherpa-onnx/compare/v0.2.0...v0.3.0) (2026-02-27)


### Bug Fixes

* **.gitignore:** update sherpa-onnx path to ensure correct submodule inclusion at the repository root ([9c014cc](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9c014cc98a4ddf63f3a49e00be5f026964c9ab5f))
* **aar:** adjust codegen source paths for standalone AAR build to support both Windows and Linux environments ([9b4934a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9b4934abbc54d23102933e15767e7684f804b3c5))
* **aar:** enable generated code inclusion in standalone AAR build and streamline codegen paths ([b529d79](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b529d79f285c6af3ec1c545f807e2a8a2b3c6de0))
* **aar:** reintroduce includesGeneratedCode in package.json and refine codegen task dependencies for improved AAR build process ([d5fb75f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d5fb75fbced7274483872d9144617c1e98263722))
* **aar:** remove includesGeneratedCode from package.json and clean up imports in SherpaOnnxModule.kt ([8aab8b3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8aab8b34972297c730c9fc053de1779261e74600))
* **aar:** update codegen paths for standalone AAR build to ensure compatibility in local and CI environments ([436d6f4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/436d6f4bfedab0124c8e684872208b7bf1f67354))
* **aar:** update Node version resolution and codegen paths for improved standalone AAR builds ([acf2dfb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/acf2dfb42be23b62202b95dfdb5fc97be5cb8c73))
* **abort_handling:** improve model download manager with abort handling ([f982962](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f9829623e283654fdc6ed446f0d80cc76c8ce771))
* add JNI exception handling and improve variable naming ([879082d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/879082dc902d0fd652585d6480086cac7121c236))
* address code review feedback for thread-safety and CMake issues ([5bf88f8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5bf88f813809b7f8d54593b29620290d16de6935))
* address PR review feedback for CMake and libarchive configuration ([b8bcc27](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b8bcc276d01d68abdeb042bc024bec3ef13ae159))
* **android:** enforce AdMob app ID requirement for release builds ([ad132da](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ad132da7158d564acf0bba3238f68f41f08fb599))
* **archive_helper:** improve progress calculation in ExtractTarBz2 method ([53fcdc6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/53fcdc6550a07b7ed72ebea657435c3d9e7177de))
* **audio:** validate output sample rate and enforce MP3 constraints in convertAudioToFormat ([720d2e0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/720d2e013c6a635c9311727d2416f130951dd647))
* **build.gradle:** conditionally include extracted .so files in jniLibs for standalone AAR builds to prevent duplicate errors ([24cd108](https://github.com/XDcobra/react-native-sherpa-onnx/commit/24cd1080b111eebad7cd3562aff4b7d1ae4b90f2))
* **build.gradle:** update XmlSlurper import to use groovy.xml.XmlSlurper for XML parsing ([c07308e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c07308edd905974c51c8e4145aba24a37ee5bda1))
* **ci:** ensure Maven publish step only runs if MAVEN_REPO_PAT is set ([5f23a3e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5f23a3efe2f59cec6d157feccdb467ec0586f6ba))
* **ci:** make google-services.json step conditional in app-android-release workflow ([1eb5785](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1eb578590b3606fb631375dc98b509c4eb4349b7))
* **ci:** make google-services.json step conditional in sdk-android workflow to support forks ([8228e10](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8228e10397f494770f45a49bd9da7fdba02c791c))
* **cmake:** add avfilter library to target_link_libraries for sherpaonnx ([074eefa](https://github.com/XDcobra/react-native-sherpa-onnx/commit/074eefa5b17c93cbea4928903af4afa081edfc47))
* convert setup-ios-framework.sh to LF line endings and update version comment ([cab8a57](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cab8a5715dd76fc23fce1da87887bb62210def12))
* **crashlytics:** redact archiveSource to basename to prevent PII leakage ([d256084](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d2560843f1c86e7170ea995ec2d610a8b24a7a75))
* **crashlytics:** update Crashlytics integration to use modular API for setting attributes and logging ([07533e3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/07533e3cf175155d8f562ab85d8112aac3d065ae))
* **detect_stt_model:** improve model detection logic by adding case-insensitive checks and refining conditions for Canary and FireRed ASR models ([bf754cb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/bf754cb845ebbef9c18ede9f26d5c67a91db4e45))
* **detect_stt_model:** update FunASR tokenizer path to use directory instead of vocab.json for compatibility ([225f4ad](https://github.com/XDcobra/react-native-sherpa-onnx/commit/225f4adb8989c081317dcb70d2fd81e2d892c121))
* **detect_stt_model:** update FunASR tokenizer path to use directory instead of vocab.json for compatibility ([74d4986](https://github.com/XDcobra/react-native-sherpa-onnx/commit/74d49862c557414c24d8d69855413ae725dc7f1a))
* **download:** support ONNX model downloads and enhance archive handling ([3e54f46](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3e54f465d8dbbfdc9b8613f48e535a5b5154c8cf))
* **error_handling:** add error source tracking for initialization and transcription processes ([c1243f5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c1243f5ec8ea07c69c13df83a2f7a30668e9d5bd))
* **error_handling:** update error messages in STT and TTS screens to inform users that issues have been reported and will be addressed in future updates ([60fef87](https://github.com/XDcobra/react-native-sherpa-onnx/commit/60fef8754509e65434cfbc0b4871873eaf264e65))
* **extract_progress:** enhance extractTarBz2 progress events by including sourcePath for better tracking during parallel extractions ([900e134](https://github.com/XDcobra/react-native-sherpa-onnx/commit/900e1344fda43c17952a1cadb6e4340719e3ddab))
* **extraction:** implement background extraction for archive files to prevent blocking the React Native bridge thread ([5767e9a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5767e9adaf88a7d7ee3962dd64fd9ccf6e2ebf2c))
* **extraction:** improve error handling by ensuring promise resolution occurs only once during archive extraction ([131875b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/131875ba4bca22651b11d6a3620474718b0353e1))
* **ffmpeg_build:** update linker flags for libshine to accommodate NDK r23+ requirements, allowing unresolved symbols for successful builds ([d5a6e86](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d5a6e860794b966a4e16552df8950f140deae606))
* **ffmpeg:** add -lpthread to libshine linker flags to resolve atfork references ([9608a75](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9608a75cfa39f19d2f26c7e25940f4570a26986a))
* **ffmpeg:** add compiler wrapper to filter unsupported flags for 32-bit ARM builds ([17e1aab](https://github.com/XDcobra/react-native-sherpa-onnx/commit/17e1aab3dafda95ce8bb42121e722c502c51f498))
* **ffmpeg:** add llvm-strip tool to build script for improved cross-compilation ([7ab0703](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7ab070361542b2d05594bbc4debc3d7a2459f17c))
* **ffmpeg:** correct pkg-config file generation and improve error logging for FFmpeg configuration ([41a3a36](https://github.com/XDcobra/react-native-sherpa-onnx/commit/41a3a36fbb063be18f07c27f0dba7d5edcba8f79))
* **ffmpeg:** disable x86 hand-optimized assembly for x86/x86_64 to avoid nasm dependency ([bd806cd](https://github.com/XDcobra/react-native-sherpa-onnx/commit/bd806cd074d3873dc81bac635f06c79f03a4f614))
* **ffmpeg:** improve error handling for libshine prebuilt checks and pkg-config validation in build script ([7589d8f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7589d8f74d10a443b5667d12513afd0bf93d4c1f))
* **ffmpeg:** remove explicit -lpthread from libshine linker flags to avoid conflicts ([552556b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/552556b1c157fc2037d38cf9a9f93d35aa88aa02))
* **ffmpeg:** update assembly disabling logic for x86/x86_64 to avoid non-PIC relocations ([63d9a41](https://github.com/XDcobra/react-native-sherpa-onnx/commit/63d9a41e6966e1e0337db9f4c4eec417d52a0508))
* **ffmpeg:** update build flags to use sysroot for CFLAGS and LDFLAGS in libshine build ([8618a9b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8618a9b8e6e4e441ae8735042c32769cb734216f))
* **ffmpeg:** update encoder list to include libshine and remove post-processing option ([d8e37f9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d8e37f9fa07bf86d641b63c3fbb5cf9edeb1f277))
* **ffmpeg:** update libshine linker flags to include Android NDK sysroot path for libpthread resolution ([add69a8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/add69a89a18eaed9738003a2d99fbf20c9e4cc55))
* **ffmpeg:** use host pkg-config for cross-compilation and add error handling for missing pkg-config ([c3d786b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c3d786b569a41832f64262fd9f47eb02fd0f6f6d))
* **ffmpeg:** use llvm-strip during installation to ensure successful cross-compilation ([3c4c55d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3c4c55daee9822aa8da2df0520e85e7b60b18faf))
* **firebase:** make Firebase plugins and dependencies conditional on google-services.json existence ([6890058](https://github.com/XDcobra/react-native-sherpa-onnx/commit/68900584b29866156bb2f92b45ceb356ba104bd6))
* **framework_setup:** enhance local framework version retrieval with fallback to VERSION.txt ([b5a140b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b5a140b119155b19fb0f860b1a30a9a8ac309ed7))
* **framework:** enhance nlohmann header inclusion logic to prioritize header files and improve search efficiency ([99ef656](https://github.com/XDcobra/react-native-sherpa-onnx/commit/99ef656bb350bc4201a0c34a24b91a231a9a0797))
* **framework:** improve nlohmann header inclusion logic in XCFramework build process ([7727842](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7727842ed70be53878f356fea14581f08824373a))
* **import:** add missing NativeSherpaOnnxSpec import to SherpaOnnxModule.kt ([ce8b721](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ce8b721bba820b77cf647de4202e607e815e8131))
* **jni:** clear pending exceptions in recordNativeErrorToCrashlytics to prevent crashes ([3b9b294](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3b9b294625c583a40f36d4fe0d6fdff33510449c))
* **libarchive:** enhance iOS libarchive setup by automating download script execution and updating podspec configurations ([7bae1f3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7bae1f3618821c4d1ef6d1a8101c08fe5ee40a3c))
* **libarchive:** update iOS and Android release tag handling in setup scripts and package.json ([d046aa4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d046aa43e9dbf7cfd88dd2f20417927cd66e5967))
* **libarchive:** update libarchive source handling in podspec and scripts for improved iOS integration ([55f6a6d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/55f6a6de710de93365f2bb1ff1eb25c0d9c33d3f))
* **logging:** update error logging in generateTts method to remove redundant tag and improve clarity ([1691fc6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1691fc6243299f15b2bed24c756d16cff1f7fe28))
* **MainActivity:** prevent fragment state restoration in onCreate to avoid app crashes on launch ([e6c060a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e6c060ab5d1046520a896d39c59220e429e55344))
* **maven:** correct directory navigation for artifact path resolution ([ebbc284](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ebbc284421864d9d5b6ba30ebd0d06757dade5da))
* **maven:** improve directory handling for artifact metadata and checksums ([d7a48cf](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d7a48cf874703a4da45eba7f07e065cdeb35fcf4))
* **maven:** refine directory navigation comment for clarity ([a97ae10](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a97ae108f3fc024d8bb72018d6e4932c03d2a6ea))
* **maven:** update directory navigation to use git top-level path ([7e37ae2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7e37ae26634ba18ddbac21a8f0dac98426479c68))
* **model_detection:** fix model detection for TTS and STT and adapt to a common project structure ([50c3934](https://github.com/XDcobra/react-native-sherpa-onnx/commit/50c393472260b0a1f67d4de2035e97c9d6641f56))
* **model_detection:** increase file search depth for model detection and token file retrieval to support more complex directory structures ([ce4f417](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ce4f417b2f307de9559079a44c358bdb1a16c66b))
* **nemo_transducer:** enhance model type detection for NeMo transducer to include 'tdt' keyword and update documentation for hotword support ([d5aadd0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d5aadd081516b1ef1f78165dc2ce7b1fc56eb8ab))
* **onnxruntime:** clarify NNAPI handling for arm64-v8a to prevent duplicate symbol errors ([6601f3f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6601f3f556ff80a316b92ec508f1d11e816e9fde))
* **onnxruntime:** no need for compileOnly workaround anymore ([596ee48](https://github.com/XDcobra/react-native-sherpa-onnx/commit/596ee482f64296d9daadb2735c6168cd58e7112a))
* **onnxruntime:** prevent duplicate symbols in NNAPI for arm64-v8a when QNN is enabled ([0c46038](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0c460384811fb38ab9265b3456f841bd5d71e01d))
* **podfile:** add pre_install hook to run iOS codegen for missing spec headers ([94e7873](https://github.com/XDcobra/react-native-sherpa-onnx/commit/94e7873aea9e905c3f62304dabfca7915fb2e0e0))
* **podspec:** update library search paths and linker flags for iOS to resolve undefined symbols for static libs in xcframeworks ([f006501](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f006501891efa5aa5d4159f1e5fbfe0e446faf5d))
* **proguard:** add keep rules for CrashlyticsNativeBridge to prevent R8 removal ([db6a808](https://github.com/XDcobra/react-native-sherpa-onnx/commit/db6a8087182dd4a54bac50246a11296a97ff872e))
* **review:** address PR review comments - sync, use-after-free, cleanup, detection ([131354b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/131354b6a84e9c93d63dd0951bbf6ac14e8a1a70))
* **setup-ios-framework:** add GitHub auth header support to avoid API rate limits ([efc9c14](https://github.com/XDcobra/react-native-sherpa-onnx/commit/efc9c143c2e9b13fdda1ffd66a4ad1f313796b66))
* **SherpaOnnx.podspec, libarchive_darwin_config.h:** enhance libarchive source filtering and update Darwin-specific struct definitions ([2f22ada](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2f22adaeca2b44d07f53c16a2f75fe78cc3c52d0))
* **SherpaOnnx.podspec:** refine libarchive source filtering for iOS integration ([29fa5c2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/29fa5c23d95e4b9adc275b5e4bd45c6df0e7dca6))
* **SherpaOnnxArchiveHelper:** improve error handling in data writing process ([a41e579](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a41e5791c1d528aff89f7979e22c662afe5e94e1))
* **SherpaOnnx:** clean up setup script and improve project root resolution logic ([110df2a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/110df2a9014b2d8c761dc6a2f41ade03c1d19123))
* **SherpaOnnx:** enhance shell script for model download with environment variable loading and error handling ([84346ea](https://github.com/XDcobra/react-native-sherpa-onnx/commit/84346ea9876bd3ec6f55c6e19bfe033b8573c8c6))
* **SherpaOnnx:** improve error handling in SttWrapper initialization by capturing and logging error messages ([08a3ba9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/08a3ba957d748ca3c6b6d1ef684f5e4655addd03))
* **SherpaOnnx:** method signatures and improved setup script for project root resolution ([b21d808](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b21d8081cea5f9b0e845836d87441790eec25291))
* **SherpaOnnxTtsHelper:** improve documentation for parseGenerationConfig method to clarify return behavior and options handling ([e98cc43](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e98cc43a00dc944736813fb54a60fd352176c79c))
* **step4_tts:** add support for Zipvoice TTS with a placeholder for future implementation in Kotlin API ([f681a65](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f681a65a51a2ddcad4c67592878fc5f4d42bb826))
* **stt-wrapper:** add debug parameter to initialize method for enhanced configuration ([d44f028](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d44f0282b440e02f7ccc6cf0c145c6c73cbae360))
* **stt:** ensure safe conversions for waveform sample rate and size in transcribeFile ([b1cf4ff](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b1cf4ffc44680ec06266e6b274851ea8d21ac6b1))
* **tts_cleanup:** update TTS instance cleanup logic to use instRef for stream management and remove unnecessary background release logic ([28352b3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/28352b3a999814af9cb66d157ce6902a7b2d6c8b))
* **tts_error_handling:** run promise resolve/reject on UI thread to prevent lifecycle crashes during TTS initialization ([4bd44f9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/4bd44f947ff993b4e2d5a5bd646a7a50c1f6f376))
* **tts_shutdown:** improve TTS instance cleanup by adding condition variable for stream synchronization and ensuring proper resource release ([1e76622](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1e76622c032b460d977d42f2fbbdd0eacff9179e))
* **tts_shutdown:** override onCatalystInstanceDestroy to properly shutdown TTS resources and prevent memory leaks ([b6f4820](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b6f48208e034124a1f7bcca422221d88eb61e0bb))
* **tts_start:** enhance TTS instance start logic by consolidating error handling and ensuring proper resource initialization ([183a356](https://github.com/XDcobra/react-native-sherpa-onnx/commit/183a356d3ae0801ec6c7645f29c058725fbf9232))
* **tts:** null pointer in wrapper logging ([227d2b1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/227d2b1f7f5f08bf204ed2346126a5e3c2e87405))
* **tts:** update NativeEventEmitter initialization to ensure non-null native module for TTS stream events ([0e9a607](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0e9a6074ed298a6d7914b79c45240659f36c3075))
* **zipvoice_initialization:** implement single-thread executor for TTS initialization to prevent blocking the RN bridge thread and enhance memory management during model loading ([9023d94](https://github.com/XDcobra/react-native-sherpa-onnx/commit/9023d9437c878b1cd2dc3c3c4b3c8f9ef6394157))
* **zipvoice_model_detection:** update vocoder token search to include 'vocos' and enhance zipvoice detection logic for improved model compatibility ([1944ff9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1944ff94f167dd69bea0c1e5d3e9c892fa042aba))
* **zipvoice_model_initialization:** add error handling for distill models without vocoder and update documentation to clarify model requirements ([803c7d9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/803c7d9312a665a7874473d3c6461ebe79cc4a0a))


### Features

* **aar:** disable manual codegen ([801eef3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/801eef361d4457a633730122e9717460afb1a70e))
* **aar:** enhance FFmpeg AAR support and publishing workflow ([8d90c89](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8d90c89adff92fafdd2435f685a9f4652de37c02))
* **aar:** enhance standalone AAR build process with Node plugin and codegen integration ([5b9a4f7](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5b9a4f7a2e524d1a81259cf2f13d6ca926e36c69))
* **aar:** enhance standalone AAR build support with native libraries and Kotlin updates ([dcc18b1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/dcc18b14b1b28fe9015ccac2aaeb0c732d86ede1))
* add comprehensive .gitattributes rules to enforce LF line endings ([f8889ce](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f8889ce3de0eb9475f1ba7f5682cf446712b07a2))
* **ads:** integrate AdMob support with AdsConfig and AdsBanner components ([8cdafe2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8cdafe2a65718ef2c7682b12cfeab65b7e357f69))
* **android:** add AdMob app ID configuration for release builds ([1393d2b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1393d2b40184bb35346d878e97b6faf111a4d064))
* **android:** add QNN support check for sherpa-onnx build and expose API methods ([d1db842](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d1db8427c658ca35cfbbc62fb730ad0585c21bbb))
* **android:** enhance build process to include sherpa-onnx Java API and update workflow documentation ([399e4f5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/399e4f5b094afd79bafa7f2d5b3430cb7d2368de))
* **android:** update Android build workflow to include C API headers and improve layout documentation ([b62f115](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b62f115b8e46b06462bcdd9049786cec05da498e))
* **android:** update build process to include FFmpeg headers and improve extraction logic ([df60c87](https://github.com/XDcobra/react-native-sherpa-onnx/commit/df60c8717c98c6e3678e92c7acef4ff30b79aae2))
* **archive_helper:** add native SHA-256 checksum calculation during archive extraction ([794f70a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/794f70ad74992e4d0d4a92c4cab9a85c1c241fdd))
* **archive_helper:** implement native archive extraction using libarchive and JNI ([5e39f7e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5e39f7ed6ea3916a4f5a7a8d049003909376f350))
* **asset-delivery:** enhance Play Asset Delivery setup with model downloading and signing configuration ([c120608](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c1206083142f733ed3c80037995794e0a6242543))
* **asset-delivery:** implement Play Asset Delivery for Sherpa models ([44f0554](https://github.com/XDcobra/react-native-sherpa-onnx/commit/44f0554d8c80aaef5580b2b17805eb1f705861bf))
* **audio:** add native audio format conversion functionality ([861c905](https://github.com/XDcobra/react-native-sherpa-onnx/commit/861c9052e4c39bdb9c8c7021e08e1680d1ca478e))
* **audio:** enhance audio conversion with libshine support and AAR build setup ([584e5f1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/584e5f12ad32a9922c69714bf83f2989aa74a8ec))
* **audio:** implement ts wrapper for audio conversion with ffmpeg ([7ee2ff7](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7ee2ff784145b0b9270b54715d43304931569ae8))
* **base:** reset ios config to initial state when creating a turbomodule ([ab1d634](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ab1d634f03a77c312e184cf5a341e57b2bcc74b1))
* **base:** update iOS framework setup and configuration ([70ea9e4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/70ea9e4f56968d7afaedae0fcdb2d5f90d4f5ddb))
* **bpe_vocab:** add modeling unit and BPE vocab parameters to STT initialization for enhanced hotword tokenization ([fb54901](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fb54901e64ceeb09c263f83614d8956f4c9e86cb))
* **bpe_vocab:** add support for BPE vocabulary in STT model detection and update result structure to include BPE vocab path ([02da901](https://github.com/XDcobra/react-native-sherpa-onnx/commit/02da90100dc24d6f007f8fcac1c16513ae5e23d4))
* **bpe_vocab:** enhance STTScreen with modeling unit and BPE vocab file handling for improved hotword support ([46cebae](https://github.com/XDcobra/react-native-sherpa-onnx/commit/46cebae0b364c9b0a034a0fbb3bedaf61217a114))
* **build:** add Gradle wrapper script and refactor codegen tasks for improved handling ([cbea11b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cbea11bd74ef68299d518621d4c20de7fbf922d6))
* **build:** enable standalone AAR build configuration and conditionally apply React Native plugin ([08d9f9e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/08d9f9ea64ec0a429581dc29da0d55d1479646a5))
* **c-api:** add C and C++ APIs for Sherpa-ONNX, providing comprehensive interfaces for model configuration and recognition functionalities ([0f0f8af](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0f0f8af8294a25b2ba830ec5a95093840c2fba27))
* **c-api:** introduce C and C++ header files for Sherpa-ONNX, establishing foundational APIs for model configuration and recognition, enhancing usability and integration ([1811c09](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1811c094be1f96be594c637cf0f47a4509fc4a07))
* **cancel:** implement cancellation for tar.bz2 extraction ([6509880](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6509880fe66bd7a1a5407d627db03fc64ca80f54))
* **checksum:** implement checksum calculation using quick-crypto ([0cd5633](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0cd5633ba32e392133a3284bda54b6b9776576a2))
* **ci:** export NDK path to environment variables for improved build configuration ([2f8e8fe](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2f8e8fee07589130b3215961c1ff0ad142cd3f97))
* **cpp_init:** integrate native error reporting to Firebase Crashlytics in JNI methods for improved error tracking ([f32b174](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f32b174e92288b98914462630553ca4facfc26ea))
* **cpp:** add support for new STT models including fire_red_asr, moonshine, dolphin, canary, omnilingual, medasr, and telespeech_ctc, along with their respective configuration paths ([34fecbd](https://github.com/XDcobra/react-native-sherpa-onnx/commit/34fecbd737121ac38d2b0eeac97f789931180386))
* **cpuInfo:** add native module for CPU core count retrieval on Android and iOS ([1a47285](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1a47285356f5b02a6f1c9ca5e037fe6c5e02e93f))
* **crashlytics:** add STT-specific context attributes for enhanced error reporting ([0fd3bfb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0fd3bfb6135e30b8f62cbf13b9d8697667567f24))
* **crashlytics:** enhance error reporting by adding context attributes for model operations and introducing a native bridge for JNI error logging ([c50e8b4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c50e8b4848e878962cf9ee7b95a95e014412c900))
* **display_result:** integrate clipboard functionality for transcription results and enhance UI with share options ([c5931c6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c5931c6ea99214a5aef8273eb2eb9cacff0f9c4c))
* **download_screen:** add Model Management screen and update navigation structure ([09e0054](https://github.com/XDcobra/react-native-sherpa-onnx/commit/09e00547fa680e33c36295782e04b6a527791bb9))
* **download:** enhance download progress tracking with speed and ETA calculations ([f8a513e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f8a513e9dc315c2ec31ce81207de3fb204332cdb))
* **download:** enhance model download management with category-based functions and progress tracking ([f612038](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f612038da83bec44ff52a8f7a3b724cb4346a1b9))
* **download:** enhance model download process with support for resuming partial downloads and improved cleanup logic ([9540387](https://github.com/XDcobra/react-native-sherpa-onnx/commit/954038766f492d0914fe763207bfb78ba6c6dde0))
* **download:** implement example app model download functionality for Android and iOS ([23e2526](https://github.com/XDcobra/react-native-sherpa-onnx/commit/23e252693675a42d026e13bed2c19bdb36affd37))
* **engine_cache:** implement caching for STT and TTS engines to persist state across screen navigation, enhancing resource management and user experience ([0ca266c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0ca266cee4a8dbe0e2306026d655badc9af40446))
* **error_handling:** improve error handling and initialization logic by recursive lookup ([7bde3e4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7bde3e4de2f6614ef313fad34d45f71adad090fd))
* **error_handling:** improved error message in ui by forwarding c++ errors ([3532bd3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3532bd339f1079eac64dff00e9ca7e0897a4c748))
* **example_app:** enhance STTScreen with configuration options and improved styling for better user guidance ([e79f044](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e79f044a336ee75864ce18e2530fb7b33c809c49))
* **example_app:** enhance STTScreen with model-specific options and detection logic for improved user experience ([a85a634](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a85a63486e7f8e5a070dc20d415b45e724ae5e88))
* **example_app:** implement model-specific options for noise and length scales based on selected model type ([c6e037f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c6e037f14105bfc3b0a00d3d49feccdfac32c5cb))
* **example_app:** update downloaded models handling to include metadata and size on disk ([616f141](https://github.com/XDcobra/react-native-sherpa-onnx/commit/616f141b5e781ae83c432930f74e4389148d265c))
* **execution_provider:** unify support checks for QNN, NNAPI, XNNPACK, and Core ML under a single `AccelerationSupport` type ([7b952de](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7b952dec212f629e9b67c6f21d01f84543f6644e))
* **extraction:** added helper to extract .tar.bz2 files natively ([33d4890](https://github.com/XDcobra/react-native-sherpa-onnx/commit/33d48908b0ad9f369bbbee39a25ceb66aa95d7f1))
* **fastlane:** add Fastlane setup for Play Store closed testing ([820bd8e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/820bd8e4668e2b9d94dbce938f7d0bcc691953d0))
* **ffmpeg:** add FFmpeg submodule for audio processing ([67ceba2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/67ceba22260ef337d17a459b46816080d8337efa))
* **ffmpeg:** integrate FFmpeg for audio conversion and add build scripts ([5aeb38f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5aeb38f4273acd97e04186c4c8ba263da3324b7d))
* **framework:** add .sherpa_onnx_version file and enhance setup-ios-framework.sh for version management ([37d4c2a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/37d4c2a54289bb2f455f0e8d47ddbe55034ce5bb))
* **hotword:** add support for hotwords validation based on model type in STT initialization and configuration ([a0af6b2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a0af6b21ca7f77591e17dc5034ff0467918fa733))
* **hotword:** enhance hotwords validation and decoding method handling in STT initialization for Android and iOS ([1edd19c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1edd19c6d3485a2e39832ff4fc017cd29bd40b16))
* **hotword:** extend STT types with hotwords support and model type detection functions ([c41cb66](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c41cb66e3606eece1d9235a0023954c611f3dbe7))
* **hotword:** implement hotwords file validation for STT initialization and configuration across Android and iOS ([67c445f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/67c445fd9b685a8a5f5a23c47dc7a1e0befdfa17))
* **hotword:** integrate hotwords options in STTScreen with conditional rendering based on model type support ([e65a316](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e65a31671428fa92074f513d387d3496b0ed07cd))
* **hotword:** introduce SttInitResult interface for improved STT initialization result handling ([377298e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/377298e1c1a560b6672b611c2c557fe66b0393de))
* **instance_management:** enhance STT and TTS interfaces to support instance-based management, adding unique identifiers for improved resource handling and method calls ([dcd6b73](https://github.com/XDcobra/react-native-sherpa-onnx/commit/dcd6b73aa51dba31912b9fe18ba3157292318414))
* **instance_management:** refactor STT and TTS helpers to support multiple instances with unique identifiers, enhancing resource management and initialization processes ([0645792](https://github.com/XDcobra/react-native-sherpa-onnx/commit/06457928dc8291bb22b4d35ce8e81f8e5705c7c9))
* **js_bridge:** introduce new methods for sample transcription and runtime config updates, enhance STT result structure ([652991b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/652991b005f38e43fb9a528482f9972d6b9d01e7))
* **js_init:** initialize Firebase Crashlytics with platform attributes and logging on app start ([5bbe2d8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5bbe2d8de03a3690b81d96a8bb8a9d3f544da2f3))
* **js:** add model-specific options to STT initialization for enhanced configuration flexibility ([fb2ecc2](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fb2ecc20e6cf607f59d58eba6c1ee13f116f9098))
* **js:** add optional parameters for inference configuration including numThreads, provider, rule FSTs, rule FARs, and dither ([f202d91](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f202d915c480b25fb81104a527c368469bb842f4))
* **js:** expand model type options in STT configuration to include new models such as fire_red_asr, moonshine, dolphin, canary, omnilingual, medasr, and telespeech_ctc ([511f761](https://github.com/XDcobra/react-native-sherpa-onnx/commit/511f7613784a6a6f1cd4930d211fe68d0a7911c5))
* **js:** extend STT initialization and runtime configuration with additional parameters for numThreads, provider, rule FSTs, and rule FARs ([0f6ca52](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0f6ca52f648d02e86937a6821247306d0f4b93b9))
* **kotlin_init:** implement CrashlyticsHelper for error reporting and integrate with existing promise rejections ([8dbf7ab](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8dbf7abc31f100fadd7fb6072c78dadb75c68b7c))
* **kotlin:** add hotwords configuration and new methods for sample transcription and runtime updates ([51c7b91](https://github.com/XDcobra/react-native-sherpa-onnx/commit/51c7b91a21cda46c0c9edfdc180c7b855659cef6))
* **libarchive:** add Android build and publishing workflow for libarchive AAR ([a6ee08d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a6ee08de5649edd5ab24ec6fa266feda2799f30b))
* **libarchive:** add patching script for libarchive includes and update documentation for iOS integration ([ce90237](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ce902375af98d4cad0ea9e3a2e856dea910b9991))
* **libarchive:** added libarchive repo ([6486074](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6486074a3161df9d4a4fac31a5b1901cf3cf15bb))
* **libarchive:** implement iOS source management and release workflow for libarchive ([f27bd78](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f27bd78fda2558f74a0e0f17396aeb00781bc781))
* **libarchive:** integrate libarchive support in Android build system with prebuilt options and header management ([6d8fd6b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6d8fd6b78594c354cab454874670956a47273ab0))
* **libarchive:** setup iOS integration with libarchive ([8f06015](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8f060155bc22074b18f2ae1f0e6ecdecaa449013))
* **logging:** enhance model detection with debug option and improve file matching ([2b783b1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/2b783b12742897385654bb6cbfd1c56bccfb697c))
* **logging:** enhance QNN support checks with detailed logging and model source handling in `getQnnSupport()` ([b258e2e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b258e2edd7dd1104ad77958fc1422c1f083ea0e1))
* **maven-build:** setup gradle structure and steps to build AAR artifact ([0a6fa3c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0a6fa3cf295cfcda7deab1a0d6aef98511480499))
* **maven:** added maven release to onnxruntime ([1d711f8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1d711f85a470db0a02765b778fd970a9046d32e1))
* **maven:** enhance AAR creation and publishing workflow for sherpa-onnx ([93620ca](https://github.com/XDcobra/react-native-sherpa-onnx/commit/93620ca36f70345564f46d678a0da2b198ccfa30))
* **metadata:** add model metadata management with lastUsed tracking and LRU cleanup functionality ([f3c4dd5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f3c4dd55640e3ad39d01f9099bfc3b30c1e1e1d8))
* **model_detection:** improve model detection logic and refactor STT and TTS detection logic ([57ae127](https://github.com/XDcobra/react-native-sherpa-onnx/commit/57ae1274fa6d527719adbe03949e4d1a1b0d8e4c))
* **model_download:** enhance model type detection with additional model support and improve type validation ([26fe214](https://github.com/XDcobra/react-native-sherpa-onnx/commit/26fe214d4d5a22ffb5278580e00cd363478d5860))
* **model_download:** implement model download manager ([cf5e40a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cf5e40aac168e8f2568645f35e90f5edd83dabf3))
* **model_management:** add STT model type handling and improve model detection logic ([8ab5c01](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8ab5c01d0b4b70407e1b8b368f2f09055cf466a6))
* **model_management:** add subscription for model list updates in STT and TTS screens to refresh available models upon download completion ([b0b743c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b0b743cae5662c33d4e48d9504f351e487cd8e44))
* **model_management:** implement category-based model management and filtering options ([1511896](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1511896931325d459af588546c7c42b345af88a8))
* **model_path:** enhance getFileModelPath to support model categories in STT and TTS screens ([e15ca9c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e15ca9cfdb7fb9ba96b821cc14c3a33235134ee1))
* **model_size:** update progress reporting to include extracted size and enhance model metadata handling ([d0910fb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d0910fbb01ff7227fd54f0df80ca6a1be8bdd0b1))
* **model_support:** add support for unsupported model detection and messaging ([aaba47a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/aaba47a52c2e8aabe1166a93985a48efe0e26b95))
* **ModelDownload:** implement checksum validation and disk space checks for model downloads ([c360a34](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c360a34bf41c37542d3cb3a99b55e0a31577cbc7))
* **ModelManagementScreen:** integrate @shopify/flash-list for improved performance and add language normalization utilities ([367af7a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/367af7a0b7f787e5d75822ca1bc313cc39d06cc2))
* **models:** add embedded ONNX test models for NNAPI and XNNPACK support ([0aeb527](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0aeb527eca759716f7abb086a3e676b4f41f5628))
* **native:** add support for additional STT models including fire_red_asr, moonshine, dolphin, canary, omnilingual, medasr, and telespeech_ctc with their respective configuration paths ([6cd18fa](https://github.com/XDcobra/react-native-sherpa-onnx/commit/6cd18fa20930e5eb5653ae31859f34a866dbce8b))
* **native:** integrate additional parameters for STT initialization and configuration, including numThreads, provider, rule FSTs, rule FARs, and dither ([557db07](https://github.com/XDcobra/react-native-sherpa-onnx/commit/557db0714d7ec756d5aec6c4fef09cd53bac34df))
* **native:** integrate model-specific options for enhanced STT configuration across platforms ([f789106](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f7891069ba6a3012a2a3e8493f0060832bded34e))
* **nemo_transducer:** add support for Nemo Transducer model detection in STT, enhancing model parsing and error handling ([7506c57](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7506c571ddbd59c0ee8db5e26e403d44016d5587))
* **nemo_transducer:** update documentation to clarify support for both transducer and NeMo transducer models in hotword functionality ([4aa6252](https://github.com/XDcobra/react-native-sherpa-onnx/commit/4aa62525716bb3d55cc78c9cc5d8de9bbf79540a))
* **nnapi:** implement extended NNAPI support with `getNnapiSupport()` API for device accelerator checks and session initialization ([b99de38](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b99de38ef52dca003e481b2fa58f0c9b5e546c96))
* **objc:** enhance STT functionality with new recognition result structure, sample transcription methods, and runtime configuration options ([7604bcf](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7604bcf24a236ac961df4daaea73540fc7e06cfe))
* **onnxruntime:** add ONNX Runtime prebuilt support for Android with build scripts and documentation ([02e152d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/02e152d04d6899898b28b5653495871284854a6d))
* **onnxruntime:** added qnn, nnapi and xnnpack support ([e31380a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e31380a2ad23306ed43924ccc0d2136c8a97ca68))
* **onnxruntime:** implement version pinning and enhance GitHub Release process for ONNX Runtime Android build ([78d0327](https://github.com/XDcobra/react-native-sherpa-onnx/commit/78d0327dd32085b4da82ab272f61163b5f4ebd0e))
* **pad:** integrate Play Asset Delivery support, enabling model management and retrieval from asset packs ([ccf8423](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ccf8423f4efe4f53af8f2b84f4f6d0d01fcc4ab2))
* **podspec:** enhance SherpaOnnx podspec with framework integration and updated build settings for iOS ([b30acf9](https://github.com/XDcobra/react-native-sherpa-onnx/commit/b30acf9a7769adb358eee62d00d80aa5a77b6162))
* **prebuilt:** enhance native library management with GitHub Releases and add download task for missing libraries ([53b5f60](https://github.com/XDcobra/react-native-sherpa-onnx/commit/53b5f6049b615b45809dcefc549a85900c24fc98))
* **privacy_policy:** add link to open privacy policy in web browser in settings screen ([c87237e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c87237e20f442df38479837392c4249511803e11))
* **qnn:** enhance QNN support API to accept optional modelBase64 for session testing and update documentation for clarity ([3289cf3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3289cf36a56e17d54cfceceaf0de4f220ff12082))
* **qnn:** introduce `getQnnSupport()` API for extended QNN support information and update related methods for better usability ([7eb4c2e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7eb4c2e7130f4f2286c98196463d0cce5986d847))
* **recommendation:** enhance model loading with downloaded models and add size/quality hints ([3ccc4a1](https://github.com/XDcobra/react-native-sherpa-onnx/commit/3ccc4a1758ae8d48c569e9813463dd2630b04673))
* **retry:** implement retry mechanism with exponential backoff for model fetching and downloading ([4314479](https://github.com/XDcobra/react-native-sherpa-onnx/commit/431447946eef06f54a960fbdb2641922b610a385))
* **security:** activate proguard for release ([411fa28](https://github.com/XDcobra/react-native-sherpa-onnx/commit/411fa28fc43ebbe821a4e6db4f584df5f89ad7cb))
* **settings:** add Settings screen and integrate ads consent management ([7b20e45](https://github.com/XDcobra/react-native-sherpa-onnx/commit/7b20e4560279424348d8593e0424067e04d67ca8))
* **settings:** implement QNN support check in SettingsScreen with loading state ([1ea96c3](https://github.com/XDcobra/react-native-sherpa-onnx/commit/1ea96c3aa993fd33997f3b3d89bea7f33a603bbb))
* **setup:** integrate Firebase Crashlytics into the example app with setup instructions and configuration ([881260b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/881260b52304828da6f8a0c33ac095c907a2f037))
* **sherpa-onnx-kotlin:** add Kotlin and Java API support in AAR creation and build process ([66b5b90](https://github.com/XDcobra/react-native-sherpa-onnx/commit/66b5b90f8dbc1bb2cbf8767586eb0ecafdd8c199))
* **sherpa-onnx:** add support for retrieving available ONNX Runtime execution providers and enhance AAR creation with C-API headers ([cd34743](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cd34743c21901f73a998a1b650a4d21a752d0ab0))
* **shrine:** add build script and README for libshine MP3 encoder prebuilt ([428f70c](https://github.com/XDcobra/react-native-sherpa-onnx/commit/428f70cebe969b585df0171029ca58795bd682ee))
* **small:** update app branding and modify ad banner settings ([49c27c6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/49c27c6b63d97646874f280a4a0f58f56206a9dc))
* **step1:** load JNI libraries for sherpa-onnx in initialization ([bc6aa27](https://github.com/XDcobra/react-native-sherpa-onnx/commit/bc6aa271120178b5b07eed01dd2149a13cab697b))
* **step2:** streamline CMake configuration by removing lazy binding for sherpa-onnx libraries and adding new JNI module for SherpaOnnx ([e6e5adc](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e6e5adc9514989071ed373e8e48181cc7a625e56))
* **step3:** implement model detection for STT and TTS in SherpaOnnxModule, enhancing Kotlin API integration ([db70647](https://github.com/XDcobra/react-native-sherpa-onnx/commit/db7064780922027da9e53fa95e522b3f2a37e2f7))
* **stt_detect:** add detectSttModel function for model type detection without initialization ([77d2184](https://github.com/XDcobra/react-native-sherpa-onnx/commit/77d21848906e3de1cf0c37990d74e5c0a6b5fe6d))
* **stt_detect:** implement model detection functionality for STT across Android and iOS platforms ([e1f7590](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e1f7590c8dc0708a3a33f492cd0fae199e482de2))
* **stt_languages:** consolidate language support by introducing sttModelLanguages module, replacing whisperLanguages, and adding new language retrieval functions for Whisper, SenseVoice, Canary, and FunASR models ([947c347](https://github.com/XDcobra/react-native-sherpa-onnx/commit/947c347baabfc79141c7b61cfe82135d047224ec))
* **stt, tts:** add runtime type lists for supported models and enhance type exports ([92b48e4](https://github.com/XDcobra/react-native-sherpa-onnx/commit/92b48e412932ec2158d525830d4d350d2f06c8d3))
* **stt:** add hotwords support and enhance recognition result structure ([400b6c0](https://github.com/XDcobra/react-native-sherpa-onnx/commit/400b6c0f7b5127cadc0f4e1ec4ff297447f94663))
* **stt:** add new configuration options for inference threads, provider, rule FSTs, rule FARs, and dither ([a996ea5](https://github.com/XDcobra/react-native-sherpa-onnx/commit/a996ea56ea68846e67eab3bf713e7ad0d3082fa9))
* **stt:** enhance STT model detection with logging and debug options, add support for suffix-based token file search ([f7c84de](https://github.com/XDcobra/react-native-sherpa-onnx/commit/f7c84dee872b0af8bb686dfc8d771c5111282904))
* **stt:** enhance STTScreen with new state variables and file handling for hotwords and rule files, including CPU core count and threading options ([063499b](https://github.com/XDcobra/react-native-sherpa-onnx/commit/063499bcac632e8eb9cd85c2698b2dca4249686d))
* **test_audio:** add test audio files and update build script to copy models and test_wavs into app bundle ([c948361](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c9483616f646bf35e1a62bfaa9dd51b39b5b3878))
* **token_detection:** enhance file search logic for token files with content inspection and improved matching criteria ([31a3647](https://github.com/XDcobra/react-native-sherpa-onnx/commit/31a36471248b26c3fdb8b766417eac7933cabb3a))
* **tts_detect:** add detectTtsModel function for TTS model type detection without engine initialization ([0847cec](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0847cecf3f58d5d6719829f0195d41dc561435cc))
* **tts_detect:** implement TTS model detection functionality for Android and iOS without engine initialization ([aea7e38](https://github.com/XDcobra/react-native-sherpa-onnx/commit/aea7e38845c44fd9183a2e8c030e1f3f9f1f45c5))
* **tts_options:** add new parameters for rule FSTs, rule FARs, max number of sentences, and silence scale in TTS initialization ([049c46e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/049c46e87b3faa0618f2f5a4781ffe0bafdf9594))
* **tts_options:** enhance TTS initialization options with additional parameters for rule FSTs, rule FARs, max sentences, and silence scale ([e1ba23e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/e1ba23e3c6848c8f64569348afc689afa22e85a4))
* **tts_options:** implement last initialized model type tracking for TTS initialization and updates ([63085f6](https://github.com/XDcobra/react-native-sherpa-onnx/commit/63085f699ac91bf3b6955a6a3bf1abf3e5784273))
* **tts_options:** introduce model-specific options for TTS initialization and updates, allowing for tailored configurations based on model type ([d03dcfd](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d03dcfd6418be50ae02b9c9e7d0cad70a2db53ae))
* **tts_shutdown:** implement shutdown method to release TTS resources and prevent memory leaks during instance destruction ([0edd972](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0edd9726ef110e9e47414e039b990012dd696002))
* **tts:** add optional provider parameter to TTS initialization across platforms for enhanced execution flexibility ([8f32d21](https://github.com/XDcobra/react-native-sherpa-onnx/commit/8f32d21c40502917aaf6fd3df9214d59f142c3ed))
* **TtsGenerationOptions:** introduce TtsGenerationOptions for enhanced TTS generation features and update model types ([eb8138e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/eb8138e1a374c0b566382c0b8816460d29ce8372))
* **TtsGenerationOptions:** update TTS methods to accept options for enhanced configuration and add new voice model "pocket" ([5e3974a](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5e3974a32991817ed59c2de42902aad97dddec62))
* **TtsModelDetection:** add support for "pocket" TTS model and enhance detection logic with additional file checks ([334d83e](https://github.com/XDcobra/react-native-sherpa-onnx/commit/334d83e29ec868b984a0e74391bae98638eb0b02))
* **TTSScreen:** enhance ui for TTS generation options ([d9b45a8](https://github.com/XDcobra/react-native-sherpa-onnx/commit/d9b45a8cdb0d088dbafbbc9805f2068b5afec926))
* **TTSScreen:** implement CPU core count retrieval and enhance TTS thread options UI ([0cb2d47](https://github.com/XDcobra/react-native-sherpa-onnx/commit/0cb2d47c0dce54d0c7d68a011b9d720c3c27c2ea))
* **validation:** add progress tracking for checksum calculation and validation ([61fbf96](https://github.com/XDcobra/react-native-sherpa-onnx/commit/61fbf968c0af6318aa2e2ad93697f793dc23668a))
* **whisper_languages:** add Whisper language support with language codes and display names, including utility function to retrieve the list ([cc3c04d](https://github.com/XDcobra/react-native-sherpa-onnx/commit/cc3c04d6621633db05bc7548e5abff6f842d5765))
* **xnnpack:** implement `getXnnpackSupport()` API for checking XNNPACK provider availability and session initialization capabilities ([5f1a10f](https://github.com/XDcobra/react-native-sherpa-onnx/commit/5f1a10f435764c772c7f873a75af2001ef12c880))
* **zipvoice_tts_configuration:** extend nativeCreate method to include rule FSTs, rule FARs, max sentence count, and silence scale for enhanced TTS configuration options ([fea5d00](https://github.com/XDcobra/react-native-sherpa-onnx/commit/fea5d00e025ecd05d269ae443cb596b0dac46120))
* **zipvoice_tts:** implement Zipvoice TTS support via C-API, enhancing TTS capabilities with new JNI wrapper and integration in SherpaOnnxModule ([c248110](https://github.com/XDcobra/react-native-sherpa-onnx/commit/c24811073444d623fdc3f5ff3b36586f29822e9b))


### Performance Improvements

* **sha256:** replaced native sha256 implementation with c++ implementation ([ad8bfcb](https://github.com/XDcobra/react-native-sherpa-onnx/commit/ad8bfcb16e8c60b285e6e37dfeb30a4c03ed8cd0))
