import { Platform, TurboModuleRegistry } from 'react-native';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  exists,
  moveFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import {
  createEmptyLiveVideoBuffer,
  createLiveAudioBufferFromLiveVideo,
  createOfflineImageBufferFromVideo,
  finalizeLiveVideoBuffer,
  getVideoBufferInfo,
  ingestFileToLiveVideoBuffer,
  releaseVideoBuffer,
  subscribeLiveVideoBufferEvents,
  type VideoRetention,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { releaseOfflineImageBuffer } from 'react-native-sherpa-onnx/imagebuffer';
import {
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
// The text orchestrator has no public entry point of its own (punctuation
// needs a model); the check drives it straight from the library sources.
import {
  runOfflineTextPipeline,
  type OrchestrationProgress,
} from '../../src/pipeline/offlineOrchestrator';
import { fileSourceFromBundledPath } from './utils/fileSourceFromUri';
import { TEST_VIDEO_FILES } from './videoConfig';

/**
 * Automated checks of the live video retention cap, the live audio tap, the
 * text pipeline progress and the native codes for a missing instance. A
 * request file `release-checks/request.json` in the app's documents directory
 * (Android: `/sdcard/Android/data/<package>/files/`) runs them at start,
 * writes `release-checks/result.json`, renames the request and logs
 * `[RELEASE-CHECKS] finished`.
 */

const DIR = 'release-checks';

function baseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${DIR}`;
}

export async function releaseChecksRequested(): Promise<boolean> {
  try {
    return await exists(`${baseDir()}/request.json`);
  } catch {
    return false;
  }
}

type CaseResult = { name: string; ok: boolean; [key: string]: unknown };

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

function codeOf(e: unknown): string {
  const err = e as { code?: unknown; message?: unknown };
  if (typeof err?.code === 'string' && err.code.length > 0) return err.code;
  const msg = String(err?.message ?? e);
  const m = /^([A-Z][A-Z0-9_]+):/.exec(msg);
  return m?.[1] ?? msg;
}

async function liveRetention(
  clip: FileSource,
  retention: VideoRetention
): Promise<Record<string, unknown>> {
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 1, retention });
  let overflow = 0;
  let lastTotal: number | undefined;
  const unsub = subscribeLiveVideoBufferEvents(live, (e) => {
    if (e.type === 'spoolOverflow') {
      overflow += 1;
      lastTotal = e.totalFramesWritten;
    }
  });
  const out: Record<string, unknown> = {};
  try {
    await ingestFileToLiveVideoBuffer(clip, live, {
      pacing: 'asFast',
      includeAudio: true,
    });
    await sleep(500); // events are delivered on the JS queue after the ingest
    const info = await getVideoBufferInfo(live);
    out.seekableStartUs = info.seekableStartUs;
    out.seekableEndUs = info.seekableEndUs;
    out.frameCount = info.frameCount;
    out.spoolOverflowEvents = overflow;
    out.lastTotalFramesWritten = lastTotal;

    // The tap on the still recording buffer starts at the oldest audio kept.
    const tap = await createLiveAudioBufferFromLiveVideo(live, {
      targetSampleRateHz: 16000,
    });
    let samples = 0;
    for (let i = 0; i < 40 && samples === 0; i++) {
      await sleep(100);
      const a = await getPipelineAudioBufferInfo(tap.audio.bufferId);
      samples = (a as { numSamples?: number }).numSamples ?? 0;
    }
    await sleep(1000);
    const a = await getPipelineAudioBufferInfo(tap.audio.bufferId);
    out.tapSamples = (a as { numSamples?: number }).numSamples ?? 0;
    await tap.stop();
    await releasePipelineAudioBuffer(tap.audio.bufferId).catch(() => undefined);

    try {
      await createLiveAudioBufferFromLiveVideo(live, {
        startAt: 'liveEdge',
      } as never);
      out.startAtCode = 'resolved';
    } catch (e) {
      out.startAtCode = codeOf(e);
    }

    const done = await finalizeLiveVideoBuffer(live);
    for (const [key, us] of [
      ['frameAt1s', 1_000_000],
      ['frameAt6s', 6_000_000],
    ] as const) {
      try {
        const img = await createOfflineImageBufferFromVideo(done, {
          sampling: 'times',
          timesUs: [us],
          maxSide: 64,
        });
        out[key] = `frames=${img.frameCount}`;
        await releaseOfflineImageBuffer(img.imageBufferId).catch(
          () => undefined
        );
      } catch (e) {
        out[key] = codeOf(e);
      }
    }
  } finally {
    unsub();
    await releaseVideoBuffer(live).catch(() => undefined);
  }
  return out;
}

async function retentionChecks(clip: FileSource): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const capped = await liveRetention(clip, { mode: 'maxSeconds', seconds: 2 });
  // 8 s clip, a keyframe each second, cap 2 s: the spool keeps 5 s..8 s.
  cases.push({
    name: 'retention_maxSeconds_evicts',
    ok:
      capped.seekableStartUs === 4_999_950 ||
      capped.seekableStartUs === 5_000_000,
    ...capped,
  });
  cases.push({
    name: 'retention_maxSeconds_events',
    ok:
      (capped.spoolOverflowEvents as number) > 0 &&
      typeof capped.lastTotalFramesWritten === 'number',
    spoolOverflowEvents: capped.spoolOverflowEvents,
    lastTotalFramesWritten: capped.lastTotalFramesWritten,
  });
  cases.push({
    name: 'retention_maxSeconds_old_frame_evicted',
    ok:
      capped.frameAt1s === 'VIDEO_FRAME_EVICTED' &&
      capped.frameAt6s === 'frames=1',
    frameAt1s: capped.frameAt1s,
    frameAt6s: capped.frameAt6s,
  });
  cases.push({
    name: 'tap_on_capped_buffer_delivers',
    ok: (capped.tapSamples as number) > 0,
    tapSamples: capped.tapSamples,
  });
  cases.push({
    name: 'tap_startAt_rejected',
    ok: capped.startAtCode === 'VIDEO_INVALID_ARGUMENT',
    startAtCode: capped.startAtCode,
  });
  const session = await liveRetention(clip, 'session');
  cases.push({
    name: 'retention_session_keeps_all',
    ok:
      session.seekableStartUs === 0 &&
      session.spoolOverflowEvents === 0 &&
      session.frameAt1s === 'frames=1',
    ...session,
  });
  try {
    await createEmptyLiveVideoBuffer({
      retention: { mode: 'maxSeconds', seconds: 0 },
    });
    cases.push({ name: 'retention_zero_cap_rejected', ok: false });
  } catch (e) {
    cases.push({
      name: 'retention_zero_cap_rejected',
      ok: codeOf(e) === 'VIDEO_INVALID_ARGUMENT',
      code: codeOf(e),
    });
  }
  return cases;
}

async function textProgressCheck(): Promise<CaseResult> {
  const text = Array.from(
    { length: 8 },
    (_, i) => `This is sentence number ${i + 1} of the progress check.`
  ).join(' ');
  const input = await createOfflineTextBufferFromText(text);
  const progress: OrchestrationProgress[] = [];
  try {
    const result = await runOfflineTextPipeline(
      input,
      async () => {
        throw new Error('release check: no consumer');
      },
      {
        segmentation: {
          mode: 'auto',
          policy: {
            evaluator: 'text_synthetic_auto',
            sentenceBoundary: true,
            maxLengthChars: 60,
          } as never,
        },
        errorRecovery: 'skip',
        textSkipPlaceholder: '',
        onProgress: (p) => progress.push(p),
      }
    );
    if (result.outputBuffer) {
      await releasePipelineTextBuffer(result.outputBuffer).catch(
        () => undefined
      );
    }
    return {
      name: 'text_pipeline_progress_duration',
      ok:
        progress.length > 1 &&
        progress.every(
          (p) =>
            p.currentSegmentDurationMs === 0 &&
            p.currentSegmentStartMs === undefined
        ),
      segments: progress.length,
      durationsMs: progress.map((p) => p.currentSegmentDurationMs),
      fractions: progress.map((p) => Number(p.fraction.toFixed(3))),
    };
  } finally {
    await releasePipelineTextBuffer(input).catch(() => undefined);
  }
}

async function errorCodeChecks(): Promise<CaseResult[]> {
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const expect: Array<[string, () => Promise<unknown>, string]> = [
    [
      'tts_sample_rate_unknown',
      () => native.getTtsSampleRate('tts_release_check_none'),
      'TTS_NOT_INITIALIZED',
    ],
    [
      'tts_num_speakers_unknown',
      () => native.getTtsNumSpeakers('tts_release_check_none'),
      'TTS_NOT_INITIALIZED',
    ],
    [
      'diarization_stream_flush_unknown',
      () => native.flushStreamingDiarization('diar_release_check_none'),
      'DIARIZATION_NOT_INITIALIZED',
    ],
    [
      'diarization_stream_feed_no_id',
      () => native.feedStreamingDiarization('', 'off_release_check_none'),
      'DIARIZATION_INVALID_ARGUMENT',
    ],
    [
      'vad_offline_unknown',
      () =>
        native.runVadOffline(
          'vad_release_check_none',
          'off_release_check_none',
          'seg_off_release_check_none',
          {}
        ),
      'VAD_INVALID_ARGUMENT',
    ],
    [
      'separation_sample_rate_unknown',
      () => native.getSeparationSampleRate('sep_release_check_none'),
      'SEPARATION_INVALID_ARGUMENT',
    ],
    [
      'enhancement_sample_rate_unknown',
      () => native.getEnhancementSampleRate('enh_release_check_none'),
      'ENHANCEMENT_INVALID_ARGUMENT',
    ],
    [
      'tts_sample_rate_no_id',
      () => native.getTtsSampleRate(''),
      'TTS_INVALID_ARGUMENT',
    ],
    [
      'diarization_stream_pipeline_unknown',
      () =>
        native.startStreamingDiarizationPipeline(
          'diar_release_check_none',
          'live_release_check_none',
          'seg_live_release_check_none',
          {}
        ),
      'DIARIZATION_NOT_INITIALIZED',
    ],
  ];
  const cases: CaseResult[] = [];
  for (const [name, call, want] of expect) {
    try {
      const value = await call();
      cases.push({ name, ok: false, want, got: 'resolved', value });
    } catch (e) {
      cases.push({ name, ok: codeOf(e) === want, want, got: codeOf(e) });
    }
  }
  return cases;
}

export async function runReleaseChecks(): Promise<void> {
  const dir = baseDir();
  const clip = fileSourceFromBundledPath(TEST_VIDEO_FILES.PREVIEW_H264_AAC);
  const cases: CaseResult[] = [];
  let error: string | null = null;
  const save = () =>
    writeFile(
      `${dir}/result.json`,
      JSON.stringify({ platform: Platform.OS, cases, error }, null, 2),
      'utf8'
    );
  const step = async (name: string, run: () => Promise<void>) => {
    try {
      await run();
    } catch (e) {
      cases.push({ name, ok: false, error: String(e) });
    }
    await save();
    console.log(`[RELEASE-CHECKS] ${name} done`);
  };
  try {
    await step('retention', async () => {
      cases.push(...(await retentionChecks(clip)));
    });
    await step('text_progress', async () => {
      cases.push(await textProgressCheck());
    });
    await step('error_codes', async () => {
      cases.push(...(await errorCodeChecks()));
    });
  } catch (e) {
    error = String(e);
  }
  await save();
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    () => undefined
  );
  for (const c of cases) {
    console.log(
      `[RELEASE-CHECKS] ${c.ok ? 'PASS' : 'FAIL'} ${c.name} ${JSON.stringify(
        c
      )}`
    );
  }
  console.log(
    `[RELEASE-CHECKS] finished ${cases.filter((c) => c.ok).length}/${
      cases.length
    }`
  );
}
