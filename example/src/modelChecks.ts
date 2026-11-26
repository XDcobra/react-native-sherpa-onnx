/**
 * Model checks: one real model init and one call per engine family, with the
 * models bundled in the example app. A request file `model-checks/request.json`
 * in the app files dir starts the run when the app opens; every family logs
 * `[MODEL-CHECKS] <family> ok …` or `[MODEL-CHECKS] <family> failed …`, then
 * `[MODEL-CHECKS] finished` and `model-checks/result.json`.
 *
 * Request: `{ "families"?: string[] }` (default: all). Inputs in
 * `model-checks/in/`: `speech.wav` (English speech), `page.png` (a line of
 * English text).
 *
 * iOS: `<app container>/Documents/model-checks/`. Android:
 * `/sdcard/Android/data/<package>/files/model-checks/`.
 */
import { Platform } from 'react-native';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  exists,
  readFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  appendOfflineToLiveAudioBuffer,
  createEmptyLiveAudioBuffer,
  createEmptyOfflineAudioBuffer,
  createOfflineAudioBufferFromFile,
  createOfflineAudioBufferFromOffline,
  createOfflineAudioBufferFromRanges,
  finalizeLiveAudioBuffer,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  createEmptyOfflineTextBuffer,
  createOfflineTextBufferFromText,
  getOfflineTextBufferSpatialSpansSlice,
  getOfflineTextBufferTextSlice,
  getOfflineTextBufferTimestampsSlice,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  createEmptyLiveSegmentBuffer,
  createEmptyOfflineSegmentBuffer,
  getLiveSegmentBufferSegments,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';
import { computeAudioVisualizationProfile } from 'react-native-sherpa-onnx/visualization';
import {
  createOfflineImageBufferFromFiles,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import { createStt } from 'react-native-sherpa-onnx/stt';
import { createTts } from 'react-native-sherpa-onnx/tts';
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createKws } from 'react-native-sherpa-onnx/kws';
import { createOcr } from 'react-native-sherpa-onnx/ocr';
import { createEnhancement } from 'react-native-sherpa-onnx/enhancement';
import { createAudioTagging } from 'react-native-sherpa-onnx/audio-tagging';
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import { createDiarization } from 'react-native-sherpa-onnx/diarization';
import { getBundledModelFileSource } from './modelConfig';

export const MODEL_CHECKS_DIR_NAME = 'model-checks';

