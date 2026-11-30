/**
 * Provider checks: every feature that takes an ONNX Runtime `provider` runs
 * the same input once per provider (iOS: `cpu`, `coreml`; Android: `cpu`,
 * `xnnpack`, `nnapi`). Per case and provider it records the cold init, a
 * second (warm) init, the first and the following inference times, the output
 * parity against `cpu`, and whether the accelerator took part of the graph.
 *
 * A request file `provider-checks/request.json` in the app's documents
 * directory (Android: `/sdcard/Android/data/<package>/files/`) runs the checks
 * at start. They write `provider-checks/result.json` after every case, rename
 * the request to `request.done.json` and log `[PROVIDER-CHECKS] finished`.
 *
 * Request (all optional):
 * - `providers`: provider strings, the first one is the parity reference
 *   (default: `cpu` plus the platform's accelerators).
 * - `only` / `skip`: case ids.
 * - `runs`: inference calls per init (default 3; the first is reported
 *   separately).
 * - `phase`: `cold` (default) clears the SDK's compiled Core ML models before
 *   each accelerated provider, so its first init is the first ever; `warm`
 *   keeps them (run it as a second launch: a new process with the cache in
 *   place).
 * - `logPass`: for engines built on sherpa-onnx, one more init per
 *   accelerator with `<provider>:<config>` and `LogSeverityLevel=1`, so the
 *   ONNX Runtime capability summary lands in the device log (default true).
 *   Its time window is in the result for joining with the log.
 *
 * Inputs in `provider-checks/in/`: `speech.wav` (English speech, 16 kHz),
 * `page.png` (a line of English text), optional `transcript.txt` (the words
 * of `speech.wav`, for alignment). Models that the app does not bundle are read
 * from `provider-models/<id>` next to `provider-checks/` (kept out of the
 * request directory so it can be pulled quickly); a case whose model is missing is
 * reported as not measured.
 *
 * Engagement (iOS): `executionProvider` is what the engine reports after the
 * init fallback. In the cold phase the case also records the SDK's Core ML
 * cache (`Caches/sherpa-onnx/coreml/<fingerprint>`): per fingerprint the model
 * format and, per ONNX Runtime session, the compiled and the failed (never
 * compiled) partitions. That shows the fallback step that won and how many
 * partitions Core ML took.
 */
