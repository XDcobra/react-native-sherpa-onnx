# react-native-sherpa-onnx — Documentation Index

> For installation and a feature overview, start at the [root README](../README.md).  
> **New to models?** Follow the [How to start](../README.md#how-to-start) reading path under Feature Support in the root README.

This index maps every user-facing guide to its canonical file. Internal and migration docs live in separate sub-folders and are **not** listed here.

Import features from the package subpaths shown in the guides. The root entry provides `testSherpaInit` and the shared [pipeline errors](feature-pipelines.md#pipeline-errors). Use the public model validators, language getters, and buffer APIs in these guides when working with custom configurations, catalog data, or buffer references.

The SDK tooling requires Node `^20.19.4 || ^22.12.0 || >=23.4.0`. The npm package ships the iOS framework setup and PDFium autolinking scripts. Model-export and maintainer scripts live in the source checkout.

---

## Planning

| Guide | Description |
|-------|-------------|
| [memory-and-models.md](./memory-and-models.md) | OOM awareness, model sizing, concurrent engine budgets, buffer planning |
| [memory-pressure.md](./memory-pressure.md) | `onMemoryPressure`: the OS memory signals as a JS event, what the SDK drops first, native usage in the payload |
| [feature-pipelines.md](./feature-pipelines.md) | Named end-to-end pipeline recipes across offline/streaming features |
| [model-setup.md](./model-setup.md) | `FileSource`, bundled/PAD/downloaded paths, discovery APIs, expected folder layouts |
| [model-delivery-pad-odr.md](./model-delivery-pad-odr.md) | Ship models: PAD (install-time / fast-follow / on-demand) & iOS ODR / bundle |
| [model-detect.md](./model-detect.md) | Detection (cheap preflight), init modes (auto vs custom), validation, unified vs feature detect |
| [model-languages.md](./model-languages.md) | Language tables and hints for picker UI / `modelOptions` |
| [model-licenses.md](./model-licenses.md) | Per-model licence data: `getModelLicenses()`, commercial use, obligations, credit |
| [execution-providers.md](./execution-providers.md) | CPU, NNAPI, XNNPACK, Core ML, QNN |
| [engine-lifecycle.md](./engine-lifecycle.md) | Engine init / re-init / destroy rules, busy and not-found codes, cancel at the quiesce step, Android queues and their documented exceptions |
| [sdk-init-bridge.md](./sdk-init-bridge.md) | Public `create*` init versus TurboModule `initialize*` option maps |
| [streaming-pipelines-overview.md](./streaming-pipelines-overview.md) | Shared streaming pipeline lifecycle — handles (`stop` / `flush` / …); **live overload vs true streaming** |
| [native-diagnostics.md](./native-diagnostics.md) | Native crash ring buffer, signal-handler dumps (`SherpaNativeDiag`), snapshot API |

---

## Speech-to-Text (STT)

| Guide | Description |
|-------|-------------|
| [stt-offline.md](./stt-offline.md) | Offline (batch) transcription — file or raw samples |
| [stt-streaming.md](./stt-streaming.md) | Real-time streaming recognition — partial results, endpoint detection |

---

## Text-to-Speech (TTS)

| Guide | Description |
|-------|-------------|
| [tts-offline.md](./tts-offline.md) | Offline (batch) speech generation |
| [tts-live.md](./tts-live.md) | Live TTS entry point — links live overload (`TtsPipelineHandle`) |
| [android-system-tts.md](./android-system-tts.md) | Android system `TextToSpeechService` engine (Kotlin-only, opt-in) |

---

## Voice Activity Detection (VAD)

| Guide | Description |
|-------|-------------|
| [vad-streaming.md](./vad-streaming.md) | Streaming VAD — `createStreamingVad`, Silero / Ten VAD models |

---

## Keyword Spotting (KWS)

| Guide | Description |
|-------|-------------|
| [kws-streaming.md](./kws-streaming.md) | Streaming keyword spotting / wake-word — `createKws`, `keywords.txt`, live buffers |

> Offline/batch KWS is not available. `kws-streaming.md` is the sole KWS surface.

---

## Audio Tagging

| Guide | Description |
|-------|-------------|
| [audio-tagging-offline.md](./audio-tagging-offline.md) | Sound-event tagging — CED / Zipformer oneshot + segmented (`createAudioTagging` / `tag`) |
| [audio-tagging-live.md](./audio-tagging-live.md) | Live overload — `tag(liveAudio, liveText)` (not a streaming audio-tagging model) |

---

## Speech Enhancement

| Guide | Description |
|-------|-------------|
| [enhancement-offline.md](./enhancement-offline.md) | Offline batch enhancement |
| [enhancement-streaming.md](./enhancement-streaming.md) | Live streaming enhancement (native buffer pipeline) |

---

## Source Separation

| Guide | Description |
|-------|-------------|
| [separation-offline.md](./separation-offline.md) | Offline (batch) separation — Spleeter/UVR, Android & iOS |
| [separation-live.md](./separation-live.md) | **Live overload** (offline Spleeter/UVR on live buffers; not a streaming model) |

---

## Punctuation

| Guide | Description |
|-------|-------------|
| [punctuation-offline.md](./punctuation-offline.md) | Offline punctuation restoration |
| [punctuation-streaming.md](./punctuation-streaming.md) | Streaming punctuation pipeline (`createStreamingPunctuation`) |

---

## Alignment / Timestamps

| Guide | Description |
|-------|-------------|
| [alignment-offline.md](./alignment-offline.md) | `createAlignment` — `proportional`, `estimated`, `accurate` modes; `alignTextToAudio()` |

> Streaming alignment is not yet available. `alignment-offline.md` is the sole alignment surface.

---

## OCR

| Guide | Description |
|-------|-------------|
| [ocr-offline.md](./ocr-offline.md) | Offline OCR — `createOcr` / `recognize` (ImageBuffer → TextBuffer + spatial spans); `modelType` `ppocr` · `doctr` · `doc_vlm` |
| [pdf-offline.md](./pdf-offline.md) | Offline PDF text-layer extract + page raster → ImageBuffer (opt-in PDFium); OCR stays explicit |
| [document-offline.md](./document-offline.md) | Offline e-documents (EPUB/FB2/MOBI markup → TextBuffer; CBZ/CBR / image-only → ImageBuffer); OCR stays explicit |

> Streaming / live OCR is not yet available. `ocr-offline.md` is the sole OCR surface. PDF (`pdf-offline.md`) and e-documents (`document-offline.md`) are separate source adapters: extract markup or rasterize/decode images, then call OCR explicitly on the ImageBuffer.

---

## Reader

| Guide | Description |
|-------|-------------|
| [reader.md](./reader.md) | Reader API: EPUB → `ReaderDocument` with stable block IDs → native Fabric `ReaderView` with themes, React Native inserts, highlights, reading events and read-aloud highlighting |

---

## Speaker Identification & Diarization

| Guide | Description |
|-------|-------------|
| [speaker-identification-offline.md](./speaker-identification-offline.md) | Named-speaker enroll / identify / verify; segment-buffer label Out |
| [speaker-identification-live.md](./speaker-identification-live.md) | Live overload — `labelLiveSegments` on `LiveAudioBuffer` → labeled `LiveSegmentBuffer` |
| [diarization-offline.md](./diarization-offline.md) | Offline batch diarization — create / diarize / recluster / cluster embeddings |
| [diarization-named-timeline.md](./diarization-named-timeline.md) | SID × diarization — enroll names, diarize meeting, named who-spoke-when timeline |
| [diarization-streaming.md](./diarization-streaming.md) | Streaming plans (Sortformer); live overload intentionally out of scope |
| [language-identification-offline.md](./language-identification-offline.md) | Spoken language ID (SLID) — Whisper multilingual oneshot + segmented code-switching |
| [language-identification-live.md](./language-identification-live.md) | Live overload — `identify(liveAudio, liveText)` (not a streaming SLID model) |

---

## Segmentation (cross-feature)

| Guide | Description |
|-------|-------------|
| [segmentation-engine.md](./segmentation-engine.md) | Engine, `SegmentLink`, `SegmentLinkMap`, modes, lifecycle — canonical cross-feature reference |

---

## Pipeline Buffers

| Guide | Description |
|-------|-------------|
| [audiobuffer-offline.md](./audiobuffer-offline.md) | Offline audio buffer — append, file-load, read slices |
| [audiobuffer-streaming.md](./audiobuffer-streaming.md) | Live audio buffer — mic capture, ring buffer, streaming |
| [textbuffer-offline.md](./textbuffer-offline.md) | Offline text buffer — segment writing and reading |
| [textbuffer-streaming.md](./textbuffer-streaming.md) | Live text buffer — streaming segment production/consumption |
| [segmentbuffer-offline.md](./segmentbuffer-offline.md) | Offline segment buffer — segment links, maps |
| [segmentbuffer-streaming.md](./segmentbuffer-streaming.md) | Live segment buffer — streaming segment linking |
| [imagebuffer-offline.md](./imagebuffer-offline.md) | Offline image buffer — lazy file create, multi-frame, spatial OCR input |
| [imagebuffer-streaming.md](./imagebuffer-streaming.md) | Live image buffer — compressed ring/spool, FileSource ingest, events, finalize → OCR |
| [videobuffer-offline.md](./videobuffer-offline.md) | Offline video buffer — probe, FileSource open, image/audio extract, frame export, OCR `ptsUs`, [budgets](./videobuffer-offline.md#budgets) |
| [videobuffer-streaming.md](./videobuffer-streaming.md) | Live video buffer — ring/spool, FileSource ingest, events, live audio tap |
| [videopreview.md](./videopreview.md) | Player object + `<VideoPreviewView>` for VideoBuffer preview (A/V, seek, live edge) |
| [audiomix.md](./audiomix.md) | Native audio mixer — mix plans (fades, automation, ducking, crossfades, pan), live playback with plan changes, render, `exportVideo` sound |
| [audiopeaks.md](./audiopeaks.md) | Audio peaks — streaming min / max per bucket for waveforms, copied into a reused `Float32Array` (JSI), bounded memory for long files |

---

## Audio I/O

| Guide | Description |
|-------|-------------|
| [audio-session.md](./audio-session.md) | Global audio session policy and route preference (mic + PCM) |
| [pcm-player.md](./pcm-player.md) | Built-in PCM player — play pipeline buffer output |
| [audio-conversion.md](./audio-conversion.md) | Save / encode and duration probe (`react-native-sherpa-onnx/audio`) |
| [audio-visualization.md](./audio-visualization.md) | Spectrum profiles — `levels` (2D) and timeline `frames` (`react-native-sherpa-onnx/visualization`) |

---

## File I/O & Model Management

| Guide | Description |
|-------|-------------|
| [fileio.md](./fileio.md) | `copyFile`, `readText`, `saveText`, `shareFile`, `shareFiles` — file-based I/O |
| [extraction.md](./extraction.md) | Archive extraction API (compressed .tar.zst / .tar.bz2) |
| [download-manager.md](./download-manager.md) | Runtime model download, background downloads (iOS/Android) |
| [hotwords.md](./hotwords.md) | Hotword / boosted-phrase configuration |

---

## Feature Flags & Builds

| Guide | Description |
|-------|-------------|
| [disable-ffmpeg.md](./disable-ffmpeg.md) | Exclude FFmpeg from the build |
| [disable-libarchive.md](./disable-libarchive.md) | Exclude libarchive from the build |

---

## Advanced / Roadmap

| Guide | Description |
|-------|-------------|
| [KNOWN_ISSUES.md](./KNOWN_ISSUES.md) | SDK-facing known issues (e.g. Pocket TTS voice cloning) |