export function modelChecksBaseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${MODEL_CHECKS_DIR_NAME}`;
}

export async function modelChecksRequestExists(): Promise<boolean> {
  try {
    return await exists(`${modelChecksBaseDir()}/request.json`);
  } catch {
    return false;
  }
}

type CheckResult = { family: string; ok: boolean; detail: string; ms: number };

const TAG = '[MODEL-CHECKS]';

const fsSource = (path: string): FileSource => ({ kind: 'fs', path });

const errText = (e: unknown) => {
  const err = e as { code?: string; message?: string };
  return `${err?.code ?? ''} ${err?.message ?? String(e)}`.trim();
};

/** Decodes the speech input at 16 kHz mono (every bundled model takes it). */
async function speech16k(dir: string) {
  return createOfflineAudioBufferFromFile(fsSource(`${dir}/in/speech.wav`), {
    targetSampleRateHz: 16000,
  });
}

const checks: Record<string, (dir: string) => Promise<string>> = {
  stt: async (dir) => {
    const engine = await createStt({
      modelSource: getBundledModelFileSource('sherpa-onnx-whisper-tiny'),
    });
    const audio = await speech16k(dir);
    const textOut = await createEmptyOfflineTextBuffer();
    try {
      const result = await engine.transcribe(audio, textOut);
      const text = await getOfflineTextBufferTextSlice(textOut, 0, 400);
      const timesUs = await getOfflineTextBufferTimestampsSlice(textOut, 0, 4);
      return `status=${
        result.status
      } text="${text.trim()}" timestampsUs=${JSON.stringify(timesUs)}`;
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audio);
      await releasePipelineTextBuffer(textOut);
    }
  },
  tts: async () => {
    const engine = await createTts({
      modelSource: getBundledModelFileSource('vits-piper-en_US-lessac-low'),
    });
    const sampleRate = await engine.getSampleRate();
    const textIn = await createOfflineTextBufferFromText('Hello world.');
    const audioOut = await createEmptyOfflineAudioBuffer(sampleRate);
    try {
      // The bundled piper voice has no lexicon: it reads IPA phonemes.
      const ipa = 'həlˈoʊ wˈɜːld.';
      await engine.synthesize(textIn, audioOut, {
        phonemeCodepoints: [[...ipa].map((c) => c.codePointAt(0) ?? 0)],
      });
      const info = await getPipelineAudioBufferInfo(audioOut);
      return `sampleRate=${sampleRate} info=${JSON.stringify(info)}`;
    } finally {
      await engine.destroy();
      await releasePipelineTextBuffer(textIn);
      await releasePipelineAudioBuffer(audioOut);
    }
  },
  vad: async (dir) => {
    const engine = await createStreamingVad({
      modelSource: getBundledModelFileSource('silero_vad_v5'),
    });
    const audio = await speech16k(dir);
    const segmentOut = await createEmptyOfflineSegmentBuffer();
    try {
      const result = await engine.process({ audioIn: audio, segmentOut });
      const segments = await getOfflineSegmentBufferSegments(segmentOut, 0, 4);
      return `result=${JSON.stringify(result)} first=${JSON.stringify(
        segments[0] ?? null
      )}`;
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audio);
      await releasePipelineSegmentBuffer(segmentOut);
    }
  },
  kws: async () => {
    const engine = await createKws({
      modelSource: getBundledModelFileSource(
        'sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20'
      ),
    });
    const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000 });
    const textOut = await createEmptyLiveTextBuffer();
    try {
      const handle = await engine.spot(audioIn, textOut);
      await handle.stop();
      return `pipeline ${handle.instanceId} started and stopped`;
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audioIn);
      await releasePipelineTextBuffer(textOut);
    }
  },
  ocr: async (dir) => {
    const engine = await createOcr({
      modelSource: getBundledModelFileSource('ppocrv6-tiny'),
      modelType: 'ppocr',
    });
    const image = await createOfflineImageBufferFromFiles([
      fsSource(`${dir}/in/page.png`),
    ]);
    const textOut = await createEmptyOfflineTextBuffer();
    try {
      const result = await engine.recognize(image, textOut);
      const text = await getOfflineTextBufferTextSlice(textOut, 0, 400);
      const spans = await getOfflineTextBufferSpatialSpansSlice(textOut, 0, 1);
      return `ptsUs=${spans[0]?.ptsUs} modelType=${result.modelType} spans=${
        result.spanCount
      } text="${text.trim()}"`;
    } finally {
      await engine.destroy();
      await releasePipelineImageBuffer(image);
      await releasePipelineTextBuffer(textOut);
    }
  },
  enhancement: async (dir) => {
    const engine = await createEnhancement({
      modelSource: getBundledModelFileSource('gtcrn_simple'),
    });
    const audio = await speech16k(dir);
    const audioOut = await createEmptyOfflineAudioBuffer(
      await engine.getSampleRate()
    );
    try {
      const result = await engine.enhance(audio, audioOut);
      const info = await getPipelineAudioBufferInfo(audioOut);
      return `modelType=${engine.modelType} result=${JSON.stringify(
        result
      )} info=${JSON.stringify(info)}`;
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audio);
      await releasePipelineAudioBuffer(audioOut);
    }
  },
  audioTagging: async (dir) => {
    const engine = await createAudioTagging({
      modelSource: getBundledModelFileSource(
        'sherpa-onnx-ced-mini-audio-tagging-2024-04-19'
      ),
    });
    const audio = await speech16k(dir);
    try {
      const result = await engine.tag(audio);
      return JSON.stringify(result).slice(0, 400);
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audio);
    }
  },
  speakerIdentification: async (dir) => {
    const engine = await createSpeakerIdentification({
      modelSource: getBundledModelFileSource('nemo_en_titanet_small'),
    });
    const audio = await speech16k(dir);
    try {
      await engine.enroll('speaker-a', audio);
      return `dim=${engine.dim} speakers=${await engine.numSpeakers()}`;
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audio);
    }
  },
  diarization: async (dir) => {
    const engine = await createDiarization({
      segmentation: {
        modelSource: getBundledModelFileSource(
          'sherpa-onnx-pyannote-segmentation-3-0'
        ),
      },
      embedding: {
        modelSource: getBundledModelFileSource('nemo_en_titanet_small'),
      },
    });
    const audio = await speech16k(dir);
    const segmentOut = await createEmptyOfflineSegmentBuffer();
    try {
      const result = await engine.diarize(audio, segmentOut);
      const segments = await getOfflineSegmentBufferSegments(segmentOut, 0, 2);
      return `result=${JSON.stringify(result).slice(
        0,
        300
      )} first=${JSON.stringify(segments[0] ?? null)}`;
    } finally {
      await engine.destroy();
      await releasePipelineAudioBuffer(audio);
      await releasePipelineSegmentBuffer(segmentOut);
    }
  },
  /** Microsecond ranges and durations through the audio buffer bridges. */
  units: async (dir) => {
    const audio = await speech16k(dir);
    const parts: string[] = [];
    const cut = await createOfflineAudioBufferFromOffline(audio, {
      fromUs: 1_000_063,
      toUs: 2_500_000,
    });
    const ranged = await createOfflineAudioBufferFromRanges(
      audio,
      [
        { fromUs: 0, toUs: 500_000 },
        { fromUs: 1_000_000, toUs: 1_250_031 },
      ],
      { gapUs: 100_000 }
    );
    try {
      const cutInfo = await getPipelineAudioBufferInfo(cut);
      parts.push(
        `fromOffline durationUs=${cutInfo.durationUs} numSamples=${cutInfo.numSamples}`
      );
      const rangedInfo = await getPipelineAudioBufferInfo(ranged);
      parts.push(
        `fromRanges durationUs=${
          rangedInfo.durationUs
        } mapping=${JSON.stringify(ranged.mapping)}`
      );
      const viz = await computeAudioVisualizationProfile(audio, {
        frameDurationUs: 250_000,
      });
      parts.push(
        `viz durationUs=${viz.durationUs} frameDurationUs=${viz.frameDurationUs}`
      );
      return parts.join(' | ');
    } finally {
      await releasePipelineAudioBuffer(cut);
      await releasePipelineAudioBuffer(ranged);
      await releasePipelineAudioBuffer(audio);
    }
  },
  /** A live audio buffer fed with the speech, live VAD into a live segment buffer. */
  live: async (dir) => {
    const engine = await createStreamingVad({
      modelSource: getBundledModelFileSource('silero_vad_v5'),
    });
    const audio = await speech16k(dir);
    const liveAudio = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 30_000,
    });
    const liveSegments = await createEmptyLiveSegmentBuffer({
      sourceAudioBufferId: liveAudio,
    });
    try {
      const handle = await engine.process({
        audioIn: liveAudio,
        segmentOut: liveSegments,
      });
      if (!('completed' in handle)) throw new Error('not a live handle');
      await appendOfflineToLiveAudioBuffer(liveAudio, audio);
      await finalizeLiveAudioBuffer(liveAudio);
      const summary = await handle.completed;
      const segments = await getLiveSegmentBufferSegments(liveSegments, 0, 2);
      const info = await getPipelineAudioBufferInfo(liveAudio);
      return `summary=${JSON.stringify(summary)} live durationUs=${
        info.durationUs
      } first=${JSON.stringify(segments[0] ?? null)}`;
    } finally {
      await engine.destroy();
      await releasePipelineSegmentBuffer(liveSegments);
      await releasePipelineAudioBuffer(liveAudio);
      await releasePipelineAudioBuffer(audio);
    }
  },
  /** Native rejections carry module-prefixed codes. */
  codes: async (dir) => {
    const seen: string[] = [];
    const expectCode = async (what: string, run: () => Promise<unknown>) => {
      try {
        await run();
        seen.push(`${what}: resolved`);
      } catch (e) {
        const code = (e as { code?: string }).code ?? '(none)';
        const ok =
          /^[A-Z]+(_[A-Z0-9]+)+$/.test(code) &&
          (!code.endsWith('_ERROR') || code.endsWith('_INTERNAL_ERROR'));
        seen.push(`${what}: ${code}${ok ? '' : ' OFF RULE'}`);
        if (!ok) throw new Error(seen.join(', '));
      }
    };
    await expectCode('stt bad path', () =>
      createStt({ modelSource: fsSource(`${dir}/in/no-such-model`) })
    );
    await expectCode('decode missing file', () =>
      createOfflineAudioBufferFromFile(fsSource(`${dir}/in/missing.wav`))
    );
    const engine = await createStt({
      modelSource: getBundledModelFileSource('sherpa-onnx-whisper-tiny'),
    });
    await engine.destroy();
    const audio = await speech16k(dir);
    const textOut = await createEmptyOfflineTextBuffer();
    try {
      await expectCode('destroyed stt', () =>
        engine.transcribe(audio, textOut)
      );
    } finally {
      await releasePipelineAudioBuffer(audio);
      await releasePipelineTextBuffer(textOut);
    }
    return seen.join(', ');
  },
};

export const MODEL_CHECK_FAMILIES = Object.keys(checks);

export async function runModelChecks(): Promise<CheckResult[]> {
  const dir = modelChecksBaseDir();
  let families = MODEL_CHECK_FAMILIES;
  try {
    const req = JSON.parse(await readFile(`${dir}/request.json`, 'utf8')) as {
      families?: string[];
    };
    if (Array.isArray(req.families) && req.families.length > 0) {
      families = req.families;
    }
  } catch (e) {
    console.log(`${TAG} request unreadable: ${errText(e)}`);
  }
  const results: CheckResult[] = [];
  for (const family of families) {
    const check = checks[family];
    const t0 = Date.now();
    if (!check) {
      results.push({ family, ok: false, detail: 'unknown family', ms: 0 });
      console.log(`${TAG} ${family} failed unknown family`);
      continue;
    }
    try {
      const detail = await check(dir);
      const ms = Date.now() - t0;
      results.push({ family, ok: true, detail, ms });
      console.log(`${TAG} ${family} ok ${ms} ms ${detail}`);
    } catch (e) {
      const ms = Date.now() - t0;
      results.push({ family, ok: false, detail: errText(e), ms });
      console.log(`${TAG} ${family} failed ${ms} ms ${errText(e)}`);
    }
  }
  try {
    await writeFile(
      `${dir}/result.json`,
      JSON.stringify({ platform: Platform.OS, results }, null, 2),
      'utf8'
    );
  } catch (e) {
    console.log(`${TAG} result write failed: ${errText(e)}`);
  }
  const passed = results.filter((r) => r.ok).length;
  console.log(`${TAG} finished ${passed}/${results.length}`);
  return results;
}