import { Platform } from 'react-native';
import {
  CachesDirectoryPath,
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  TemporaryDirectoryPath,
  exists,
  mkdir,
  moveFile,
  readDir,
  readFile,
  unlink,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  appendOfflineToLiveAudioBuffer,
  createEmptyLiveAudioBuffer,
  createEmptyOfflineAudioBuffer,
  createOfflineAudioBufferFromFile,
  finalizeLiveAudioBuffer,
  getOfflineAudioBufferSamplesSlice,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  appendLiveTextSegment,
  createEmptyLiveTextBuffer,
  createEmptyOfflineTextBuffer,
  createOfflineTextBufferFromText,
  finalizeLiveTextBuffer,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  getOfflineTextBufferTextSlice,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  createEmptyLiveSegmentBuffer,
  createEmptyOfflineSegmentBuffer,
  getLiveSegmentBufferSegmentCount,
  getLiveSegmentBufferSegments,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';
import {
  createOfflineImageBufferFromFiles,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import { createStt, createStreamingStt } from 'react-native-sherpa-onnx/stt';
import { createTts } from 'react-native-sherpa-onnx/tts';
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createKws } from 'react-native-sherpa-onnx/kws';
import { createOcr } from 'react-native-sherpa-onnx/ocr';
import { createEnhancement } from 'react-native-sherpa-onnx/enhancement';
import { createSeparation } from 'react-native-sherpa-onnx/separation';
import { createAudioTagging } from 'react-native-sherpa-onnx/audio-tagging';
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import { createLanguageId } from 'react-native-sherpa-onnx/language-identification';
import {
  createPunctuation,
  createStreamingPunctuation,
} from 'react-native-sherpa-onnx/punctuation';
import {
  createDiarization,
  createStreamingDiarization,
} from 'react-native-sherpa-onnx/diarization';
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import { getBundledModelFileSource } from './modelConfig';

const DIR = 'provider-checks';
const TAG = '[PROVIDER-CHECKS]';

function baseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${DIR}`;
}

export async function providerChecksRequested(): Promise<boolean> {
  try {
    return await exists(`${baseDir()}/request.json`);
  } catch {
    return false;
  }
}

type Request = {
  providers?: string[];
  only?: string[];
  skip?: string[];
  runs?: number;
  logPass?: boolean;
  phase?: 'cold' | 'warm';
};

/** What one inference produced, compared field by field against the reference provider. */
type Output = {
  /** Compared as text (exact and normalised). */
  text?: string;
  /** Compared as numbers: max abs difference, relative L2, cosine. */
  vectors?: Float32Array[];
  /** Compared structurally: strings equal, numbers within tolerance. */
  data?: unknown;
  /** Not compared; shown in the result. */
  info?: string;
  /** Lazy sessions: the provider the run reports. */
  executionProvider?: string;
};

type Session = {
  run: () => Promise<Output>;
  destroy: () => Promise<void>;
  /** The provider the engine reports after its init fallback. */
  executionProvider?: string;
};

const epOf = (engine: unknown): string | undefined =>
  (engine as { executionProvider?: string } | undefined)?.executionProvider;

type Ctx = { dir: string; speechPath: string; transcript: string };

type Case = {
  id: string;
  feature: string;
  /** `sherpa`: engine built on sherpa-onnx; `sdk`: the SDK's own ORT session. */
  layer: 'sherpa' | 'sdk';
  /** Model id and file choice, for the table. */
  model: string;
  /** Bundled model id, or `fs:<id>` for `provider-models/<id>`. */
  source: string;
  /** Output is not deterministic; parity is informative only. */
  stochastic?: boolean;
  /** First inference includes the session build (lazy sessions). */
  lazySession?: boolean;
  open: (provider: string, model: FileSource, ctx: Ctx) => Promise<Session>;
};

const fsSource = (path: string): FileSource => ({ kind: 'fs', path });

const now = (): number => {
  const p = (globalThis as { performance?: { now?: () => number } })
    .performance;
  return typeof p?.now === 'function' ? p.now() : Date.now();
};

const errText = (e: unknown) => {
  const err = e as { code?: string; message?: string };
  return `${err?.code ?? ''} ${err?.message ?? String(e)}`.trim();
};

/**
 * A run that failed on the provider the engine was created with: init does not
 * fall back for it, the run rejects with `<MODULE>_PROVIDER_FAILED`.
 */
const providerFailure = (e: unknown) => {
  const err = e as { code?: string; userInfo?: { provider?: string } };
  const code = typeof err?.code === 'string' ? err.code : undefined;
  return {
    code,
    providerFailed: code?.endsWith('_PROVIDER_FAILED') === true,
    failedProvider: err?.userInfo?.provider,
  };
};

async function speech16k(ctx: Ctx) {
  return createOfflineAudioBufferFromFile(fsSource(ctx.speechPath), {
    targetSampleRateHz: 16000,
  });
}

async function samplesOf(
  buffer: Parameters<typeof getPipelineAudioBufferInfo>[0]
) {
  const info = await getPipelineAudioBufferInfo(buffer);
  const frames = (info as { numSamples?: number }).numSamples ?? 0;
  return getOfflineAudioBufferSamplesSlice(
    buffer as Parameters<typeof getOfflineAudioBufferSamplesSlice>[0],
    0,
    frames
  );
}

/** Feeds the speech into a live buffer, finalises it and waits for the pipeline. */
async function feedLive(
  ctx: Ctx,
  sampleRate: number,
  start: (
    live: Awaited<ReturnType<typeof createEmptyLiveAudioBuffer>>
  ) => Promise<{ completed: Promise<unknown> }>
) {
  const audio = await speech16k(ctx);
  const live = await createEmptyLiveAudioBuffer({
    sampleRate,
    ringMs: 120_000,
  });
  try {
    const handle = await start(live);
    await appendOfflineToLiveAudioBuffer(live, audio);
    await finalizeLiveAudioBuffer(live);
    await handle.completed;
  } finally {
    await releasePipelineAudioBuffer(live);
    await releasePipelineAudioBuffer(audio);
  }
}

const CASES: Case[] = [
  // OCR first: its shared ORT environment (level WARNING) then serves every
  // later session, so multi-partition summaries of all sessions are logged.
  {
    id: 'ocr_ppocr',
    feature: 'OCR (PP-OCR)',
    layer: 'sdk',
    model: 'ppocrv6-tiny det+rec(+cls)',
    source: 'ppocrv6-tiny',
    open: async (provider, model, ctx) => {
      const engine = await createOcr({
        modelSource: model,
        modelType: 'ppocr',
        provider,
      });
      return {
        run: async () => {
          const image = await createOfflineImageBufferFromFiles([
            fsSource(`${ctx.dir}/in/page.png`),
          ]);
          const textOut = await createEmptyOfflineTextBuffer();
          try {
            const result = await engine.recognize(image, textOut);
            const text = await getOfflineTextBufferTextSlice(textOut, 0, 2000);
            return { text: text.trim(), info: `spans=${result.spanCount}` };
          } finally {
            await releasePipelineImageBuffer(image);
            await releasePipelineTextBuffer(textOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'stt_offline_whisper_tiny_int8',
    feature: 'STT offline',
    layer: 'sherpa',
    model: 'sherpa-onnx-whisper-tiny int8',
    source: 'sherpa-onnx-whisper-tiny',
    open: (provider, model, ctx) => openWhisper(provider, model, ctx, 'int8'),
  },
  {
    id: 'stt_offline_whisper_tiny_fp32',
    feature: 'STT offline',
    layer: 'sherpa',
    model: 'sherpa-onnx-whisper-tiny fp32',
    source: 'sherpa-onnx-whisper-tiny',
    open: (provider, model, ctx) => openWhisper(provider, model, ctx, 'fp32'),
  },
  {
    id: 'stt_streaming_zipformer_int8',
    feature: 'STT streaming',
    layer: 'sherpa',
    model: 'streaming-zipformer-en-20M int8 encoder, fp32 decoder, int8 joiner',
    source: 'fs:sherpa-onnx-streaming-zipformer-en-20M-2023-02-17-mobile',
    open: (provider, model, ctx) =>
      openStreamingStt(provider, model, ctx, 'int8'),
  },
  {
    id: 'stt_streaming_zipformer_fp32',
    feature: 'STT streaming',
    layer: 'sherpa',
    model: 'streaming-zipformer-en-20M fp32 encoder, fp32 decoder, int8 joiner',
    source: 'fs:sherpa-onnx-streaming-zipformer-en-20M-2023-02-17-mobile',
    open: (provider, model, ctx) =>
      openStreamingStt(provider, model, ctx, 'fp32'),
  },
  {
    id: 'tts_piper_vits',
    feature: 'TTS',
    layer: 'sherpa',
    model: 'vits-piper-en_US-lessac-low (noise 0)',
    source: 'vits-piper-en_US-lessac-low',
    open: async (provider, model) => {
      const engine = await createTts({
        modelSource: model,
        modelType: 'vits',
        modelOptions: { vits: { noiseScale: 0, noiseScaleW: 0 } },
        provider,
      });
      const sampleRate = await engine.getSampleRate();
      return {
        run: async () => {
          const textIn = await createOfflineTextBufferFromText(
            'Hello world. This is a test.'
          );
          const audioOut = await createEmptyOfflineAudioBuffer(sampleRate);
          try {
            // The bundled piper voice has no lexicon: it reads IPA phonemes.
            const ipa = 'həlˈoʊ wˈɜːld. ðɪs ɪz ɐ tˈɛst.';
            await engine.synthesize(textIn, audioOut, {
              phonemeCodepoints: [[...ipa].map((c) => c.codePointAt(0) ?? 0)],
            });
            const samples = await samplesOf(audioOut);
            return {
              vectors: [samples],
              info: `samples=${samples.length}`,
            };
          } finally {
            await releasePipelineTextBuffer(textIn);
            await releasePipelineAudioBuffer(audioOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'tts_supertonic_int8',
    feature: 'TTS',
    layer: 'sherpa',
    model: 'sherpa-onnx-supertonic-3-tts-int8-2026-05-11',
    source: 'fs:sherpa-onnx-supertonic-3-tts-int8-2026-05-11',
    stochastic: true,
    open: async (provider, model) => {
      const engine = await createTts({ modelSource: model, provider });
      const sampleRate = await engine.getSampleRate();
      return {
        run: async () => {
          const textIn = await createOfflineTextBufferFromText(
            'Hello world. This is a test.'
          );
          const audioOut = await createEmptyOfflineAudioBuffer(sampleRate);
          try {
            await engine.synthesize(textIn, audioOut);
            const samples = await samplesOf(audioOut);
            return {
              vectors: [samples],
              info: `samples=${samples.length}`,
            };
          } finally {
            await releasePipelineTextBuffer(textIn);
            await releasePipelineAudioBuffer(audioOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'vad_silero',
    feature: 'VAD',
    layer: 'sherpa',
    model: 'silero_vad_v5',
    source: 'silero_vad_v5',
    open: async (provider, model, ctx) => {
      const engine = await createStreamingVad({ modelSource: model, provider });
      return {
        run: async () => {
          const audio = await speech16k(ctx);
          const segmentOut = await createEmptyOfflineSegmentBuffer();
          try {
            await engine.process({ audioIn: audio, segmentOut });
            const segments = await getOfflineSegmentBufferSegments(
              segmentOut,
              0,
              64
            );
            return { data: segments, info: `segments=${segments.length}` };
          } finally {
            await releasePipelineAudioBuffer(audio);
            await releasePipelineSegmentBuffer(segmentOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'kws_zipformer',
    feature: 'KWS',
    layer: 'sherpa',
    model: 'kws-zipformer-zh-en-3M (default keywords)',
    source: 'sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20',
    open: async (provider, model, ctx) => {
      const engine = await createKws({ modelSource: model, provider });
      return {
        run: async () => {
          const textOut = await createEmptyLiveTextBuffer();
          try {
            await feedLive(ctx, 16000, (live) => engine.spot(live, textOut));
            const count = await getLiveTextBufferSegmentCount(textOut);
            const segs =
              count > 0
                ? await getLiveTextBufferSegments(textOut, 0, count)
                : [];
            return {
              text: segs.map((s) => s.text).join(' | '),
              info: `keywords=${count}`,
            };
          } finally {
            await releasePipelineTextBuffer(textOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'speaker_embedding_titanet',
    feature: 'Speaker embedding',
    layer: 'sherpa',
    model: 'nemo_en_titanet_small',
    source: 'nemo_en_titanet_small',
    open: async (provider, model, ctx) => {
      const engine = await createSpeakerIdentification({
        modelSource: model,
        provider,
      });
      let n = 0;
      return {
        run: async () => {
          const audio = await speech16k(ctx);
          try {
            // The exported enrollment is the L2-normalised embedding.
            const name = `s${n++}`;
            await engine.enroll(name, audio);
            const bundle = await engine.exportEnrollments();
            const row = bundle.speakers.find((x) => x.name === name)
              ?.embeddings[0];
            const emb = Float32Array.from(row ?? []);
            return { vectors: [emb], info: `dim=${emb.length}` };
          } finally {
            await releasePipelineAudioBuffer(audio);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'audio_tagging_ced_mini',
    feature: 'Audio tagging',
    layer: 'sherpa',
    model: 'ced-mini-audio-tagging int8',
    source: 'sherpa-onnx-ced-mini-audio-tagging-2024-04-19',
    open: async (provider, model, ctx) => {
      const engine = await createAudioTagging({
        modelSource: model,
        provider,
        topK: 5,
      });
      return {
        run: async () => {
          const audio = await speech16k(ctx);
          try {
            const result = (await engine.tag(audio)) as {
              events: { name?: string; prob?: number }[];
            };
            const events = result.events.map((e) => ({
              name: (e as { name?: string }).name,
              prob: (e as { prob?: number }).prob,
            }));
            return {
              text: events.map((e) => e.name).join(','),
              vectors: [Float32Array.from(events.map((e) => e.prob ?? 0))],
            };
          } finally {
            await releasePipelineAudioBuffer(audio);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'punct_offline_ct_transformer_int8',
    feature: 'Punctuation offline',
    layer: 'sherpa',
    model: 'punct-ct-transformer-zh-en int8',
    source:
      'fs:sherpa-onnx-punct-ct-transformer-zh-en-vocab272727-2024-04-12-int8',
    open: async (provider, model, ctx) => {
      const engine = await createPunctuation({ modelSource: model, provider });
      return {
        run: async () => {
          const textIn = await createOfflineTextBufferFromText(
            ctx.transcript.toLowerCase(),
            { lang: 'en' }
          );
          const textOut = await createEmptyOfflineTextBuffer();
          try {
            await engine.punctuate(textIn, textOut);
            const text = await getOfflineTextBufferTextSlice(textOut, 0, 4000);
            return { text };
          } finally {
            await releasePipelineTextBuffer(textIn);
            await releasePipelineTextBuffer(textOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'punct_online_cnn_bilstm',
    feature: 'Punctuation online',
    layer: 'sherpa',
    model: 'online-punct-en-2024-08-06 (auto file choice)',
    source: 'fs:sherpa-onnx-online-punct-en-2024-08-06',
    open: async (provider, model, ctx) => {
      const engine = await createStreamingPunctuation({
        modelSource: model,
        provider,
      });
      return {
        run: async () => {
          const textIn = await createEmptyLiveTextBuffer({ maxSegments: 64 });
          const textOut = await createEmptyLiveTextBuffer({ maxSegments: 64 });
          try {
            const pipeline = await engine.punctuate(textIn, textOut, {
              segmentation: { mode: 'off' },
            });
            await appendLiveTextSegment(textIn, ctx.transcript.toLowerCase());
            await finalizeLiveTextBuffer(textIn);
            await pipeline.flush();
            await pipeline.stop();
            await pipeline.completed;
            const count = await getLiveTextBufferSegmentCount(textOut);
            const segs =
              count > 0
                ? await getLiveTextBufferSegments(textOut, 0, count)
                : [];
            return { text: segs.map((s) => s.text).join(' ') };
          } finally {
            await releasePipelineTextBuffer(textIn);
            await releasePipelineTextBuffer(textOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'enhancement_gtcrn',
    feature: 'Enhancement',
    layer: 'sherpa',
    model: 'gtcrn_simple',
    source: 'gtcrn_simple',
    open: (provider, model, ctx) => openEnhancement(provider, model, ctx),
  },
  {
    id: 'enhancement_dpdfnet8',
    feature: 'Enhancement',
    layer: 'sherpa',
    model: 'dpdfnet8',
    source: 'fs:dpdfnet8',
    open: (provider, model, ctx) => openEnhancement(provider, model, ctx),
  },
  {
    id: 'separation_spleeter_fp16',
    feature: 'Separation',
    layer: 'sherpa',
    model: 'spleeter-2stems fp16',
    source: 'sherpa-onnx-spleeter-2stems-fp16',
    open: (provider, model, ctx) => openSeparation(provider, model, ctx),
  },
  {
    id: 'separation_uvr_mdx',
    feature: 'Separation',
    layer: 'sherpa',
    model: 'UVR-MDX-NET-Inst_HQ_5',
    source: 'fs:UVR-MDX-NET-Inst_HQ_5',
    open: (provider, model, ctx) => openSeparation(provider, model, ctx),
  },
  {
    id: 'slid_whisper_tiny',
    feature: 'Spoken language ID',
    layer: 'sherpa',
    model: 'sherpa-onnx-whisper-tiny (auto quantization)',
    source: 'sherpa-onnx-whisper-tiny',
    open: async (provider, model, ctx) => {
      const engine = await createLanguageId({ modelSource: model, provider });
      return {
        run: async () => {
          const audio = await speech16k(ctx);
          try {
            const result = await engine.identify(audio);
            return { text: result.lang };
          } finally {
            await releasePipelineAudioBuffer(audio);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'diarization_offline_pyannote',
    feature: 'Diarization offline',
    layer: 'sdk',
    model: 'pyannote-segmentation-3-0 (SDK session) + titanet (sherpa)',
    source: 'sherpa-onnx-pyannote-segmentation-3-0',
    open: async (provider, model, ctx) => {
      const engine = await createDiarization({
        segmentation: { modelSource: model },
        embedding: {
          modelSource: getBundledModelFileSource('nemo_en_titanet_small'),
        },
        provider,
      });
      return {
        run: async () => {
          const audio = await speech16k(ctx);
          const segmentOut = await createEmptyOfflineSegmentBuffer();
          try {
            await engine.diarize(audio, segmentOut);
            const segments = await getOfflineSegmentBufferSegments(
              segmentOut,
              0,
              64
            );
            return { data: segments, info: `segments=${segments.length}` };
          } finally {
            await releasePipelineAudioBuffer(audio);
            await releasePipelineSegmentBuffer(segmentOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
  {
    id: 'alignment_wav2vec2_int8',
    feature: 'Alignment',
    layer: 'sdk',
    model: 'wav2vec2-base-960h-int8',
    source: 'fs:wav2vec2-base-960h-int8',
    lazySession: true,
    open: async (provider, model, ctx) => {
      const engine = createAlignment();
      return {
        run: async () => {
          const audio = await speech16k(ctx);
          const textBuf = await createOfflineTextBufferFromText(ctx.transcript);
          const segmentOut = await createEmptyOfflineSegmentBuffer({
            sourceAudioBufferId: audio,
          });
          try {
            const aligned = await engine.alignTextToAudio(
              textBuf,
              audio,
              segmentOut,
              {
                mode: 'accurate',
                granularity: 'word',
                modelSource: model,
                provider,
              }
            );
            const segments = await getOfflineSegmentBufferSegments(
              segmentOut,
              0,
              256
            );
            return {
              data: segments,
              info: `segments=${segments.length}`,
              executionProvider: epOf(aligned),
            };
          } finally {
            await releasePipelineAudioBuffer(audio);
            await releasePipelineTextBuffer(textBuf);
            await releasePipelineSegmentBuffer(segmentOut);
          }
        },
        destroy: async () => undefined,
      };
    },
  },
  // Last: the largest model (about 470 MB); a Core ML conversion of it may
  // take long or run out of memory.
  {
    id: 'diarization_streaming_sortformer',
    feature: 'Diarization streaming',
    layer: 'sdk',
    model: 'diar_streaming_sortformer_4spk-v2.1',
    source: 'fs:diar_streaming_sortformer_4spk-v2.1',
    open: async (provider, model, ctx) => {
      const engine = await createStreamingDiarization({
        modelSource: model,
        modelType: 'sortformer',
        provider,
      });
      return {
        run: async () => {
          const segmentOut = await createEmptyLiveSegmentBuffer();
          try {
            await feedLive(ctx, engine.sampleRate, (live) =>
              engine.startPipeline(live, segmentOut, { chunkSize: 4096 })
            );
            const count = await getLiveSegmentBufferSegmentCount(segmentOut);
            const segments =
              count > 0
                ? await getLiveSegmentBufferSegments(segmentOut, 0, count)
                : [];
            return { data: segments, info: `segments=${count}` };
          } finally {
            await releasePipelineSegmentBuffer(segmentOut);
          }
        },
        destroy: () => engine.destroy(),
        executionProvider: epOf(engine),
      };
    },
  },
];

async function openWhisper(
  provider: string,
  model: FileSource,
  ctx: Ctx,
  quantization: 'int8' | 'fp32'
): Promise<Session> {
  const engine = await createStt({
    modelSource: model,
    quantization,
    provider,
  });
  return {
    run: async () => {
      const audio = await speech16k(ctx);
      const textOut = await createEmptyOfflineTextBuffer();
      try {
        await engine.transcribe(audio, textOut);
        const text = await getOfflineTextBufferTextSlice(textOut, 0, 4000);
        return { text: text.trim() };
      } finally {
        await releasePipelineAudioBuffer(audio);
        await releasePipelineTextBuffer(textOut);
      }
    },
    destroy: () => engine.destroy(),
    executionProvider: epOf(engine),
  };
}

async function openStreamingStt(
  provider: string,
  model: FileSource,
  ctx: Ctx,
  quantization: 'int8' | 'fp32'
): Promise<Session> {
  // Custom init: this pack has an fp32 and an int8 encoder but only an fp32
  // decoder and an int8 joiner, so the auto layout detection rejects it.
  const dir = (model as { path: string }).path;
  const file = (name: string) => fsSource(`${dir}/${name}`);
  const engine = await createStreamingStt({
    initMode: 'custom',
    modelType: 'transducer',
    customConfig: {
      encoder: file(
        quantization === 'int8'
          ? 'encoder-epoch-99-avg-1.int8.onnx'
          : 'encoder-epoch-99-avg-1.onnx'
      ),
      decoder: file('decoder-epoch-99-avg-1.onnx'),
      joiner: file('joiner-epoch-99-avg-1.int8.onnx'),
      tokens: file('tokens.txt'),
    },
    provider,
  });
  return {
    run: async () => {
      const textOut = await createEmptyLiveTextBuffer({
        windowMaxChars: 65536,
        maxSegments: 256,
      });
      try {
        await feedLive(ctx, 16000, (live) =>
          engine.transcribe(live, textOut, { chunkSize: 3200 })
        );
        const count = await getLiveTextBufferSegmentCount(textOut);
        const segs =
          count > 0 ? await getLiveTextBufferSegments(textOut, 0, count) : [];
        return {
          text: segs
            .map((s) => s.text)
            .join(' ')
            .trim(),
        };
      } finally {
        await releasePipelineTextBuffer(textOut);
      }
    },
    destroy: () => engine.destroy(),
    executionProvider: epOf(engine),
  };
}

async function openEnhancement(
  provider: string,
  model: FileSource,
  ctx: Ctx
): Promise<Session> {
  const engine = await createEnhancement({ modelSource: model, provider });
  const sampleRate = await engine.getSampleRate();
  return {
    run: async () => {
      const audio = await speech16k(ctx);
      const audioOut = await createEmptyOfflineAudioBuffer(sampleRate);
      try {
        await engine.enhance(audio, audioOut);
        const samples = await samplesOf(audioOut);
        return {
          vectors: [samples],
          info: `modelType=${engine.modelType} samples=${samples.length}`,
        };
      } finally {
        await releasePipelineAudioBuffer(audio);
        await releasePipelineAudioBuffer(audioOut);
      }
    },
    destroy: () => engine.destroy(),
    executionProvider: epOf(engine),
  };
}

async function openSeparation(
  provider: string,
  model: FileSource,
  ctx: Ctx
): Promise<Session> {
  const engine = await createSeparation({ modelSource: model, provider });
  const sampleRate = await engine.getSampleRate();
  const numStems = await engine.getNumStems();
  return {
    run: async () => {
      const mix = await createOfflineAudioBufferFromFile(
        fsSource(ctx.speechPath),
        { targetSampleRateHz: sampleRate }
      );
      const stems = await Promise.all(
        Array.from({ length: numStems }, () =>
          createEmptyOfflineAudioBuffer(sampleRate)
        )
      );
      try {
        await engine.separate(mix, stems);
        const vectors: Float32Array[] = [];
        for (const s of stems) vectors.push(await samplesOf(s));
        return { vectors, info: `stems=${numStems} sampleRate=${sampleRate}` };
      } finally {
        await releasePipelineAudioBuffer(mix);
        for (const s of stems) await releasePipelineAudioBuffer(s);
      }
    },
    destroy: () => engine.destroy(),
    executionProvider: epOf(engine),
  };
}

// ---------- parity ----------

function normText(s: string): string {
  return s
    .toLowerCase()
    .replace(/[^\p{L}\p{N}]+/gu, ' ')
    .trim();
}

function editRatio(a: string, b: string): number {
  if (a === b) return 0;
  const n = a.length;
  const m = b.length;
  if (n === 0 || m === 0) return 1;
  let prev = Array.from({ length: m + 1 }, (_, j) => j);
  for (let i = 1; i <= n; i++) {
    const cur = [i];
    for (let j = 1; j <= m; j++) {
      cur[j] = Math.min(
        prev[j]! + 1,
        cur[j - 1]! + 1,
        prev[j - 1]! + (a[i - 1] === b[j - 1] ? 0 : 1)
      );
    }
    prev = cur;
  }
  return prev[m]! / Math.max(n, m);
}

function vectorDiff(a: Float32Array, b: Float32Array) {
  const n = Math.min(a.length, b.length);
  let maxAbs = 0;
  let diff2 = 0;
  let ref2 = 0;
  let dot = 0;
  let b2 = 0;
  for (let i = 0; i < n; i++) {
    const x = a[i]!;
    const y = b[i]!;
    const d = Math.abs(x - y);
    if (d > maxAbs) maxAbs = d;
    diff2 += d * d;
    ref2 += x * x;
    b2 += y * y;
    dot += x * y;
  }
  return {
    lengthRef: a.length,
    length: b.length,
    maxAbs,
    relL2: ref2 > 0 ? Math.sqrt(diff2 / ref2) : Math.sqrt(diff2),
    cosine: ref2 > 0 && b2 > 0 ? dot / Math.sqrt(ref2 * b2) : 1,
  };
}

/** Walks two JSON-like values; strings must match, numbers within tolerance. */
function dataDiff(a: unknown, b: unknown) {
  let maxNum = 0;
  let maxRel = 0;
  const mismatches: string[] = [];
  const walk = (x: unknown, y: unknown, path: string) => {
    if (typeof x === 'number' && typeof y === 'number') {
      const d = Math.abs(x - y);
      if (d > maxNum) maxNum = d;
      const rel = d / Math.max(1e-9, Math.abs(x));
      if (rel > maxRel) maxRel = rel;
      return;
    }
    if (Array.isArray(x) && Array.isArray(y)) {
      if (x.length !== y.length) {
        mismatches.push(`${path}.length ${x.length}!=${y.length}`);
      }
      for (let i = 0; i < Math.min(x.length, y.length); i++) {
        walk(x[i], y[i], `${path}[${i}]`);
      }
      return;
    }
    if (x && y && typeof x === 'object' && typeof y === 'object') {
      for (const k of Object.keys(x as object)) {
        if (/id$|Id$/.test(k)) continue;
        walk(
          (x as Record<string, unknown>)[k],
          (y as Record<string, unknown>)[k],
          `${path}.${k}`
        );
      }
      return;
    }
    if (x !== y) mismatches.push(`${path} ${String(x)}!=${String(y)}`);
  };
  walk(a, b, '');
  return {
    maxNumDiff: maxNum,
    maxRelDiff: maxRel,
    mismatches: mismatches.slice(0, 8),
  };
}

function parity(ref: Output | undefined, out: Output | undefined) {
  if (!ref || !out) return undefined;
  const p: Record<string, unknown> = {};
  if (ref.text !== undefined && out.text !== undefined) {
    p.textEqual = ref.text === out.text;
    p.textNormEqual = normText(ref.text) === normText(out.text);
    p.textEditRatio = editRatio(normText(ref.text), normText(out.text));
  }
  if (ref.vectors && out.vectors) {
    p.vectors = ref.vectors.map((v, i) =>
      out.vectors![i] ? vectorDiff(v, out.vectors![i]!) : null
    );
  }
  if (ref.data !== undefined && out.data !== undefined) {
    p.data = dataDiff(ref.data, out.data);
  }
  return p;
}

// ---------- engagement probe ----------

const COREML_CACHE = `${CachesDirectoryPath}/sherpa-onnx/coreml`;
// Cache entries of the other cases, set aside while a case measures its cold init: the
// warm launch then finds every case's compiled models and failure markers, not only the
// last case's.
const COREML_STASH = `${CachesDirectoryPath}/sherpa-onnx/coreml-stash`;

/** Moves every entry of `from` into `to`; an entry `to` already has is dropped. */
async function moveEntries(from: string, to: string): Promise<void> {
  const entries = await readDir(from).catch(() => []);
  if (entries.length === 0) return;
  await mkdir(to).catch(() => undefined);
  for (const e of entries) {
    const target = `${to}/${e.name}`;
    if (await exists(target).catch(() => false)) {
      await unlink(e.path).catch(() => undefined);
    } else {
      await moveFile(e.path, target).catch(() =>
        unlink(e.path).catch(() => undefined)
      );
    }
  }
}

/** Empties the Core ML cache for a cold init; the entries go to the stash. */
async function clearCoreMlCache(): Promise<void> {
  if (Platform.OS !== 'ios') return;
  await moveEntries(COREML_CACHE, COREML_STASH);
}

/** Puts the stashed entries back next to the ones the case just created. */
async function restoreCoreMlCache(): Promise<void> {
  if (Platform.OS !== 'ios') return;
  await moveEntries(COREML_STASH, COREML_CACHE);
}

type CacheFingerprint = {
  dir: string;
  format: string;
  sessions: number;
  compiled: number;
  failed: number;
};

/** What the SDK's Core ML cache holds: per fingerprint the format and the partitions. */
async function coreMlCache(): Promise<CacheFingerprint[]> {
  if (Platform.OS !== 'ios') return [];
  const out: CacheFingerprint[] = [];
  const fps = await readDir(COREML_CACHE).catch(() => []);
  for (const fp of fps) {
    if (!fp.isDirectory()) continue;
    const entry: CacheFingerprint = {
      dir: fp.name,
      format: '?',
      sessions: 0,
      compiled: 0,
      failed: 0,
    };
    const items = await readDir(fp.path).catch(() => []);
    for (const it of items) {
      if (it.isFile() && it.name.endsWith('.config')) {
        const text = await readFile(it.path, 'utf8').catch(() => '');
        const m = /ModelFormat=(\w+)/.exec(text);
        if (m) entry.format = m[1]!;
        continue;
      }
      if (!it.isDirectory()) continue;
      const parts = await readDir(it.path).catch(() => []);
      let any = false;
      for (const part of parts) {
        if (!part.isDirectory()) continue;
        if (!/_(mlprogram|nn)$/.test(part.name)) continue;
        any = true;
        const compiled =
          (await exists(`${part.path}/compiled_model.mlmodelc`).catch(
            () => false
          )) ||
          (await exists(`${part.path}/model/compiled_model.mlmodelc`).catch(
            () => false
          ));
        if (compiled) entry.compiled += 1;
        else entry.failed += 1;
      }
      if (any) entry.sessions += 1;
    }
    out.push(entry);
  }
  return out;
}

async function ortTempEntries(): Promise<string[]> {
  if (Platform.OS !== 'ios') return [];
  try {
    const items = await readDir(TemporaryDirectoryPath);
    return items
      .map((i) => i.name)
      .filter((n) => n.startsWith('onnxruntime-') || n.endsWith('.mlmodelc'));
  } catch {
    return [];
  }
}

function newEntries(before: string[], after: string[]) {
  const seen = new Set(before);
  const added = after.filter((n) => !seen.has(n));
  return {
    // One converted model per partition (`.mlmodel`, or a directory for
    // MLProgram) plus its compiled `.mlmodelc`.
    coremlModels: added.filter(
      (n) => n.startsWith('onnxruntime-') && !n.endsWith('.mlmodelc')
    ).length,
    compiled: added.filter((n) => n.endsWith('.mlmodelc')).length,
    names: added.slice(0, 4),
  };
}

// ---------- runner ----------

function median(xs: number[]): number | undefined {
  if (xs.length === 0) return undefined;
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.floor(s.length / 2)];
}

function compactOutput(o: Output | undefined) {
  if (!o) return undefined;
  return {
    text: o.text?.slice(0, 400),
    vectors: o.vectors?.map((v) => v.length),
    data:
      o.data === undefined ? undefined : JSON.stringify(o.data).slice(0, 400),
    info: o.info,
  };
}

async function measure(
  c: Case,
  provider: string,
  model: FileSource,
  ctx: Ctx,
  runs: number,
  phase: 'cold' | 'warm'
) {
  const rec: Record<string, unknown> = { provider, phase };
  let out: Output | undefined;
  if (phase === 'cold' && provider !== 'cpu') await clearCoreMlCache();
  // First init of this launch (cold phase: first ever for Core ML).
  const before = await ortTempEntries();
  const tInit0 = now();
  rec.wallStartMs = Date.now();
  const s1 = await c.open(provider, model, ctx);
  rec.initColdMs = now() - tInit0;
  rec.executionProvider = s1.executionProvider;
  rec.engagement = newEntries(before, await ortTempEntries());
  if (phase === 'cold' && provider !== 'cpu' && !c.lazySession) {
    rec.coremlCache = await coreMlCache();
  }
  const times: number[] = [];
  try {
    for (let i = 0; i < runs; i++) {
      const t0 = now();
      out = await s1.run();
      times.push(now() - t0);
    }
    if (c.lazySession) {
      rec.engagement = newEntries(before, await ortTempEntries());
      if (phase === 'cold' && provider !== 'cpu') {
        rec.coremlCache = await coreMlCache();
      }
    }
  } finally {
    await s1.destroy();
  }
  if (out?.executionProvider) rec.executionProvider = out.executionProvider;
  rec.firstRunMs = times[0];
  rec.runMedianMs = median(times.slice(1));
  rec.runsMs = times;
  // A second init of the same model in this process (cache in place).
  const tInit1 = now();
  const s2 = await c.open(provider, model, ctx);
  rec.initWarmMs = now() - tInit1;
  try {
    const t0 = now();
    await s2.run();
    rec.warmFirstRunMs = now() - t0;
  } finally {
    await s2.destroy();
  }
  rec.wallEndMs = Date.now();
  if (phase === 'cold' && provider !== 'cpu') await restoreCoreMlCache();
  return { rec, out };
}

export async function runProviderChecks(): Promise<void> {
  const dir = baseDir();
  let req: Request = {};
  try {
    req = JSON.parse(await readFile(`${dir}/request.json`, 'utf8')) as Request;
  } catch (e) {
    console.log(`${TAG} request unreadable: ${errText(e)}`);
  }
  const providers =
    req.providers && req.providers.length > 0
      ? req.providers
      : Platform.OS === 'ios'
      ? ['cpu', 'coreml']
      : ['cpu', 'xnnpack', 'nnapi'];
  const runs = Math.max(1, req.runs ?? 3);
  const logPass = req.logPass ?? true;
  const phase = req.phase ?? 'cold';
  let transcript = '';
  try {
    transcript = (await readFile(`${dir}/in/transcript.txt`, 'utf8')).trim();
  } catch {
    transcript = '';
  }
  const ctx: Ctx = { dir, speechPath: `${dir}/in/speech.wav`, transcript };
  const logConfig = `${dir}/ort-info.config`;
  await writeFile(logConfig, 'LogSeverityLevel=1\n', 'utf8').catch(() => {});
  // A launch that died during a cold case left entries in the stash.
  await restoreCoreMlCache();

  const cases = CASES.filter(
    (c) =>
      (!req.only || req.only.includes(c.id)) && !(req.skip ?? []).includes(c.id)
  );
  const results: Record<string, unknown>[] = [];
  const write = async (done: boolean) => {
    try {
      await writeFile(
        `${dir}/result.json`,
        JSON.stringify(
          {
            platform: Platform.OS,
            osVersion: Platform.Version,
            phase,
            providers,
            runs,
            done,
            cases: results,
          },
          null,
          2
        ),
        'utf8'
      );
    } catch (e) {
      console.log(`${TAG} result write failed: ${errText(e)}`);
    }
  };

  for (const c of cases) {
    const entry: Record<string, unknown> = {
      id: c.id,
      feature: c.feature,
      layer: c.layer,
      model: c.model,
      stochastic: c.stochastic ?? false,
      lazySession: c.lazySession ?? false,
    };
    results.push(entry);
    let model: FileSource;
    if (c.source.startsWith('fs:')) {
      const path = `${baseDir()}/../provider-models/${c.source.slice(3)}`;
      if (!(await exists(path).catch(() => false))) {
        entry.measured = false;
        entry.reason = `model not on the device (${c.source.slice(3)})`;
        console.log(`${TAG} ${c.id} not measured: ${entry.reason}`);
        await write(false);
        continue;
      }
      model = fsSource(path);
    } else {
      model = getBundledModelFileSource(c.source);
    }
    if (c.id.startsWith('punct') || c.id.startsWith('alignment')) {
      if (!transcript) {
        entry.measured = false;
        entry.reason = 'no in/transcript.txt';
        await write(false);
        continue;
      }
    }
    entry.measured = true;
    const perProvider: Record<string, unknown>[] = [];
    entry.providers = perProvider;
    let ref: Output | undefined;
    for (const provider of providers) {
      console.log(`${TAG} ${c.id} ${provider} start`);
      await write(false);
      try {
        const { rec, out } = await measure(
          c,
          provider,
          model,
          ctx,
          runs,
          phase
        );
        rec.ok = true;
        rec.output = compactOutput(out);
        if (provider === providers[0]) ref = out;
        else rec.parity = parity(ref, out);
        perProvider.push(rec);
        console.log(
          `${TAG} ${c.id} ${provider} ok cold=${Math.round(
            rec.initColdMs as number
          )} ms run=${Math.round(
            (rec.runMedianMs ?? rec.firstRunMs) as number
          )} ms`
        );
      } catch (e) {
        perProvider.push({
          provider,
          ok: false,
          error: errText(e),
          ...providerFailure(e),
        });
        console.log(`${TAG} ${c.id} ${provider} failed ${errText(e)}`);
      }
      if (logPass && phase === 'cold' && provider !== 'cpu') {
        const logged = `${provider}:${logConfig}`;
        const rec: Record<string, unknown> = {
          provider: logged,
          logPass: true,
        };
        try {
          rec.wallStartMs = Date.now();
          const s = await c.open(logged, model, ctx);
          try {
            await s.run();
          } finally {
            await s.destroy();
          }
          rec.wallEndMs = Date.now();
          rec.ok = true;
        } catch (e) {
          rec.ok = false;
          rec.error = errText(e);
          Object.assign(rec, providerFailure(e));
          rec.wallEndMs = Date.now();
        }
        perProvider.push(rec);
      }
      await write(false);
    }
    ref = undefined;
  }
  await write(true);
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    () => undefined
  );
  console.log(`${TAG} finished ${results.length} cases`);
}
