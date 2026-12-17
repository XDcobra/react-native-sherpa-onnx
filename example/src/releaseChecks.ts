import {
  DeviceEventEmitter,
  NativeEventEmitter,
  NativeModules,
  Platform,
  TurboModuleRegistry,
} from 'react-native';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  MainBundlePath,
  appendFile,
  copyFile,
  exists,
  existsAssets,
  mkdir,
  moveFile,
  readDir,
  unlink,
  readFile,
  stat,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import { createAudioMixer } from 'react-native-sherpa-onnx/audiomix';
import { computeAudioPeaks } from 'react-native-sherpa-onnx/audiopeaks';
import { configureCodecs, getCodecInfo } from 'react-native-sherpa-onnx/codec';
import {
  detectDocumentFormat,
  extractDocumentText,
} from 'react-native-sherpa-onnx/document';
import {
  getHuggingFaceFileUrl,
  runDownloadJobs,
  verifyFileSha256,
} from 'react-native-sherpa-onnx/download';
import {
  extractArchive,
  listBundledArchives,
} from 'react-native-sherpa-onnx/extraction';
import { parseMemoryPressureEvent } from 'react-native-sherpa-onnx/memory';
import {
  getWhisperLanguages,
  iso6391HintsForOcrModelType,
} from 'react-native-sherpa-onnx/model-languages';
import {
  extractPdfTextLayer,
  isPdfiumEnabled,
} from 'react-native-sherpa-onnx/pdf';
import {
  getReaderBlocks,
  getReaderToc,
  loadReaderDocument,
  releaseReaderDocument,
} from 'react-native-sherpa-onnx/reader';
import {
  appendPartial,
  commitSegment,
  getSegmentCount,
  getSegments,
  setPartial,
} from 'react-native-sherpa-onnx/segment';
import {
  bundledModelFileSource,
  listModelsAtPath,
} from 'react-native-sherpa-onnx/utils';
import { createVideoPreviewPlayer } from 'react-native-sherpa-onnx/videopreview';
import { computeAudioVisualizationProfile } from 'react-native-sherpa-onnx/visualization';
import { getModelLicenses } from 'react-native-sherpa-onnx/licenses';
import {
  createEmptyLiveVideoBuffer,
  createLiveAudioBufferFromLiveVideo,
  createOfflineAudioBufferFromVideo,
  createOfflineImageBufferFromVideo,
  createOfflineVideoBufferFromFile,
  exportVideo,
  finalizeLiveVideoBuffer,
  getPipelineVideoBufferInfo,
  getVideoKeyframeTimes,
  ingestFileToLiveVideoBuffer,
  releasePipelineVideoBuffer,
  subscribeLiveVideoBufferEvents,
  type LiveVideoBufferEvent,
  type LiveVideoBufferInfo,
  type LiveVideoBufferRef,
  type OfflineVideoBufferRef,
  type VideoRetention,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  appendSamplesToLiveAudioBuffer,
  createEmptyLiveAudioBuffer,
  createEmptyOfflineAudioBuffer,
  createOfflineAudioBufferFromFile,
  createOfflineAudioBufferFromLive,
  createOfflineAudioBufferFromSamples,
  finalizeLiveAudioBuffer,
  getLiveAudioBufferSamplesSlice,
  getOfflineAudioBufferSamplesSlice,
  getPipelineAudioBufferInfo,
  ingestFileToLiveAudioBuffer,
  releasePipelineAudioBuffer,
  type OfflineAudioBufferRef,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';
import {
  createOfflineImageBufferFromFiles,
  ensureOfflineImageBufferFrame,
  exportOfflineImageBufferFrame,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  createEmptyLiveTextBuffer,
  createEmptyOfflineTextBuffer,
  createOfflineTextBufferFromLive,
  createOfflineTextBufferFromText,
  finalizeLiveTextBuffer,
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';
import {
  detectModel,
  getCustomModelPathRequirements,
  resolveFileSource,
} from 'react-native-sherpa-onnx/detect';
import { setDebugQnnSimulation } from 'react-native-sherpa-onnx/diagnostics';
import {
  getAvailableProviders,
  getCoreMlSupport,
  getNnapiSupport,
  getQnnDeviceInfo,
  getQnnSupport,
  getXnnpackSupport,
  prepareQnnRuntime,
  probeQnnRuntime,
  type AccelerationSupport,
  type ProviderAttempt,
  type ProviderRequest,
} from 'react-native-sherpa-onnx/provider';
import {
  createStreamingVad,
  detectVadModel,
} from 'react-native-sherpa-onnx/vad';
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import {
  appendLiveSegment,
  createEmptyLiveSegmentBuffer,
  createEmptyOfflineSegmentBuffer,
  createOfflineSegmentBufferFromLive,
  finalizeLiveSegmentBuffer,
  getLiveSegmentBufferSegmentCount,
  getLiveSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';
import { createKws, detectKwsModel } from 'react-native-sherpa-onnx/kws';
import { createTts, detectTtsModel } from 'react-native-sherpa-onnx/tts';
import {
  createStreamingStt,
  createStt,
  detectSttModel,
  type SttConcreteModelType,
  type SttCustomConfig,
} from 'react-native-sherpa-onnx/stt';
import {
  createEnhancement,
  createStreamingEnhancement,
  detectEnhancementModel,
} from 'react-native-sherpa-onnx/enhancement';
import {
  createPunctuation,
  createStreamingPunctuation,
  detectPunctuationModel,
} from 'react-native-sherpa-onnx/punctuation';
import {
  createAudioTagging,
  detectAudioTaggingModel,
} from 'react-native-sherpa-onnx/audio-tagging';
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import { detectSpeakerEmbeddingModel } from 'react-native-sherpa-onnx/speaker-embedding';
import {
  createLanguageId,
  detectLanguageIdModel,
} from 'react-native-sherpa-onnx/language-identification';
import { createOcr, detectOcrModel } from 'react-native-sherpa-onnx/ocr';
import {
  createSeparation,
  detectSeparationModel,
} from 'react-native-sherpa-onnx/separation';
import {
  createDiarization,
  createStreamingDiarization,
  detectDiarizationModel,
} from 'react-native-sherpa-onnx/diarization';
import { getBundledModelFileSource } from './modelConfig';
import { bundledEnUsTtsLexicon } from './utils/enUsTtsLexicon';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
// The text orchestrator has no public entry point of its own (punctuation
// needs a model); the check drives it straight from the library sources.
import {
  runOfflineTextPipeline,
  type OrchestrationProgress,
} from '../../src/pipeline/offlineOrchestrator';
import { resolveTextInputNormalization } from '../../src/punctuation/textInputNormalization';
import { fileSourceFromBundledPath } from './utils/fileSourceFromUri';
import { TEST_VIDEO_FILES } from './videoConfig';
import { TEST_AUDIO_FILES, TEST_CODEC_FILES } from './audioConfig';
import { TEST_EDOC_FILES } from './documentConfig';
import { TEST_IMAGE_CODEC_FILES } from './imageConfig';
import { TEST_PDF_FILES } from './pdfConfig';

/**
 * Automated checks of the live video retention cap, the live audio tap, the
 * audio priming, the audio a live buffer holds, the live video events, the live
 * audio retention cap, the text pipeline progress, the native codes for a
 * missing instance and the execution provider rules (attempts, forced failures,
 * probes). A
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

/**
 * One check. `skipped` is a check whose case cannot happen on this device or OS version: it
 * is not a pass (`ok` is true so it is no failure) and the totals count it apart.
 */
type CaseResult = {
  name: string;
  ok: boolean;
  skipped?: boolean;
  [key: string]: unknown;
};

/** A check that cannot test its case here; never counted as a pass. */
function skippedCase(name: string, why: string): CaseResult {
  return { name, ok: true, skipped: true, why: `skipped (${why})` };
}

/** `passed N, failed N, skipped N of total`: a skipped check is neither a pass nor a failure. */
function totalsOf(cases: readonly CaseResult[]): string {
  const skipped = cases.filter((c) => c.skipped === true).length;
  const failed = cases.filter((c) => !c.ok).length;
  const passed = cases.length - skipped - failed;
  return `passed ${passed}, failed ${failed}, skipped ${skipped} of ${cases.length}`;
}

function verdictOf(c: CaseResult): string {
  return c.skipped === true ? 'SKIP' : c.ok ? 'PASS' : 'FAIL';
}

const sleep = (ms: number) =>
  new Promise<void>((r) => setTimeout(() => r(), ms));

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
  const live = await createEmptyLiveVideoBuffer({ ringMs: 1000, retention });
  let overflow = 0;
  let lastTotal: number | undefined;
  let appended = 0;
  let lastAppended: LiveVideoBufferEvent | undefined;
  let gops = 0;
  let lastGop: LiveVideoBufferEvent | undefined;
  let finished: LiveVideoBufferEvent | undefined;
  let tapGaps = 0;
  const unsub = subscribeLiveVideoBufferEvents(live, (e) => {
    if (e.type === 'spoolOverflow') {
      overflow += 1;
      lastTotal = e.totalFramesWritten;
    } else if (e.type === 'packetsAppended') {
      appended += 1;
      lastAppended = e;
    } else if (e.type === 'gopCommitted') {
      gops += 1;
      lastGop = e;
    } else if (e.type === 'finished') {
      finished = e;
    } else if (e.type === 'audioTapGap') {
      tapGaps += 1;
    }
  });
  const out: Record<string, unknown> = {};
  try {
    await ingestFileToLiveVideoBuffer(clip, live, {
      pacing: 'asFast',
      includeAudio: true,
    });
    await sleep(500); // events are delivered on the JS queue after the ingest
    const info = await getPipelineVideoBufferInfo(live);
    out.seekableStartUs = info.seekableStartUs;
    out.seekableEndUs = info.seekableEndUs;
    out.frameCount = info.frameCount;
    out.spoolOverflowEvents = overflow;
    out.lastTotalFramesWritten = lastTotal;
    const liveInfo = info as LiveVideoBufferInfo;
    out.liveEdgeUs = liveInfo.liveEdgeUs;
    out.totalFramesWritten = liveInfo.totalFramesWritten;
    out.packetsAppendedEvents = appended;
    out.lastAppended = lastAppended && {
      frameCount: lastAppended.frameCount,
      totalFramesWritten: lastAppended.totalFramesWritten,
      liveEdgeUs: lastAppended.liveEdgeUs,
    };
    out.gopCommittedWhileRecording = gops;
    out.keyframes = (
      await getVideoKeyframeTimes(
        live,
        { fromUs: 0, toUs: liveInfo.liveEdgeUs ?? 0 },
        64
      )
    ).length;

    // The tap on the still recording buffer starts at the oldest audio kept.
    const tap = await createLiveAudioBufferFromLiveVideo(live, {
      targetSampleRateHz: 16000,
    });
    out.tapMediaStartUs = tap.mediaStartUs;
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

    out.tapGapEvents = tapGaps;

    const done = await finalizeLiveVideoBuffer(live);
    await sleep(300); // the finalize events arrive on the JS queue
    out.gopCommittedTotal = gops;
    out.lastGopFrameCount = lastGop?.frameCount;
    out.finishedFrameCount = finished?.frameCount;
    // Where the offline extract of the finished clip says its PCM starts.
    try {
      const extract = await createOfflineAudioBufferFromVideo(done, {
        targetSampleRateHz: 16000,
      });
      out.offlineMediaStartUs = extract.mediaStartUs;
      await releasePipelineAudioBuffer(extract.audio).catch(() => undefined);
    } catch (e) {
      out.offlineMediaStartUs = codeOf(e);
    }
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
        out[key] = `frames=${img.info.frameCount}`;
        await releasePipelineImageBuffer(img).catch(() => undefined);
      } catch (e) {
        out[key] = codeOf(e);
      }
    }
  } finally {
    unsub();
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
  return out;
}

async function retentionChecks(clip: FileSource): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const capped = await liveRetention(clip, {
    mode: 'maxDuration',
    maxMs: 2000,
  });
  // 8 s clip, a keyframe each second, cap 2 s: the spool keeps 5 s..8 s.
  cases.push({
    name: 'retention_maxDuration_evicts',
    ok:
      capped.seekableStartUs === 4_999_950 ||
      capped.seekableStartUs === 5_000_000,
    ...capped,
  });
  cases.push({
    name: 'retention_maxDuration_events',
    ok:
      (capped.spoolOverflowEvents as number) > 0 &&
      typeof capped.lastTotalFramesWritten === 'number',
    spoolOverflowEvents: capped.spoolOverflowEvents,
    lastTotalFramesWritten: capped.lastTotalFramesWritten,
  });
  cases.push({
    name: 'retention_maxDuration_old_frame_evicted',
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
  // The capped spool kept 5 s..8 s: the tap starts there (not at 0), and its
  // PCM runs from there to the end of the 8 s clip.
  const cappedStart = capped.tapMediaStartUs as number;
  const cappedTapUs = ((capped.tapSamples as number) * 1_000_000) / 16000;
  cases.push({
    name: 'tap_media_start_on_capped_buffer',
    ok:
      cappedStart > 4_000_000 &&
      cappedStart < 6_000_000 &&
      Math.abs(cappedTapUs - (8_000_000 - cappedStart)) < 100_000 &&
      capped.tapGapEvents === 0,
    tapMediaStartUs: cappedStart,
    tapUs: cappedTapUs,
    tapGapEvents: capped.tapGapEvents,
  });
  const session = await liveRetention(clip, 'session');
  // A buffer that kept everything: the tap starts at the clip's first real
  // sample, media time 0 (the AAC priming the edit list declares, 1024 samples
  // before 0, is dropped), and its PCM runs from there to the end of the 8 s
  // clip. The offline extract (range from 0 by default) is recorded for reference.
  const sessionStart = session.tapMediaStartUs as number;
  const sessionTapUs = ((session.tapSamples as number) * 1_000_000) / 16000;
  cases.push({
    name: 'tap_media_start_on_session_buffer',
    ok: sessionStart === 0 && Math.abs(sessionTapUs - 8_000_000) < 500,
    tapMediaStartUs: sessionStart,
    tapUs: sessionTapUs,
    offlineMediaStartUs: session.offlineMediaStartUs,
  });
  const last = session.lastAppended as
    | { frameCount?: number; totalFramesWritten?: number; liveEdgeUs?: number }
    | undefined;
  cases.push({
    name: 'live_video_packets_appended_fields',
    ok:
      session.packetsAppendedEvents === session.frameCount &&
      last?.frameCount === session.frameCount &&
      last?.totalFramesWritten === session.totalFramesWritten &&
      last?.liveEdgeUs === session.liveEdgeUs,
    packetsAppendedEvents: session.packetsAppendedEvents,
    frameCount: session.frameCount,
    lastAppended: last,
    liveEdgeUs: session.liveEdgeUs,
  });
  // 8 keyframes: 7 GOPs close while recording, the last one at finalize.
  cases.push({
    name: 'live_video_gop_committed',
    ok:
      (session.keyframes as number) > 1 &&
      session.gopCommittedWhileRecording ===
        (session.keyframes as number) - 1 &&
      session.gopCommittedTotal === session.keyframes &&
      session.lastGopFrameCount === session.frameCount &&
      session.finishedFrameCount === session.frameCount,
    keyframes: session.keyframes,
    gopCommittedWhileRecording: session.gopCommittedWhileRecording,
    gopCommittedTotal: session.gopCommittedTotal,
    lastGopFrameCount: session.lastGopFrameCount,
    finishedFrameCount: session.finishedFrameCount,
  });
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
      retention: { mode: 'maxDuration', maxMs: 0 },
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

/**
 * The AAC priming the clip's MP4 edit list declares (1024 samples before 0) is
 * dropped by every path: the track's audio starts at media time 0 and lasts
 * the declared 8 s, an extract from before the start starts at 0, a
 * whole-track extract holds the 8 s, and an export's audio starts at 0 too.
 */
async function primingChecks(clip: FileSource): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const video = await createOfflineVideoBufferFromFile(clip);
  let exported: OfflineVideoBufferRef | null = null;
  try {
    const track = (await getPipelineVideoBufferInfo(video)).audio;
    cases.push({
      name: 'priming_track_audio_starts_at_zero',
      ok:
        track?.startUs === 0 &&
        Math.abs((track?.durationUs ?? 0) - 8_000_000) < 500,
      startUs: track?.startUs,
      durationUs: track?.durationUs,
    });
    const head = await createOfflineAudioBufferFromVideo(video, {
      targetSampleRateHz: 16000,
      // The umbrella's ranges start at 0 or later (`fromUs >= 0`); the priming
      // lies before 0, so a range from 0 asks for audio from before the first
      // real sample's packet.
      fromUs: 0,
      toUs: 1_000_000,
    });
    cases.push({
      name: 'priming_extract_from_before_start',
      ok: head.mediaStartUs === 0 && head.audio.info.numSamples === 16000,
      mediaStartUs: head.mediaStartUs,
      numSamples: head.audio.info.numSamples,
    });
    await releasePipelineAudioBuffer(head.audio).catch(() => undefined);
    const whole = await createOfflineAudioBufferFromVideo(video, {
      targetSampleRateHz: 16000,
    });
    cases.push({
      name: 'priming_extract_whole_track',
      ok: whole.mediaStartUs === 0 && whole.audio.info.numSamples === 128000,
      mediaStartUs: whole.mediaStartUs,
      numSamples: whole.audio.info.numSamples,
    });
    await releasePipelineAudioBuffer(whole.audio).catch(() => undefined);
    const out = await exportVideo(
      video,
      { kind: 'app', base: 'cache', path: `${DIR}/priming_export.mp4` },
      'mp4',
      { bitrate: 500_000, maxSide: 320 }
    );
    exported = await createOfflineVideoBufferFromFile(out as FileSource);
    const exportedTrack = (await getPipelineVideoBufferInfo(exported)).audio;
    const exportedWhole = await createOfflineAudioBufferFromVideo(exported, {
      targetSampleRateHz: 16000,
    });
    cases.push({
      name: 'priming_export_audio_starts_at_zero',
      ok:
        exportedTrack?.startUs === 0 &&
        exportedWhole.mediaStartUs === 0 &&
        Math.abs(exportedWhole.audio.info.numSamples - 128000) <= 16,
      startUs: exportedTrack?.startUs,
      durationUs: exportedTrack?.durationUs,
      mediaStartUs: exportedWhole.mediaStartUs,
      numSamples: exportedWhole.audio.info.numSamples,
    });
    await releasePipelineAudioBuffer(exportedWhole.audio).catch(
      () => undefined
    );
  } finally {
    if (exported)
      await releasePipelineVideoBuffer(exported).catch(() => undefined);
    await releasePipelineVideoBuffer(video).catch(() => undefined);
  }
  return cases;
}

/** The tap of a live buffer that holds the whole clip, its first samples read back. */
async function tapHead(
  live: LiveVideoBufferRef,
  samples: number
): Promise<{ mediaStartUs: number; head: number[]; total: number }> {
  // A ring longer than the clip: the tap buffer keeps its first samples.
  const tap = await createLiveAudioBufferFromLiveVideo(live, {
    targetSampleRateHz: 16000,
    ringMs: 10_000,
  });
  try {
    let total = 0;
    for (let i = 0; i < 50; i++) {
      await sleep(100);
      const a = (await getPipelineAudioBufferInfo(tap.audio.bufferId)) as {
        totalSamplesWritten?: number;
      };
      if ((a.totalSamplesWritten ?? 0) === total && total > 0) break;
      total = a.totalSamplesWritten ?? 0;
    }
    const head = Array.from(
      getLiveAudioBufferSamplesSlice(tap.audio, 0, samples)
    );
    return { mediaStartUs: tap.mediaStartUs, head, total };
  } finally {
    await tap.stop();
    await releasePipelineAudioBuffer(tap.audio.bufferId).catch(() => undefined);
  }
}

function rms(x: number[]): number {
  return x.length ? Math.sqrt(x.reduce((s, v) => s + v * v, 0) / x.length) : 0;
}

/**
 * The priming on a live buffer. Without a spool (retention 'none') the audio
 * is in the ring only, which used to drop the stream's first packet (the
 * priming before 0) at the first frame: the tap then decoded the first frame
 * without its pre-roll. Its PCM equals the spooled buffer's tap now, from the
 * first frame on (the clip has sound from 0). A finished live buffer reports
 * the audio as its file does: from 0 to 8 s, the buffer's one end.
 */
async function livePrimingChecks(clip: FileSource): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const ringOnly = await createEmptyLiveVideoBuffer({
    ringMs: 10_000,
    retention: 'none',
  });
  const spooled = await createEmptyLiveVideoBuffer({
    ringMs: 10_000,
    retention: 'session',
  });
  try {
    for (const live of [ringOnly, spooled]) {
      await ingestFileToLiveVideoBuffer(clip, live, {
        pacing: 'asFast',
        includeAudio: true,
      });
    }
    const ringInfo = (await getPipelineVideoBufferInfo(
      ringOnly
    )) as LiveVideoBufferInfo;
    // 2048 samples at 16 kHz: the first 128 ms (the first AAC frame is 341).
    const a = await tapHead(ringOnly, 2048);
    const b = await tapHead(spooled, 2048);
    const first = 341;
    let firstDiff = 0;
    let restDiff = 0;
    for (let i = 0; i < Math.min(a.head.length, b.head.length); i++) {
      const d = Math.abs((a.head[i] ?? 0) - (b.head[i] ?? 0));
      if (i < first) firstDiff = Math.max(firstDiff, d);
      else restDiff = Math.max(restDiff, d);
    }
    const round = (v: number) => Math.round(v * 1e6) / 1e6;
    cases.push({
      name: 'priming_tap_ring_only_first_frame',
      ok:
        ringInfo.ringEvictedFrames === 0 &&
        a.mediaStartUs === 0 &&
        b.mediaStartUs === 0 &&
        a.head.length === 2048 &&
        b.head.length === 2048 &&
        rms(b.head.slice(0, first)) > 0.01 &&
        firstDiff < 1e-4 &&
        restDiff < 1e-4 &&
        a.total === b.total,
      ringEvictedFrames: ringInfo.ringEvictedFrames,
      mediaStartUs: [a.mediaStartUs, b.mediaStartUs],
      firstFrameRms: [
        round(rms(a.head.slice(0, first))),
        round(rms(b.head.slice(0, first))),
      ],
      firstFrameMaxDiff: round(firstDiff),
      restMaxDiff: round(restDiff),
      tapSamples: [a.total, b.total],
    });

    const done = await finalizeLiveVideoBuffer(spooled);
    const info = done.info;
    const whole = await createOfflineAudioBufferFromVideo(done, {
      targetSampleRateHz: 16000,
    });
    cases.push({
      name: 'priming_finished_live_audio_range',
      ok:
        info.audio?.startUs === 0 &&
        Math.abs((info.audio?.durationUs ?? 0) - 8_000_000) < 500 &&
        info.liveEdgeUs === 8_000_000 &&
        whole.mediaStartUs === 0 &&
        whole.audio.info.numSamples === 128000,
      startUs: info.audio?.startUs,
      durationUs: info.audio?.durationUs,
      liveEdgeUs: info.liveEdgeUs,
      mediaStartUs: whole.mediaStartUs,
      numSamples: whole.audio.info.numSamples,
    });
    await releasePipelineAudioBuffer(whole.audio).catch(() => undefined);
  } finally {
    await releasePipelineVideoBuffer(ringOnly).catch(() => undefined);
    await releasePipelineVideoBuffer(spooled).catch(() => undefined);
  }
  return cases;
}

/** The preview clip in a `{ mode: 'maxDuration', maxMs: 2000 }` buffer keeps its sound from here (µs). */
const CAPPED_AUDIO_START_US = 5_034_667;
/** Its extract at 16 kHz: the frames from there to the end of the 8 s clip. */
const CAPPED_EXTRACT_SAMPLES = 47445;

function rmsOf(x: Float32Array, from: number, to: number): number {
  let s = 0;
  for (let i = from; i < to; i++) s += (x[i] ?? 0) * (x[i] ?? 0);
  return to > from ? Math.sqrt(s / (to - from)) : 0;
}

/**
 * The audio a finished live buffer holds. A `maxDuration` buffer dropped its
 * first audio: its extract (which used to reject with VIDEO_AUDIO_DECODE_FAILED),
 * its audio range and the tap start at the oldest packet it holds, a range it
 * no longer holds is VIDEO_FRAME_EVICTED, and its export keeps the sound at its
 * time after the first frame (silence before it). A file ingest keeps all the
 * sound of a 10 fps clip whose sound runs 1 s past its picture.
 */
async function heldAudioChecks(
  clip: FileSource,
  tail: FileSource
): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const round = (v: number) => Math.round(v * 1e6) / 1e6;
  const capped = await createEmptyLiveVideoBuffer({
    ringMs: 1000,
    retention: { mode: 'maxDuration', maxMs: 2000 },
  });
  let exported: OfflineVideoBufferRef | null = null;
  try {
    await ingestFileToLiveVideoBuffer(clip, capped, {
      pacing: 'asFast',
      includeAudio: true,
    });
    const tap = await createLiveAudioBufferFromLiveVideo(capped, {
      targetSampleRateHz: 16000,
    });
    const tapMediaStartUs = tap.mediaStartUs;
    await tap.stop();
    await releasePipelineAudioBuffer(tap.audio.bufferId).catch(() => undefined);
    const done = await finalizeLiveVideoBuffer(capped);
    const info = done.info;
    let mediaStartUs: number | string = 'none';
    let numSamples = 0;
    try {
      const whole = await createOfflineAudioBufferFromVideo(done, {
        targetSampleRateHz: 16000,
      });
      mediaStartUs = whole.mediaStartUs;
      numSamples = whole.audio.info.numSamples;
      await releasePipelineAudioBuffer(whole.audio).catch(() => undefined);
    } catch (e) {
      mediaStartUs = codeOf(e);
    }
    let evictedRangeCode = 'resolved';
    try {
      const gone = await createOfflineAudioBufferFromVideo(done, {
        targetSampleRateHz: 16000,
        fromUs: 1_000_000,
        toUs: 2_000_000,
      });
      await releasePipelineAudioBuffer(gone.audio).catch(() => undefined);
    } catch (e) {
      evictedRangeCode = codeOf(e);
    }
    const startUs = info.audio?.startUs;
    cases.push({
      name: 'held_audio_capped_extract',
      ok:
        mediaStartUs === CAPPED_AUDIO_START_US &&
        tapMediaStartUs === CAPPED_AUDIO_START_US &&
        startUs === CAPPED_AUDIO_START_US &&
        Math.abs(
          (info.audio?.durationUs ?? 0) - (8_000_000 - CAPPED_AUDIO_START_US)
        ) < 500 &&
        numSamples === CAPPED_EXTRACT_SAMPLES &&
        evictedRangeCode === 'VIDEO_FRAME_EVICTED',
      mediaStartUs,
      tapMediaStartUs,
      startUs,
      durationUs: info.audio?.durationUs,
      numSamples,
      evictedRangeCode,
    });

    // The export starts at the oldest frame (5 s); the sound it holds starts
    // 34.667 ms later: about 555 samples at 16 kHz of silence, then the tone
    // (RMS 0.0625 in the clip, as the export keeps it).
    // No fromUs: the range starts at the seekable start. A fromUs before it
    // asks for frames the buffer dropped (VIDEO_FRAME_EVICTED).
    let belowSeekableCode = 'none';
    try {
      await exportVideo(
        done,
        {
          kind: 'app',
          base: 'cache',
          path: `${DIR}/held_audio_export_old.mp4`,
        },
        'mp4',
        { bitrate: 500_000, maxSide: 320, fromUs: 0 }
      );
    } catch (e) {
      belowSeekableCode = codeOf(e);
    }
    const out = await exportVideo(
      done,
      { kind: 'app', base: 'cache', path: `${DIR}/held_audio_export.mp4` },
      'mp4',
      { bitrate: 500_000, maxSide: 320 }
    );
    exported = await createOfflineVideoBufferFromFile(out as FileSource);
    const exportedTrack = (await getPipelineVideoBufferInfo(exported)).audio;
    let exportedSamples = 0;
    let silenceRms = -1;
    let toneRms = -1;
    if (exportedTrack) {
      const ex = await createOfflineAudioBufferFromVideo(exported, {
        targetSampleRateHz: 16000,
      });
      exportedSamples = ex.audio.info.numSamples;
      const head = getOfflineAudioBufferSamplesSlice(ex.audio, 0, 2000);
      silenceRms = round(rmsOf(head, 0, 400));
      toneRms = round(rmsOf(head, 800, 2000));
      await releasePipelineAudioBuffer(ex.audio).catch(() => undefined);
    }
    cases.push({
      name: 'held_audio_capped_export',
      ok:
        belowSeekableCode === 'VIDEO_FRAME_EVICTED' &&
        exportedTrack != null &&
        Math.abs(exportedSamples - 48000) <= 16 &&
        silenceRms >= 0 &&
        silenceRms < 0.005 &&
        toneRms > 0.055 &&
        toneRms < 0.07,
      belowSeekableCode,
      exportedAudio: exportedTrack != null,
      exportedSamples,
      silenceRms,
      toneRms,
    });
  } finally {
    if (exported)
      await releasePipelineVideoBuffer(exported).catch(() => undefined);
    await releasePipelineVideoBuffer(capped).catch(() => undefined);
  }

  // 10 fps, 2 s of picture, 3 s of sound: the ingest appends the sound after
  // the last frame (it used to stop 50 ms after it).
  const live = await createEmptyLiveVideoBuffer({
    ringMs: 10_000,
    retention: 'session',
  });
  const file = await createOfflineVideoBufferFromFile(tail);
  try {
    await ingestFileToLiveVideoBuffer(tail, live, {
      pacing: 'asFast',
      includeAudio: true,
    });
    const done = await finalizeLiveVideoBuffer(live);
    const info = done.info;
    const fileAudio = (await getPipelineVideoBufferInfo(file)).audio;
    const whole = await createOfflineAudioBufferFromVideo(done, {
      targetSampleRateHz: 16000,
    });
    cases.push({
      name: 'held_audio_ingest_tail',
      ok:
        info.liveEdgeUs === 2_000_000 &&
        info.audio?.startUs === 0 &&
        Math.abs((info.audio?.durationUs ?? 0) - 3_000_000) < 500 &&
        fileAudio?.durationUs === info.audio?.durationUs &&
        whole.mediaStartUs === 0 &&
        whole.audio.info.numSamples === 48000,
      liveEdgeUs: info.liveEdgeUs,
      startUs: info.audio?.startUs,
      durationUs: info.audio?.durationUs,
      fileDurationUs: fileAudio?.durationUs,
      mediaStartUs: whole.mediaStartUs,
      numSamples: whole.audio.info.numSamples,
    });
    await releasePipelineAudioBuffer(whole.audio).catch(() => undefined);
  } finally {
    await releasePipelineVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(file).catch(() => undefined);
  }
  return cases;
}

/** Tap options: the clip's rate for 0, ringMs as the tap buffer's ring. */
async function tapOptionChecks(clip: FileSource): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const live = await createEmptyLiveVideoBuffer({
    ringMs: 10_000,
    retention: 'session',
  });
  try {
    await ingestFileToLiveVideoBuffer(clip, live, {
      pacing: 'asFast',
      includeAudio: true,
    });
    const info = await getPipelineVideoBufferInfo(live);
    const clipRate = info.audio?.sampleRate ?? 0;
    const zero = await createLiveAudioBufferFromLiveVideo(live, {
      targetSampleRateHz: 0,
    });
    const zeroRate = zero.audio.info.sampleRate;
    await zero.stop();
    await releasePipelineAudioBuffer(zero.audio.bufferId).catch(
      () => undefined
    );
    cases.push({
      name: 'tap_rate_zero_keeps_clip_rate',
      ok: clipRate > 0 && zeroRate === clipRate,
      clipRate,
      tapRate: zeroRate,
    });

    const windowed = await createLiveAudioBufferFromLiveVideo(live, {
      targetSampleRateHz: 16000,
      ringMs: 2000,
    });
    let total = 0;
    for (let i = 0; i < 50; i++) {
      await sleep(100);
      const a = (await getPipelineAudioBufferInfo(windowed.audio.bufferId)) as {
        totalSamplesWritten?: number;
      };
      if ((a.totalSamplesWritten ?? 0) === total && total > 0) break;
      total = a.totalSamplesWritten ?? 0;
    }
    const a = (await getPipelineAudioBufferInfo(windowed.audio.bufferId)) as {
      numSamples?: number;
      totalSamplesWritten?: number;
      ringEvictedSamples?: number;
    };
    await windowed.stop();
    await releasePipelineAudioBuffer(windowed.audio.bufferId).catch(
      () => undefined
    );
    // While recording a live buffer reports its ring window: 2 s at 16 kHz.
    cases.push({
      name: 'tap_ring_ms_is_the_ring',
      ok:
        a.numSamples === 32000 &&
        (a.totalSamplesWritten ?? 0) > 100000 &&
        a.ringEvictedSamples === (a.totalSamplesWritten ?? 0) - 32000,
      numSamples: a.numSamples,
      totalSamplesWritten: a.totalSamplesWritten,
      ringEvictedSamples: a.ringEvictedSamples,
    });

    try {
      await createLiveAudioBufferFromLiveVideo(live, { ringMs: 0 });
      cases.push({ name: 'tap_bad_ring_rejected', ok: false });
    } catch (e) {
      cases.push({
        name: 'tap_bad_ring_rejected',
        ok: codeOf(e) === 'VIDEO_INVALID_ARGUMENT',
        code: codeOf(e),
      });
    }
  } finally {
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
  return cases;
}

/** Live audio { mode: 'maxDuration' } keeps the newest maxMs; JS appends send events. */
async function audioRetentionChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  let events = 0;
  let frames = 0;
  const live = await createEmptyLiveAudioBuffer({
    sampleRate: 16000,
    ringMs: 1000,
    retention: { mode: 'maxDuration', maxMs: 2000 },
    onFramesAppended: (e) => {
      events += 1;
      frames += e.frameCount;
    },
  });
  // 10 s in 0.1 s chunks; sample i has the value i / 160000.
  const chunk = 1600;
  const total = 160000;
  for (let at = 0; at < total; at += chunk) {
    const pcm = new Float32Array(chunk);
    for (let i = 0; i < chunk; i++) pcm[i] = (at + i) / total;
    appendSamplesToLiveAudioBuffer(live, pcm, 16000);
  }
  await sleep(500); // append events arrive on the JS queue
  await finalizeLiveAudioBuffer(live);
  // The spool rule: keep 2 s (32000), trim once more than 2.5 s (40000) piled up.
  let expected = 0;
  for (let at = 0; at < total; at += chunk) {
    expected += chunk;
    if (expected > 40000) expected = 32000;
  }
  const kept = await createOfflineAudioBufferFromLive(live, {
    mode: 'fullIfSpooled',
  });
  const keptSamples = kept.info.numSamples;
  await releasePipelineAudioBuffer(kept).catch(() => undefined);
  await releasePipelineAudioBuffer(live).catch(() => undefined);
  cases.push({
    name: 'audio_retention_maxDuration_keeps_tail',
    ok: keptSamples === expected,
    keptSamples,
    expected,
  });
  cases.push({
    name: 'audio_js_append_sends_frames_events',
    ok: events > 0 && frames === total,
    events,
    frames,
  });
  cases.push(...(await audioMoveResampleChecks()));
  cases.push(...(await movedLiveStartChecks()));
  cases.push(...(await finalizedLiveStartChecks()));
  cases.push(...(await audioCallerSpoolChecks()));
  try {
    await createEmptyLiveAudioBuffer({
      retention: { mode: 'maxDuration', maxMs: Number.NaN },
    });
    cases.push({ name: 'audio_retention_bad_cap_rejected', ok: false });
  } catch (e) {
    cases.push({
      name: 'audio_retention_bad_cap_rejected',
      ok: codeOf(e) === 'AUDIO_INVALID_ARGUMENT',
      code: codeOf(e),
    });
  }
  return cases;
}

/**
 * A live pipeline start with a live audio id that was moved into an offline buffer answers
 * `AUDIO_BUFFER_INVALIDATED`: through the segmentation engine (audio tagging live overload)
 * and through a direct starter (VAD).
 */
async function movedLiveStartChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const codeOfStart = async (start: () => Promise<unknown>) => {
    try {
      await start();
      return 'resolved';
    } catch (e) {
      return codeOf(e);
    }
  };
  let moved:
    | Awaited<ReturnType<typeof createOfflineAudioBufferFromLive>>
    | undefined;
  let textOut:
    | Awaited<ReturnType<typeof createEmptyLiveTextBuffer>>
    | undefined;
  let segOut:
    | Awaited<ReturnType<typeof createEmptyLiveSegmentBuffer>>
    | undefined;
  let tagging: Awaited<ReturnType<typeof createAudioTagging>> | undefined;
  let vad: Awaited<ReturnType<typeof createStreamingVad>> | undefined;
  try {
    const live = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 1000,
      retention: { mode: 'maxDuration', maxMs: 60000 },
    });
    appendSamplesToLiveAudioBuffer(live, new Float32Array(16000), 16000);
    await finalizeLiveAudioBuffer(live);
    moved = await createOfflineAudioBufferFromLive(live, {
      mode: 'fullIfSpooled',
    });
    textOut = await createEmptyLiveTextBuffer();
    segOut = await createEmptyLiveSegmentBuffer();
    const textBuf = textOut;
    const segBuf = segOut;
    tagging = await createAudioTagging({
      modelSource: getBundledModelFileSource(
        'sherpa-onnx-ced-mini-audio-tagging-2024-04-19'
      ),
    });
    const taggingEngine = tagging;
    const taggingCode = await codeOfStart(() =>
      taggingEngine.tag(live, textBuf, {
        segmentation: {
          policy: { evaluator: 'speech_energy_silence' },
        },
      })
    );
    cases.push({
      name: 'moved_live_id_audio_tagging_live_gives_invalidated',
      ok: taggingCode === 'AUDIO_BUFFER_INVALIDATED',
      got: taggingCode,
    });
    vad = await createStreamingVad({
      modelSource: getBundledModelFileSource('silero_vad_v5'),
    });
    const vadEngine = vad;
    const vadCode = await codeOfStart(() =>
      vadEngine.process({ audioIn: live, segmentOut: segBuf })
    );
    cases.push({
      name: 'moved_live_id_vad_live_gives_invalidated',
      ok: vadCode === 'AUDIO_BUFFER_INVALIDATED',
      got: vadCode,
    });
  } catch (e) {
    cases.push({
      name: 'moved_live_id_checks_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await tagging?.destroy().catch(() => undefined);
    await vad?.destroy().catch(() => undefined);
    if (segOut)
      await releasePipelineSegmentBuffer(segOut).catch(() => undefined);
    if (textOut)
      await releasePipelineTextBuffer(textOut).catch(() => undefined);
    if (moved) await releasePipelineAudioBuffer(moved).catch(() => undefined);
  }
  return cases;
}

/**
 * A streaming pipeline start with a live audio buffer that is already finalized answers the
 * module's `*_BUFFER_NOT_RECORDING` code and starts nothing: here the VAD live starter, with a
 * finalized input and with a finalized segment output.
 */
async function finalizedLiveStartChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  let live: Awaited<ReturnType<typeof createEmptyLiveAudioBuffer>> | undefined;
  let segOut:
    | Awaited<ReturnType<typeof createEmptyLiveSegmentBuffer>>
    | undefined;
  let liveRec: typeof live;
  let segFinal: typeof segOut;
  let vad: Awaited<ReturnType<typeof createStreamingVad>> | undefined;
  try {
    live = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 1000,
      retention: { mode: 'maxDuration', maxMs: 60000 },
    });
    appendSamplesToLiveAudioBuffer(live, new Float32Array(16000), 16000);
    await finalizeLiveAudioBuffer(live);
    segOut = await createEmptyLiveSegmentBuffer();
    vad = await createStreamingVad({
      modelSource: getBundledModelFileSource('silero_vad_v5'),
    });
    const audioIn = live;
    const segmentOut = segOut;
    let vadCode = 'resolved';
    try {
      await vad.process({ audioIn, segmentOut });
    } catch (e) {
      vadCode = codeOf(e);
    }
    cases.push({
      name: 'finalized_live_input_vad_live_gives_not_recording',
      ok: vadCode === 'VAD_BUFFER_NOT_RECORDING',
      got: vadCode,
    });

    liveRec = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 1000,
      retention: { mode: 'maxDuration', maxMs: 60000 },
    });
    segFinal = await createEmptyLiveSegmentBuffer();
    await finalizeLiveSegmentBuffer(segFinal);
    const recordingIn = liveRec;
    const finalSegmentOut = segFinal;
    let segCode = 'resolved';
    try {
      await vad.process({ audioIn: recordingIn, segmentOut: finalSegmentOut });
    } catch (e) {
      segCode = codeOf(e);
    }
    cases.push({
      name: 'finalized_segment_output_vad_live_gives_not_recording',
      ok: segCode === 'VAD_BUFFER_NOT_RECORDING',
      got: segCode,
    });
  } catch (e) {
    cases.push({
      name: 'finalized_live_input_checks_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await vad?.destroy().catch(() => undefined);
    if (segOut)
      await releasePipelineSegmentBuffer(segOut).catch(() => undefined);
    if (segFinal)
      await releasePipelineSegmentBuffer(segFinal).catch(() => undefined);
    if (live) await releasePipelineAudioBuffer(live).catch(() => undefined);
    if (liveRec)
      await releasePipelineAudioBuffer(liveRec).catch(() => undefined);
  }
  return cases;
}

/** How a live output of a running pipeline goes away (or ends) before the pipeline's next write. */
type OutputEnd = 'released' | 'moved' | 'finalizedThenReleased' | 'finalized';

/** A pipeline whose live output the rows below take away: an engine, its start and its output. */
type OutputWriter = {
  name: string;
  /** The module prefix of its codes (`<MODULE>_BUFFER_NOT_FOUND`). */
  module: string;
  slot: string;
  /** The kind the pipeline names in `userInfo.bufferKind`. */
  bufferKind: 'liveAudio' | 'liveText' | 'liveSegment';
  /** The ends this writer's output gets (a moved output is live audio only). */
  ends: OutputEnd[];
  create: () => Promise<{
    destroy: () => Promise<void>;
    /** Starts the pipeline on `input` with the buffer under test as its `slot` output. */
    start: (
      input: string,
      out: string,
      other: string
    ) => Promise<{
      completed: Promise<{ reason: string }>;
      stop: () => Promise<void>;
    }>;
  }>;
  /** Makes the buffer under test (and the second output some writers need). */
  makeOutput: () => Promise<string>;
  /** Feeds the input so that the pipeline writes its output (and finishes the input if needed). */
  feed: (input: string) => Promise<void>;
};

const OUTPUT_WRITERS: OutputWriter[] = [
  {
    // The streaming enhancement writes denoised audio for every chunk it reads.
    name: 'enhancement_online',
    module: 'ENHANCEMENT',
    slot: 'audioOut',
    bufferKind: 'liveAudio',
    ends: ['released', 'moved', 'finalizedThenReleased', 'finalized'],
    create: async () => {
      const engine = await createStreamingEnhancement({
        modelSource: getBundledModelFileSource('gtcrn_simple'),
      });
      return {
        destroy: () => engine.destroy(),
        start: (input, out) => engine.enhance(input, out),
      };
    },
    makeOutput: async () =>
      (await createEmptyLiveAudioBuffer({ sampleRate: 16000, ringMs: 1000 }))
        .bufferId,
    feed: async (input) => {
      appendSamplesToLiveAudioBuffer(input, outputTone(1), 16000);
    },
  },
  {
    // Audio tagging writes one text line per committed segment of the attached segmentation.
    name: 'audio_tagging_live',
    module: 'AUDIO_TAGGING',
    slot: 'textOut',
    bufferKind: 'liveText',
    ends: ['released', 'finalizedThenReleased', 'finalized'],
    create: () => createAudioTaggingWriter('text'),
    makeOutput: async () => (await createEmptyLiveTextBuffer()).bufferId,
    feed: feedSegmentedTone,
  },
  {
    // The same pipeline annotates a target segment buffer for every committed segment.
    name: 'audio_tagging_live',
    module: 'AUDIO_TAGGING',
    slot: 'targetSegmentOut',
    bufferKind: 'liveSegment',
    ends: ['released', 'finalizedThenReleased'],
    create: () => createAudioTaggingWriter('segment'),
    makeOutput: async () => (await createEmptyLiveSegmentBuffer()).bufferId,
    feed: feedSegmentedTone,
  },
];

/** A loud 440 Hz tone of `seconds` at 16 kHz: speech to the energy segmentation. */
function outputTone(seconds: number): Float32Array {
  const out = new Float32Array(Math.round(16000 * seconds));
  for (let i = 0; i < out.length; i++) {
    out[i] = 0.5 * Math.sin((2 * Math.PI * 440 * i) / 16000);
  }
  return out;
}

/**
 * A tone, then silence, then the end of the input: the energy segmentation commits a segment. The
 * tone is 2 s, well above the 1.5 s audio tagging needs for a segment.
 */
async function feedSegmentedTone(input: string): Promise<void> {
  appendSamplesToLiveAudioBuffer(input, outputTone(2), 16000);
  appendSamplesToLiveAudioBuffer(input, new Float32Array(19200), 16000);
  await finalizeLiveAudioBuffer(input);
}

async function createAudioTaggingWriter(
  which: 'text' | 'segment'
): ReturnType<OutputWriter['create']> {
  const tagging = await createAudioTagging({
    modelSource: getBundledModelFileSource(
      'sherpa-onnx-ced-mini-audio-tagging-2024-04-19'
    ),
  });
  return {
    destroy: () => tagging.destroy(),
    // `out` is the buffer under test; `other` the second output the pipeline needs.
    start: (input, out, other) =>
      tagging.tag(input, which === 'text' ? out : other, {
        segmentation: { policy: { evaluator: 'speech_energy_silence' } },
        ...(which === 'segment' ? { targetSegmentBuffer: out } : {}),
      }),
  };
}

/**
 * A live output of a running pipeline goes away before the pipeline's next write (deterministic:
 * the pipeline idles until the input is fed after the output changed, so the write that follows
 * meets the changed output). `completed` rejects with the module's `<MODULE>_BUFFER_NOT_FOUND`
 * (released, or finalized and then released) or `AUDIO_BUFFER_INVALIDATED` (moved into an offline
 * buffer), and `userInfo` is `{ bufferId, bufferRole: 'output', bufferKind }`; an output that is
 * only finalized ends the pipeline normally (`outputFinalized`).
 */
async function liveOutputGoneChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  for (const writer of OUTPUT_WRITERS) {
    let engine: Awaited<ReturnType<OutputWriter['create']>> | undefined;
    try {
      engine = await writer.create();
      for (const end of writer.ends) {
        cases.push(await liveOutputGoneCase(writer, engine, end));
      }
    } catch (e) {
      cases.push({
        name: `live_output_${writer.name}_${writer.slot}_setup`,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  }
  return cases;
}

async function liveOutputGoneCase(
  writer: OutputWriter,
  engine: Awaited<ReturnType<OutputWriter['create']>>,
  end: OutputEnd
): Promise<CaseResult> {
  const name = `live_output_${writer.name}_${writer.slot}_${end}_while_running`;
  const releaseOf = async (id: string) => {
    if (writer.bufferKind === 'liveAudio') await releasePipelineAudioBuffer(id);
    else if (writer.bufferKind === 'liveText')
      await releasePipelineTextBuffer(id);
    else await releasePipelineSegmentBuffer(id);
  };
  const finalizeOf = async (id: string) => {
    if (writer.bufferKind === 'liveAudio') {
      appendSamplesToLiveAudioBuffer(id, new Float32Array(1600), 16000);
      await finalizeLiveAudioBuffer(id);
    } else if (writer.bufferKind === 'liveText') {
      await finalizeLiveTextBuffer(id);
    } else {
      await finalizeLiveSegmentBuffer(id);
    }
  };
  const cleanup: Array<() => Promise<unknown>> = [];
  let handle: Awaited<ReturnType<typeof engine.start>> | undefined;
  let settled = false;
  let setup: string | undefined;
  let moveCode: string | undefined;
  let outId = '';
  let timer: ReturnType<typeof setTimeout> | undefined;
  let outcome:
    | { reason: string }
    | { code: string; userInfo: Record<string, unknown> | undefined }
    | undefined;
  try {
    const input = (
      await createEmptyLiveAudioBuffer({
        sampleRate: 16000,
        ringMs: 1000,
        retention: { mode: 'maxDuration', maxMs: 60000 },
      })
    ).bufferId;
    cleanup.push(() => releasePipelineAudioBuffer(input));
    outId = await writer.makeOutput();
    const madeOut = outId;
    cleanup.push(() => releaseOf(madeOut));
    // The tagging pipeline needs a text buffer next to a segment target; `other` is only read
    // where the writer needs it.
    const other =
      writer.bufferKind === 'liveSegment'
        ? (await createEmptyLiveTextBuffer()).bufferId
        : '';
    if (other) cleanup.push(() => releasePipelineTextBuffer(other));
    handle = await engine.start(input, outId, other);
    const pending = handle.completed.then(
      (c) => {
        settled = true;
        outcome = { reason: c.reason };
      },
      (e) => {
        settled = true;
        outcome = {
          code: codeOf(e),
          userInfo: (e as { userInfo?: Record<string, unknown> })?.userInfo,
        };
      }
    );
    // The pipeline is idle (nothing fed yet): change the output now, feed the input after.
    if (end === 'released') {
      await releaseOf(outId);
    } else if (end === 'finalizedThenReleased') {
      await finalizeOf(outId);
      await releaseOf(outId);
    } else if (end === 'finalized') {
      await finalizeOf(outId);
    } else {
      try {
        const off = await appendAndMove(outId, 16000);
        cleanup.push(() => releasePipelineAudioBuffer(off));
      } catch (e) {
        moveCode = codeOf(e);
      }
    }
    await writer.feed(input);
    await Promise.race([
      pending,
      new Promise<void>((resolve) => {
        timer = setTimeout(resolve, 20000);
      }),
    ]);
  } catch (e) {
    setup = codeOf(e);
  } finally {
    if (timer !== undefined) clearTimeout(timer);
    if (handle && !settled) await handle.stop().catch(() => undefined);
    for (const c of cleanup.reverse()) await c().catch(() => undefined);
  }
  const expectedCode =
    end === 'moved'
      ? 'AUDIO_BUFFER_INVALIDATED'
      : `${writer.module}_BUFFER_NOT_FOUND`;
  const failed = outcome !== undefined && 'code' in outcome ? outcome : null;
  const ok =
    setup === undefined &&
    moveCode === undefined &&
    (end === 'finalized'
      ? outcome !== undefined &&
        'reason' in outcome &&
        outcome.reason === 'outputFinalized'
      : failed !== null &&
        failed.code === expectedCode &&
        failed.userInfo?.bufferId === outId &&
        failed.userInfo?.bufferRole === 'output' &&
        failed.userInfo?.bufferKind === writer.bufferKind);
  return {
    name,
    ok,
    expected:
      end === 'finalized'
        ? 'completed outputFinalized'
        : `${expectedCode} output ${writer.bufferKind}`,
    got: !outcome
      ? setup ?? 'no end'
      : 'reason' in outcome
      ? `completed ${outcome.reason}`
      : `${outcome.code} ${JSON.stringify(outcome.userInfo ?? null)}`,
    moveCode,
  };
}

/** A buffer kind a live starter takes. */
type StarterBufKind = 'audio' | 'text' | 'seg';

/**
 * One buffer role of a starter. Its codes follow from the starter's module (one code per
 * condition: `<MODULE>_BUFFER_NOT_FOUND`, `_BUFFER_KIND_MISMATCH`, `_BUFFER_NOT_RECORDING`,
 * `_SAMPLE_RATE_MISMATCH`); a moved live audio buffer is `AUDIO_BUFFER_INVALIDATED`.
 */
type StarterRole = {
  slot: string;
  kind: StarterBufKind;
  /** The role needs a recording buffer; unset: a finished buffer starts. */
  mustRecord?: boolean;
  /** The role's sample rate is checked: against the model, or against the first (input) role. */
  rate?: 'model' | 'input';
  /** Set for a live audio role that also takes an offline audio buffer (the PCM player). */
  acceptsOffline?: boolean;
  /**
   * An input the running pipeline never reads (TTS's optional segment buffer): its release while
   * the pipeline runs does not end it, so it has no input-gone case.
   */
  notRead?: boolean;
};

/** The engine of a starter's cases. */
type StarterEngine = {
  instanceId: string;
  /** The speaker embedding manager (speaker identification only). */
  managerId?: string;
  /** The model's sample rate when the starter's `rate` is not fixed (TTS). */
  sampleRate?: number;
  destroy: () => Promise<void>;
};

/** A pipeline starter driven straight through the native module (no JS-side checks). */
type CursorStarter = {
  name: string;
  /** The module prefix of its start codes (the C++ start table, LiveStartCodes.h). */
  module: string;
  /** Sample rate of a valid audio buffer (the model's). */
  rate: number;
  roles: StarterRole[];
  /**
   * A model that is not bundled: read from `provider-models/<id>` next to `release-checks/`;
   * only a missing model directory skips the starter's cases.
   */
  providerModel?: string;
  /**
   * Busy policy on the same instance: `reject` (`<MODULE>_PIPELINE_ALREADY_RUNNING`), `replace`
   * (the running pipeline stops, the new one starts), `none` (not checked here).
   */
  busy: 'reject' | 'replace' | 'none';
  /** The engine; its instanceId goes to the native starter. `modelPath` is set for `providerModel`. */
  create: (modelPath: string) => Promise<StarterEngine>;
  start: (
    native: any,
    instanceId: string,
    ids: string[],
    engine: StarterEngine
  ) => Promise<{ pipelineId: string }>;
  stop: (native: any, pipelineId: string) => Promise<void>;
};

/** A well-formed id no buffer ever had. */
const NEVER_ID: Record<StarterBufKind, string> = {
  audio: 'live_00000000-0000-4000-8000-00000000c0de',
  text: 'txt_live_00000000-0000-4000-8000-00000000c0de',
  seg: 'seg_live_00000000-0000-4000-8000-00000000c0de',
};

/** How a buffer of a case is prepared. */
type BufferPrep =
  | 'valid'
  | 'unknown'
  | 'released'
  | 'moved'
  | 'finalized'
  | 'rate'
  | 'offline'
  | 'wrongKind';

function cursorStarters(): CursorStarter[] {
  const src = getBundledModelFileSource;
  const stopStreaming = (native: any, pid: string) =>
    native.stopStreamingPipeline(pid) as Promise<void>;
  return [
    {
      name: 'stt_online',
      module: 'STT',
      busy: 'reject',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true, rate: 'model' },
        { slot: 'textOut', kind: 'text', mustRecord: true },
      ],
      providerModel: 'sherpa-onnx-streaming-zipformer-en-20M-2023-02-17-mobile',
      create: (modelPath) =>
        createStreamingStt({
          modelSource: { kind: 'fs', path: modelPath },
          modelType: 'auto',
          enableEndpoint: false,
        }),
      start: (native, iid, ids) =>
        native.startSttPipeline(iid, ids[0], ids[1], 3200),
      stop: stopStreaming,
    },
    {
      name: 'kws',
      module: 'KWS',
      busy: 'reject',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true, rate: 'model' },
        { slot: 'textOut', kind: 'text', mustRecord: true },
      ],
      create: () =>
        createKws({
          modelSource: src('sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20'),
        }),
      start: (native, iid, ids) =>
        native.startKwsPipeline(iid, ids[0], ids[1], undefined, undefined),
      stop: stopStreaming,
    },
    {
      name: 'vad',
      module: 'VAD',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true, rate: 'model' },
        { slot: 'segmentOut', kind: 'seg', mustRecord: true },
      ],
      create: () => createStreamingVad({ modelSource: src('silero_vad_v5') }),
      start: (native, iid, ids) =>
        native.startVadPipeline(iid, ids[0], ids[1], {}),
      stop: (native, pid) => native.stopVadPipeline(pid) as Promise<void>,
    },
    {
      name: 'diarization_streaming',
      module: 'DIARIZATION',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true, rate: 'model' },
        { slot: 'segmentsOut', kind: 'seg', mustRecord: true },
      ],
      providerModel: 'diar_streaming_sortformer_4spk-v2.1',
      create: (modelPath) =>
        createStreamingDiarization({
          modelSource: { kind: 'fs', path: modelPath },
          modelType: 'sortformer',
        }),
      start: (native, iid, ids) =>
        native.startStreamingDiarizationPipeline(iid, ids[0], ids[1], {}),
      stop: stopStreaming,
    },
    {
      name: 'enhancement_online',
      module: 'ENHANCEMENT',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true, rate: 'model' },
        { slot: 'audioOut', kind: 'audio', mustRecord: true },
      ],
      create: () =>
        createStreamingEnhancement({ modelSource: src('gtcrn_simple') }),
      start: (native, iid, ids) =>
        native.startEnhancementPipeline(iid, ids[0], ids[1]),
      stop: stopStreaming,
    },
    {
      name: 'punctuation_online',
      module: 'PUNCTUATION',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'textIn', kind: 'text', mustRecord: true },
        { slot: 'textOut', kind: 'text', mustRecord: true },
      ],
      providerModel: 'sherpa-onnx-online-punct-en-2024-08-06',
      create: (modelPath) =>
        createStreamingPunctuation({
          modelSource: { kind: 'fs', path: modelPath },
        }),
      start: (native, iid, ids) =>
        native.startStreamingPunctuationPipeline(
          iid,
          ids[0],
          ids[1],
          resolveTextInputNormalization('streaming', undefined)
        ),
      stop: stopStreaming,
    },
    // The segment-driven starters (offline-engine live overloads) read committed segments, no
    // cursor. The attached segmentation engine id is not checked at start; any id does.
    {
      name: 'stt_offline_live',
      module: 'STT',
      busy: 'reject',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true },
        { slot: 'segmentIn', kind: 'seg' },
        { slot: 'textOut', kind: 'text', mustRecord: true },
      ],
      create: () =>
        createStt({
          modelSource: src('sherpa-onnx-whisper-tiny'),
          quantization: 'int8',
        }),
      start: (native, iid, ids) =>
        native.startSttOfflineLivePipeline(iid, ids[0], ids[2], {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: ids[1],
        }),
      stop: stopStreaming,
    },
    {
      name: 'language_id_live',
      module: 'LANGUAGE_ID',
      busy: 'replace',
      rate: 16000,
      roles: segmentStarterRoles(),
      create: () =>
        createLanguageId({ modelSource: src('sherpa-onnx-whisper-tiny') }),
      start: (native, iid, ids) =>
        native.startLanguageIdOfflineLivePipeline(iid, ids[0], ids[2], {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: ids[1],
        }),
      stop: stopStreaming,
    },
    {
      name: 'audio_tagging_live',
      module: 'AUDIO_TAGGING',
      busy: 'replace',
      rate: 16000,
      roles: segmentStarterRoles(),
      create: () =>
        createAudioTagging({
          modelSource: src('sherpa-onnx-ced-mini-audio-tagging-2024-04-19'),
        }),
      start: (native, iid, ids) =>
        native.startAudioTaggingOfflineLivePipeline(iid, ids[0], ids[2], {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: ids[1],
        }),
      stop: stopStreaming,
    },
    {
      name: 'speaker_identification_live',
      module: 'SPEAKER_IDENTIFICATION',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true },
        { slot: 'segmentIn', kind: 'seg' },
        { slot: 'segmentsOut', kind: 'seg', mustRecord: true },
      ],
      create: () =>
        createSpeakerIdentification({
          modelSource: src('nemo_en_titanet_small'),
        }),
      start: (native, iid, ids, engine) =>
        native.startSpeakerIdentificationOfflineLivePipeline(
          iid,
          engine.managerId,
          ids[0],
          ids[2],
          {
            attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
            segmentLiveBufferId: ids[1],
            threshold: 0.5,
          }
        ),
      stop: stopStreaming,
    },
    {
      name: 'enhancement_offline_live',
      module: 'ENHANCEMENT',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true },
        { slot: 'segmentIn', kind: 'seg' },
        { slot: 'audioOut', kind: 'audio', mustRecord: true, rate: 'input' },
      ],
      create: () => createEnhancement({ modelSource: src('gtcrn_simple') }),
      start: (native, iid, ids) =>
        native.startEnhancementOfflineLivePipeline(iid, ids[0], ids[2], {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: ids[1],
        }),
      stop: stopStreaming,
    },
    {
      name: 'separation_live',
      module: 'SEPARATION',
      busy: 'replace',
      rate: 44100,
      roles: [
        { slot: 'audioIn', kind: 'audio', mustRecord: true },
        { slot: 'segmentIn', kind: 'seg' },
        { slot: 'stem0Out', kind: 'audio', mustRecord: true, rate: 'input' },
        { slot: 'stem1Out', kind: 'audio', mustRecord: true, rate: 'input' },
      ],
      create: () =>
        createSeparation({
          modelSource: src('sherpa-onnx-spleeter-2stems-fp16'),
        }),
      start: (native, iid, ids) =>
        native.startSeparationOfflineLivePipeline(
          iid,
          ids[0],
          [ids[2], ids[3]],
          {
            attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
            segmentLiveBufferId: ids[1],
          }
        ),
      stop: stopStreaming,
    },
    {
      name: 'punctuation_offline_live',
      module: 'PUNCTUATION',
      busy: 'replace',
      rate: 16000,
      roles: [
        { slot: 'textIn', kind: 'text', mustRecord: true },
        { slot: 'segmentIn', kind: 'seg' },
        { slot: 'textOut', kind: 'text', mustRecord: true },
      ],
      providerModel:
        'sherpa-onnx-punct-ct-transformer-zh-en-vocab272727-2024-04-12-int8',
      create: (modelPath) =>
        createPunctuation({ modelSource: { kind: 'fs', path: modelPath } }),
      start: (native, iid, ids) =>
        native.startPunctuationOfflineLivePipeline(iid, ids[0], ids[2], {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: ids[1],
        }),
      stop: stopStreaming,
    },
    // The TTS live writer: text in and audio out must record, the audio out runs at the model's
    // rate; the segment buffer is optional.
    {
      name: 'tts_live',
      module: 'TTS',
      busy: 'reject',
      rate: 16000,
      roles: [
        { slot: 'textIn', kind: 'text', mustRecord: true },
        { slot: 'segmentIn', kind: 'seg', notRead: true },
        { slot: 'audioOut', kind: 'audio', mustRecord: true, rate: 'model' },
      ],
      create: async () => {
        const tts = await createTts({
          modelSource: src('vits-piper-en_US-lessac-low'),
          modelType: 'vits',
        });
        const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
        const sampleRate: number = await native.getTtsSampleRate(
          tts.instanceId
        );
        return {
          instanceId: tts.instanceId,
          sampleRate,
          destroy: () => tts.destroy(),
        };
      },
      start: (native, iid, ids) =>
        native.startTtsOfflineLivePipeline(iid, ids[0], ids[2], {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: ids[1],
        }),
      stop: stopStreaming,
    },
    // The PCM player takes a live or an offline buffer in any state; a live one gets a cursor.
    {
      name: 'pcm_player',
      module: 'PCM_PLAYER',
      busy: 'none',
      rate: 16000,
      roles: [{ slot: 'audioIn', kind: 'audio', acceptsOffline: true }],
      create: async () => ({ instanceId: '', destroy: async () => {} }),
      start: async (native, _iid, ids) => {
        await native.createPcmPlayer(
          CONTRACT_PCM_PLAYER_ID,
          ids[0],
          0,
          -1,
          false
        );
        return { pipelineId: CONTRACT_PCM_PLAYER_ID };
      },
      stop: (native, pid) => native.destroyPcmPlayer(pid) as Promise<void>,
    },
  ];
}

/** Segmentation engine id of the segment-driven contract rows (not checked at start). */
const CONTRACT_SEG_ENGINE_ID = 'seg_engine_live_start_contract';
/** Player id of the PCM contract row. */
const CONTRACT_PCM_PLAYER_ID = 'pcm_live_start_contract';

/**
 * Audio in, segment in and text out of an offline-engine live overload (language ID, audio
 * tagging): the audio in and the text out must record.
 */
function segmentStarterRoles(): StarterRole[] {
  return [
    { slot: 'audioIn', kind: 'audio', mustRecord: true },
    { slot: 'segmentIn', kind: 'seg' },
    { slot: 'textOut', kind: 'text', mustRecord: true },
  ];
}

/** The start codes of a module (one per condition, LiveStartCodes.h). */
function startCodes(module: string) {
  return {
    notFound: `${module}_BUFFER_NOT_FOUND`,
    kindMismatch: `${module}_BUFFER_KIND_MISMATCH`,
    notRecording: `${module}_BUFFER_NOT_RECORDING`,
    rate: `${module}_SAMPLE_RATE_MISMATCH`,
    busy: `${module}_PIPELINE_ALREADY_RUNNING`,
  };
}

/**
 * The start contract of every pipeline starter (the module registry test keeps this table in
 * step with the native start tables and NativeSherpaOnnx.ts), driven through the native module
 * so no JS-side check answers first. Per buffer role: an unknown, a released, a moved (live
 * audio), a finalized (rejected where the role must record, else it starts), a wrong-kind (an id
 * of another buffer kind), an offline (PCM) and (where the role's rate is checked) a wrong-rate
 * buffer answer the module code; the rejection names the buffer in `userInfo`. Per starter: two
 * failures at once answer the first buffer's (precedence), a failed start leaves no cursor on the
 * input, the busy policy (a second start is refused or replaces the first), an input released or
 * moved while the pipeline runs (inputGoneCases) and a valid start.
 */
async function cursorStarterContractChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  for (const starter of cursorStarters()) {
    let engine: Awaited<ReturnType<CursorStarter['create']>> | undefined;
    const codes = startCodes(starter.module);
    try {
      const modelPath = starter.providerModel
        ? `${baseDir()}/../provider-models/${starter.providerModel}`
        : '';
      if (
        starter.providerModel &&
        !(await exists(modelPath).catch(() => false))
      ) {
        cases.push(
          skippedCase(
            `live_start_${starter.name}`,
            `model not on the device (${starter.providerModel})`
          )
        );
        continue;
      }
      try {
        engine = await starter.create(modelPath);
      } catch (e) {
        cases.push({
          name: `live_start_${starter.name}_setup`,
          ok: false,
          code: codeOf(e),
          message: e instanceof Error ? e.message : String(e),
        });
        continue;
      }
      const iid = engine.instanceId;
      const startedEngine = engine;
      const rate = engine.sampleRate ?? starter.rate;
      const run = async (
        preps: BufferPrep[],
        after?: (ids: string[]) => Promise<CaseResult | null>
      ): Promise<{
        code: string;
        ids: string[];
        userInfo: Record<string, unknown> | undefined;
        extra: CaseResult | null;
      }> => {
        const cleanup: Array<() => Promise<unknown>> = [];
        let code = 'resolved';
        let userInfo: Record<string, unknown> | undefined;
        let extra: CaseResult | null = null;
        const ids: string[] = [];
        try {
          for (let i = 0; i < starter.roles.length; i++) {
            ids.push(
              await prepareStarterBuffer(
                starter.roles[i]!.kind,
                preps[i]!,
                rate,
                cleanup
              )
            );
          }
          try {
            const started = await starter.start(
              native,
              iid,
              ids,
              startedEngine
            );
            await starter
              .stop(native, started.pipelineId)
              .catch(() => undefined);
          } catch (e) {
            code = codeOf(e);
            userInfo = (e as { userInfo?: Record<string, unknown> })?.userInfo;
          }
          if (after) extra = await after(ids);
        } finally {
          for (const c of cleanup.reverse()) await c().catch(() => undefined);
        }
        return { code, ids, userInfo, extra };
      };
      const valid = (): BufferPrep[] => starter.roles.map(() => 'valid');
      const roleOf = (r: number) =>
        r === 0 || starter.roles[r]!.slot.endsWith('In') ? 'input' : 'output';
      for (let r = 0; r < starter.roles.length; r++) {
        const role = starter.roles[r]!;
        const expectations: Array<[BufferPrep, string]> = [
          ['unknown', codes.notFound],
          ['released', codes.notFound],
          // A role whose state is not checked starts on a finished buffer.
          ['finalized', role.mustRecord ? codes.notRecording : 'resolved'],
          ['wrongKind', codes.kindMismatch],
        ];
        if (role.kind === 'audio') {
          expectations.push(['moved', 'AUDIO_BUFFER_INVALIDATED']);
        }
        if (role.acceptsOffline) expectations.push(['offline', 'resolved']);
        if (role.rate) expectations.push(['rate', codes.rate]);
        for (const [prep, expected] of expectations) {
          const preps = valid();
          preps[r] = prep;
          const { code, ids, userInfo } = await run(preps);
          // Every rejection by the shared check names the failing buffer; only the prefix
          // argument checks (VAD and diarization for both roles, separation for audio in and
          // the stems) answer before it and name none.
          const prefixChecked =
            prep === 'wrongKind' &&
            (starter.name === 'vad' ||
              starter.name === 'diarization_streaming' ||
              (starter.name === 'separation_live' &&
                role.slot !== 'segmentIn'));
          const named =
            code === 'resolved' ||
            prefixChecked ||
            (userInfo?.bufferRole !== undefined &&
              userInfo.bufferId === ids[r] &&
              userInfo.bufferRole === roleOf(r));
          cases.push({
            name: `live_start_${starter.name}_${role.slot}_${prep}`,
            ok: code === expected && named,
            expected,
            got: code,
            bufferRole: userInfo?.bufferRole as string | undefined,
          });
        }
      }
      // Two failures at once: the first buffer in spec order answers (inputs first).
      if (starter.roles.length > 1 && starter.roles[0]!.mustRecord) {
        const preps = valid();
        preps[0] = 'finalized';
        preps[preps.length - 1] = 'unknown';
        const { code } = await run(preps);
        cases.push({
          name: `live_start_${starter.name}_precedence_first_buffer_first`,
          ok: code === codes.notRecording,
          expected: codes.notRecording,
          got: code,
        });
      }
      // The last role fails after the first one (the input) was checked and its cursor opened:
      // the failed start must leave no cursor behind, so the input still moves.
      const first = starter.roles[0]!;
      if (first.kind === 'audio' && starter.roles.length > 1) {
        const preps = valid();
        preps[preps.length - 1] = 'unknown';
        const { code, extra } = await run(preps, async (ids) => {
          try {
            const off = await appendAndMove(ids[0]!, rate);
            await releasePipelineAudioBuffer(off).catch(() => undefined);
            return { name: '', ok: true };
          } catch (e) {
            return { name: '', ok: false, moveCode: codeOf(e) };
          }
        });
        cases.push({
          name: `live_start_${starter.name}_failed_start_leaves_no_input_cursor`,
          ok: code === codes.notFound && extra?.ok === true,
          got: code,
          moveCode: extra?.moveCode,
        });
      }
      if (starter.busy !== 'none') {
        cases.push(
          await busyCase(starter, native, iid, rate, startedEngine, codes.busy)
        );
      }
      cases.push(
        ...(await inputGoneCases(starter, native, iid, rate, startedEngine))
      );
      const { code } = await run(valid());
      cases.push({
        name: `live_start_${starter.name}_valid_resolves`,
        ok: code === 'resolved',
        got: code,
      });
    } catch (e) {
      cases.push({
        name: `live_start_${starter.name}_error`,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  }
  return cases;
}

/**
 * A second start on the same instance, after its buffers were checked: `reject` answers
 * `<MODULE>_PIPELINE_ALREADY_RUNNING` and gives the second input's cursor back (it still moves);
 * `replace` starts, the first pipeline is no longer running and its `completed` resolved with
 * reason `stopped`.
 */
async function busyCase(
  starter: CursorStarter,
  native: any,
  iid: string,
  rate: number,
  engine: StarterEngine,
  busyCode: string
): Promise<CaseResult> {
  const cleanup: Array<() => Promise<unknown>> = [];
  let code = 'resolved';
  let moveCode: string | undefined;
  let firstRunning: unknown;
  let firstPid: string | undefined;
  let secondPid: string | undefined;
  let firstReason: string | undefined;
  // The completion event of the first pipeline (reason), recorded from its start on.
  const completions = new Map<string, string>();
  const subscription = new NativeEventEmitter(
    NativeModules.SherpaOnnx as any
  ).addListener('streamingPipelineCompleted', (event: any) => {
    if (typeof event?.pipelineId === 'string') {
      completions.set(event.pipelineId, String(event.reason));
    }
  });
  try {
    const firstIds: string[] = [];
    const secondIds: string[] = [];
    for (const role of starter.roles) {
      firstIds.push(
        await prepareStarterBuffer(role.kind, 'valid', rate, cleanup)
      );
      secondIds.push(
        await prepareStarterBuffer(role.kind, 'valid', rate, cleanup)
      );
    }
    firstPid = (await starter.start(native, iid, firstIds, engine)).pipelineId;
    try {
      secondPid = (await starter.start(native, iid, secondIds, engine))
        .pipelineId;
    } catch (e) {
      code = codeOf(e);
    }
    if (starter.busy === 'reject' && starter.roles[0]!.kind === 'audio') {
      try {
        const off = await appendAndMove(secondIds[0]!, rate);
        await releasePipelineAudioBuffer(off).catch(() => undefined);
      } catch (e) {
        moveCode = codeOf(e);
      }
    }
    if (starter.busy === 'replace') {
      try {
        const status = await native.getStreamingPipelineStatus(firstPid);
        firstRunning = status?.isRunning;
      } catch (e) {
        firstRunning = codeOf(e);
      }
      // The replaced pipeline reports its end as stopped (the event can trail the new start).
      for (let i = 0; i < 50 && firstPid && !completions.has(firstPid); i++) {
        await new Promise<void>((resolve) => setTimeout(resolve, 100));
      }
      firstReason = firstPid ? completions.get(firstPid) : undefined;
    }
  } catch (e) {
    code = `setup:${codeOf(e)}`;
  } finally {
    subscription.remove();
    for (const pid of [secondPid, firstPid]) {
      if (pid) await starter.stop(native, pid).catch(() => undefined);
    }
    for (const c of cleanup.reverse()) await c().catch(() => undefined);
  }
  if (starter.busy === 'reject') {
    return {
      name: `live_start_${starter.name}_second_start_refused_and_releases_its_cursor`,
      ok: code === busyCode && moveCode === undefined,
      expected: busyCode,
      got: code,
      moveCode,
    };
  }
  return {
    name: `live_start_${starter.name}_second_start_replaces_the_first`,
    ok:
      code === 'resolved' && firstRunning !== true && firstReason === 'stopped',
    got: code,
    firstRunning: String(firstRunning),
    firstReason,
  };
}

/** The code a running pipeline fails with when its live input of a kind goes away. */
const INPUT_GONE_CODE: Record<StarterBufKind, string> = {
  audio: 'AUDIO_BUFFER_INVALIDATED',
  text: 'TEXT_BUFFER_NOT_FOUND',
  seg: 'SEGMENT_BUFFER_NOT_FOUND',
};

/**
 * The input of a running pipeline goes away (cursor workers and segment-driven pipelines alike;
 * not the PCM player, which has its own contract): per input role, a release while it records
 * ends the pipeline within a bounded wait, `completed` with reason `error` and the input's gone
 * code (`AUDIO_BUFFER_INVALIDATED`, `TEXT_BUFFER_NOT_FOUND`, `SEGMENT_BUFFER_NOT_FOUND`); a live
 * audio input that is finalized and then moved into an offline buffer is read to its end and the
 * pipeline completes (a cursor worker refuses the move with `AUDIO_TRANSFER_CURSORS_ACTIVE` until
 * it is done, then the move goes through). Never a pipeline that waits for a gone input.
 */
async function inputGoneCases(
  starter: CursorStarter,
  native: any,
  iid: string,
  rate: number,
  engine: StarterEngine
): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  for (let r = 0; r < starter.roles.length; r++) {
    const role = starter.roles[r]!;
    if (!role.slot.endsWith('In') || role.notRead || role.acceptsOffline) {
      continue;
    }
    const hows: Array<'released' | 'moved'> =
      role.kind === 'audio' ? ['released', 'moved'] : ['released'];
    for (const how of hows) {
      cases.push(
        await inputGoneCase(starter, native, iid, rate, engine, r, how)
      );
    }
  }
  return cases;
}

async function inputGoneCase(
  starter: CursorStarter,
  native: any,
  iid: string,
  rate: number,
  engine: StarterEngine,
  r: number,
  how: 'released' | 'moved'
): Promise<CaseResult> {
  const role = starter.roles[r]!;
  const cleanup: Array<() => Promise<unknown>> = [];
  const completions = new Map<
    string,
    { reason: string; errorCode: string | undefined }
  >();
  const subscription = new NativeEventEmitter(
    NativeModules.SherpaOnnx as any
  ).addListener('streamingPipelineCompleted', (event: any) => {
    if (typeof event?.pipelineId === 'string') {
      completions.set(event.pipelineId, {
        reason: String(event.reason),
        errorCode:
          typeof event.errorCode === 'string' ? event.errorCode : undefined,
      });
    }
  });
  let pid: string | undefined;
  let setup: string | undefined;
  let moveCode: string | undefined;
  let moveAfterEnd: string | undefined;
  let waitedMs = 0;
  try {
    const ids: string[] = [];
    for (const each of starter.roles) {
      ids.push(await prepareStarterBuffer(each.kind, 'valid', rate, cleanup));
    }
    pid = (await starter.start(native, iid, ids, engine)).pipelineId;
    // The worker reads what there is and waits for more.
    await sleep(200);
    const id = ids[r]!;
    if (how === 'released') {
      if (role.kind === 'audio') await releasePipelineAudioBuffer(id);
      else if (role.kind === 'text') await releasePipelineTextBuffer(id);
      else await releasePipelineSegmentBuffer(id);
    } else {
      appendSamplesToLiveAudioBuffer(id, new Float32Array(rate / 10), rate);
      await finalizeLiveAudioBuffer(id);
      try {
        const off = await createOfflineAudioBufferFromLive(id, {
          mode: 'fullIfSpooled',
        });
        cleanup.push(() => releasePipelineAudioBuffer(off));
      } catch (e) {
        moveCode = codeOf(e);
      }
    }
    // Bounded: a pipeline that waited for a gone input would never report its end.
    const started = Date.now();
    for (let i = 0; i < 50 && !completions.has(pid); i++) await sleep(100);
    waitedMs = Date.now() - started;
    if (how === 'moved' && moveCode !== undefined && completions.has(pid)) {
      // Refused while the worker still read it: once the pipeline ended the move goes through.
      try {
        const off = await createOfflineAudioBufferFromLive(id, {
          mode: 'fullIfSpooled',
        });
        cleanup.push(() => releasePipelineAudioBuffer(off));
        moveAfterEnd = 'resolved';
      } catch (e) {
        moveAfterEnd = codeOf(e);
      }
    }
  } catch (e) {
    setup = codeOf(e);
  } finally {
    subscription.remove();
    if (pid && !completions.has(pid)) {
      await starter.stop(native, pid).catch(() => undefined);
    }
    for (const c of cleanup.reverse()) await c().catch(() => undefined);
  }
  const done = pid ? completions.get(pid) : undefined;
  const ok =
    how === 'released'
      ? setup === undefined &&
        done?.reason === 'error' &&
        done.errorCode === INPUT_GONE_CODE[role.kind]
      : setup === undefined &&
        done?.reason === 'completed' &&
        (moveCode === undefined ||
          (moveCode === 'AUDIO_TRANSFER_CURSORS_ACTIVE' &&
            moveAfterEnd === 'resolved'));
  return {
    name: `live_input_${starter.name}_${role.slot}_${how}_while_running_ends_the_pipeline`,
    ok,
    expected:
      how === 'released'
        ? `error ${INPUT_GONE_CODE[role.kind]}`
        : 'completed (move refused until then or done)',
    got: done
      ? `${done.reason} ${done.errorCode ?? ''}`.trim()
      : setup ?? 'no end',
    waitedMs,
    moveCode,
    moveAfterEnd,
  };
}

/** A buffer of one case; `cleanup` gets what releases it. Returns the id to start with. */
async function prepareStarterBuffer(
  kind: StarterBufKind,
  prep: BufferPrep,
  rate: number,
  cleanup: Array<() => Promise<unknown>>
): Promise<string> {
  if (prep === 'unknown') return NEVER_ID[kind];
  if (prep === 'wrongKind') {
    // An existing buffer of another kind: audio -> text, text -> segment, segment -> audio.
    const other: StarterBufKind =
      kind === 'audio' ? 'text' : kind === 'text' ? 'seg' : 'audio';
    return prepareStarterBuffer(other, 'valid', rate, cleanup);
  }
  if (kind === 'audio') {
    const live = await createEmptyLiveAudioBuffer({
      // A rate the model does not have.
      sampleRate: prep === 'rate' ? (rate === 8000 ? 16000 : 8000) : rate,
      ringMs: 1000,
    });
    if (prep === 'released') {
      await releasePipelineAudioBuffer(live);
      return live.bufferId;
    }
    cleanup.push(() => releasePipelineAudioBuffer(live));
    if (prep === 'finalized') {
      appendSamplesToLiveAudioBuffer(live, new Float32Array(rate / 10), rate);
      await finalizeLiveAudioBuffer(live);
    }
    if (prep === 'moved') {
      const off = await appendAndMove(live.bufferId, rate);
      cleanup.push(() => releasePipelineAudioBuffer(off));
    }
    if (prep === 'offline') {
      const off = await appendAndMove(live.bufferId, rate);
      cleanup.push(() => releasePipelineAudioBuffer(off));
      return off.bufferId;
    }
    return live.bufferId;
  }
  if (kind === 'text') {
    const live = await createEmptyLiveTextBuffer();
    if (prep === 'released') {
      await releasePipelineTextBuffer(live);
      return live.bufferId;
    }
    cleanup.push(() => releasePipelineTextBuffer(live));
    if (prep === 'finalized') await finalizeLiveTextBuffer(live);
    return live.bufferId;
  }
  const live = await createEmptyLiveSegmentBuffer();
  if (prep === 'released') {
    await releasePipelineSegmentBuffer(live);
    return live.bufferId;
  }
  cleanup.push(() => releasePipelineSegmentBuffer(live));
  if (prep === 'finalized') await finalizeLiveSegmentBuffer(live);
  return live.bufferId;
}

/** Appends 0.1 s, finalizes and moves the live audio id into an offline buffer. */
async function appendAndMove(
  liveId: string,
  rate: number
): Promise<OfflineAudioBufferRef> {
  const info = await getPipelineAudioBufferInfo(liveId);
  if (info.kind === 'livePcmBuffer' && info.state === 'recording') {
    appendSamplesToLiveAudioBuffer(liveId, new Float32Array(rate / 10), rate);
    await finalizeLiveAudioBuffer(liveId);
  }
  return createOfflineAudioBufferFromLive(liveId, { mode: 'fullIfSpooled' });
}

/**
 * The caller's spool file of a recording: the offline buffer made from it maps the file
 * instead of copying it once it is large enough, so each recording here is 300 s at 16 kHz,
 * generated and fed from code (no microphone, no playback). Recording to the same path again
 * and saving the buffer to its own path replace the file with a new one (the buffer keeps
 * reading the old one); a save that fails its checks leaves the file alone; a raw write into
 * the file from outside the SDK rejects the buffer's reads with `AUDIO_BUFFER_SOURCE_MODIFIED`.
 * Where the device copies the recording instead of mapping it, the cases are skipped.
 */
async function audioCallerSpoolChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const path = `${baseDir()}/caller-spool.wav`;
  const rate = 16000;
  const seconds = 300;
  // One constant value, far longer than the 1 s ring: the move reads the spool.
  const record = async (value: number) => {
    const live = await createEmptyLiveAudioBuffer({
      sampleRate: rate,
      ringMs: 1000,
      retention: { mode: 'path', path },
    });
    const chunk = new Float32Array(rate).fill(value);
    for (let i = 0; i < seconds; i++) {
      appendSamplesToLiveAudioBuffer(live, chunk, rate);
    }
    await finalizeLiveAudioBuffer(live);
    return createOfflineAudioBufferFromLive(live, { mode: 'fullIfSpooled' });
  };
  const reads = (buffer: OfflineAudioBufferRef, value: number) => {
    const part = getOfflineAudioBufferSamplesSlice(buffer, 1000, 100);
    return part.length === 100 && part.every((v) => v === value);
  };
  const release = (buffer: OfflineAudioBufferRef) =>
    releasePipelineAudioBuffer(buffer).catch(() => undefined);
  const sizeOf = async () => (await stat(path)).size;

  try {
    const first = await record(0.25);
    if (first.info.storageKind !== 'mmap') {
      const reason = `the ${seconds} s recording was copied (storageKind ${first.info.storageKind}), not mapped`;
      for (const name of [
        'audio_spool_rerecord_same_path_keeps_both_buffers',
        'audio_spool_save_to_own_path_keeps_the_buffer',
        'audio_spool_failed_save_keeps_the_file',
        'audio_spool_external_write_is_detected',
      ]) {
        cases.push(skippedCase(name, reason));
      }
      await release(first);
      return cases;
    }
    const second = await record(0.5); // the same path while `first` lives
    cases.push({
      name: 'audio_spool_rerecord_same_path_keeps_both_buffers',
      ok:
        second.info.storageKind === 'mmap' &&
        reads(first, 0.25) &&
        reads(second, 0.5) &&
        (await exists(path)),
      storageKind: second.info.storageKind,
    });
    await release(first);
    await release(second);

    const own = await record(0.25);
    let saveCode = 'saved';
    try {
      await saveAudioAsFile(own, { kind: 'fs', path }, 'wav');
    } catch (e) {
      saveCode = codeOf(e);
    }
    cases.push({
      name: 'audio_spool_save_to_own_path_keeps_the_buffer',
      ok:
        own.info.storageKind === 'mmap' &&
        saveCode === 'saved' &&
        reads(own, 0.25) &&
        (await exists(path)),
      saveCode,
    });
    await release(own);

    // A save that fails its checks must not touch the file that is already at the destination:
    // the spool that `gone` still maps (its buffer stays alive). Two failing sources are
    // saved to that path: a live buffer that is not finalized, and a buffer that was released.
    const kept = await record(0.25);
    const gone = await record(0.75);
    const sizeBefore = await sizeOf();
    const unfinished = await createEmptyLiveAudioBuffer({
      sampleRate: rate,
      ringMs: 1000,
    });
    const released = await createEmptyLiveAudioBuffer({
      sampleRate: rate,
      ringMs: 1000,
    });
    appendSamplesToLiveAudioBuffer(released, new Float32Array(rate), rate);
    await finalizeLiveAudioBuffer(released);
    await releasePipelineAudioBuffer(released);
    const failedCodes: string[] = [];
    for (const source of [unfinished, released]) {
      try {
        await saveAudioAsFile(source, { kind: 'fs', path }, 'wav');
        failedCodes.push('saved');
      } catch (e) {
        failedCodes.push(codeOf(e));
      }
    }
    await releasePipelineAudioBuffer(unfinished).catch(() => undefined);
    cases.push({
      name: 'audio_spool_failed_save_keeps_the_file',
      ok:
        failedCodes.every((code) => code !== 'saved') &&
        (await exists(path)) &&
        (await sizeOf()) === sizeBefore &&
        reads(gone, 0.75) &&
        reads(kept, 0.25),
      failedCodes: failedCodes.join(','),
    });
    await release(gone);
    await release(kept);

    // A raw write into the file, not through the SDK: react-native-fs appends through a
    // file handle on the same inode, so the size changes.
    const edited = await record(0.25);
    await appendFile(path, 'changed from outside', 'utf8');
    let outcome = 'not rejected';
    try {
      outcome = reads(edited, 0.25) ? 'intact' : 'wrong samples';
    } catch (e) {
      outcome = codeOf(e);
    }
    cases.push({
      name: 'audio_spool_external_write_is_detected',
      ok: outcome === 'AUDIO_BUFFER_SOURCE_MODIFIED',
      outcome,
    });
    await release(edited);
  } catch (e) {
    cases.push({
      name: 'audio_spool_caller_path_checks',
      ok: false,
      error: codeOf(e),
    });
  }
  return cases;
}

/**
 * Moving a live recording to another rate invalidates the live id: it rejects with
 * `AUDIO_BUFFER_INVALIDATED`, releasing it resolves, and it is still invalidated after.
 */
async function audioMoveResampleChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const live = await createEmptyLiveAudioBuffer({
    sampleRate: 48000,
    ringMs: 1000,
    retention: { mode: 'maxDuration', maxMs: 60000 },
  });
  // 1.5 s at 48 kHz, longer than the 1 s ring: the move reads the spool.
  const chunk = 4800;
  for (let at = 0; at < 72000; at += chunk) {
    const pcm = new Float32Array(chunk);
    for (let i = 0; i < chunk; i++) pcm[i] = Math.sin((at + i) / 50) * 0.5;
    appendSamplesToLiveAudioBuffer(live, pcm, 48000);
  }
  await finalizeLiveAudioBuffer(live);
  const moved = await createOfflineAudioBufferFromLive(live, {
    mode: 'fullIfSpooled',
    targetSampleRateHz: 16000,
  });
  const infoCode = async () => {
    try {
      await getPipelineAudioBufferInfo(live);
      return 'resolved';
    } catch (e) {
      return codeOf(e);
    }
  };
  const afterMove = await infoCode();
  let released = true;
  await releasePipelineAudioBuffer(live).catch(() => {
    released = false;
  });
  const afterRelease = await infoCode();
  await releasePipelineAudioBuffer(moved).catch(() => undefined);
  cases.push({
    name: 'audio_move_resampled_gives_the_new_rate',
    ok: moved.info.sampleRate === 16000 && moved.info.numSamples === 24000,
    sampleRate: moved.info.sampleRate,
    numSamples: moved.info.numSamples,
  });
  cases.push({
    name: 'audio_move_invalidates_live_until_after_release',
    ok:
      afterMove === 'AUDIO_BUFFER_INVALIDATED' &&
      released &&
      afterRelease === 'AUDIO_BUFFER_INVALIDATED',
    afterMove,
    released,
    afterRelease,
  });
  return cases;
}

/** A paused PCM player keeps reporting the position it was paused at. */
async function pcmPauseChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const live = await createEmptyLiveAudioBuffer({
    sampleRate: 16000,
    ringMs: 1000,
    retention: { mode: 'maxDuration', maxMs: 60000 },
  });
  // 30 s of silence in 1 s chunks.
  for (let i = 0; i < 30; i++) {
    appendSamplesToLiveAudioBuffer(live, new Float32Array(16000), 16000);
  }
  await finalizeLiveAudioBuffer(live);
  const buffer = await createOfflineAudioBufferFromLive(live, {
    mode: 'fullIfSpooled',
  });
  const player = await createPcmPlayer(buffer, { volume: 0 });
  const ms = (us: number) => Math.round(us / 1000);
  try {
    await sleep(1500);
    await player.pause();
    const a = await player.getStatus();
    await sleep(700);
    const b = await player.getStatus();
    cases.push({
      name: 'pcm_pause_keeps_position',
      ok:
        a.state === 'paused' &&
        a.positionUs > 800_000 &&
        Math.abs(b.positionUs - a.positionUs) < 5000,
      afterPauseMs: ms(a.positionUs),
      laterMs: ms(b.positionUs),
    });
    await player.resume();
    await sleep(700);
    const c = await player.getStatus();
    cases.push({
      name: 'pcm_resume_continues_from_pause',
      ok: c.state === 'playing' && c.positionUs > b.positionUs + 400_000,
      resumedMs: ms(c.positionUs),
    });
    await player.seekTo(12_000_000);
    await sleep(500);
    await player.pause();
    const d = await player.getStatus();
    cases.push({
      name: 'pcm_pause_after_seek_keeps_position',
      ok: d.positionUs > 12_200_000 && d.positionUs < 14_000_000,
      pausedMs: ms(d.positionUs),
    });
    await player.seekTo(5_000_000);
    const e = await player.getStatus();
    await sleep(300);
    const f = await player.getStatus();
    cases.push({
      name: 'pcm_seek_while_paused_reports_target',
      ok:
        e.state === 'paused' &&
        Math.abs(e.positionUs - 5_000_000) < 20000 &&
        Math.abs(f.positionUs - 5_000_000) < 20000,
      afterSeekMs: ms(e.positionUs),
      laterMs: ms(f.positionUs),
    });
    await player.resume();
    await sleep(500);
    const g = await player.getStatus();
    cases.push({
      name: 'pcm_resume_after_paused_seek_plays_from_target',
      ok: g.positionUs > 5_300_000 && g.positionUs < 7_000_000,
      resumedMs: ms(g.positionUs),
    });
  } finally {
    await player.destroy().catch(() => undefined);
    await releasePipelineAudioBuffer(buffer).catch(() => undefined);
    await releasePipelineAudioBuffer(live).catch(() => undefined);
  }
  return cases;
}

/**
 * A live buffer that goes away under a reader (P6), both platforms:
 * - a finished recording is played to its end although its id is released right after the
 *   player started (the player holds the samples);
 * - a recording released while it still records ends the player with AUDIO_BUFFER_INVALIDATED;
 * - a buffer fed by a file ingest (blocked behind the player's cursor) that is released: the
 *   player ends with AUDIO_BUFFER_INVALIDATED and the ingest stops feeding it (its `done`
 *   settles), without a microphone.
 */
async function pcmLiveReleaseChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const waitFor = async (cond: () => boolean, maxMs: number) => {
    for (let t = 0; t < maxMs && !cond(); t += 50) await sleep(50);
    return cond();
  };
  type Player = Awaited<ReturnType<typeof createPcmPlayer>>;
  // The code the failed player answers with (getStatus rejects until destroy()), else null.
  const failureCode = async (player: Player, maxMs: number) => {
    for (let t = 0; t < maxMs; t += 50) {
      try {
        await player.getStatus();
      } catch (e) {
        return (e as { code?: string }).code ?? 'NO_CODE';
      }
      await sleep(50);
    }
    return null;
  };

  {
    const live = await createEmptyLiveAudioBuffer({ sampleRate: 16000 });
    appendSamplesToLiveAudioBuffer(live, new Float32Array(16000 * 2), 16000);
    await finalizeLiveAudioBuffer(live);
    let ended = false;
    const player = await createPcmPlayer(live, {
      volume: 0,
      onEnded: () => {
        ended = true;
      },
    });
    try {
      await releasePipelineAudioBuffer(live);
      const done = await waitFor(() => ended, 8000);
      const code = await failureCode(player, 100);
      cases.push({
        name: 'pcm_finished_then_released_plays_to_end',
        ok: done && code === null,
        ended: done,
        failure: code,
      });
    } finally {
      await player.destroy().catch(() => undefined);
    }
  }

  {
    const live = await createEmptyLiveAudioBuffer({ sampleRate: 16000 });
    appendSamplesToLiveAudioBuffer(live, new Float32Array(16000), 16000);
    const player = await createPcmPlayer(live, { volume: 0 });
    try {
      await sleep(200);
      await releasePipelineAudioBuffer(live);
      const code = await failureCode(player, 3000);
      cases.push({
        name: 'pcm_released_while_recording_fails_invalidated',
        ok: code === 'AUDIO_BUFFER_INVALIDATED',
        code,
      });
    } finally {
      await player.destroy().catch(() => undefined);
    }
  }

  {
    const live = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 500,
    });
    // The player's cursor first, so the ingest blocks behind it (the ring is clamped to its 1 s minimum, so ringMs 500 gives 1 s). The source is
    // the ~57 s four-speaker wav, far longer than the ring, so the ingest cannot finish before
    // the player has consumed most of it.
    const player = await createPcmPlayer(live, { volume: 0 });
    let ingestSettled = false;
    let ingestProgress = 0;
    const ingest = await ingestFileToLiveAudioBuffer(
      live,
      fileSourceFromBundledPath(TEST_AUDIO_FILES.FOUR_SPEAKERS_ZH),
      {
        backpressure: 'block',
        onProgress: (event) => {
          ingestProgress = event.framesDecoded;
        },
      }
    );
    ingest.done.then(
      () => {
        ingestSettled = true;
      },
      () => {
        ingestSettled = true;
      }
    );
    try {
      // Release only while the ingest provably runs: it has reported progress and not settled.
      await waitFor(() => ingestProgress > 0 || ingestSettled, 3000);
      await sleep(300);
      if (ingestSettled) {
        // With backpressure 'block' the ingest cannot get more than the ring ahead of the
        // player, so a ~57 s file cannot be done after a few hundred ms: it ignored the backpressure.
        await releasePipelineAudioBuffer(live).catch(() => undefined);
        cases.push({
          name: 'ingest_fed_buffer_released_ends_player_and_ingest',
          ok: false,
          why: 'the ingest finished before the release (backpressure block not honoured)',
          ingestProgress,
        });
        return cases;
      }
      await releasePipelineAudioBuffer(live);
      const code = await failureCode(player, 3000);
      const stopped = await waitFor(() => ingestSettled, 3000);
      cases.push({
        name: 'ingest_fed_buffer_released_ends_player_and_ingest',
        // The ingest was still running behind the player when the id went (checked above).
        ok: code === 'AUDIO_BUFFER_INVALIDATED' && stopped,
        code,
        ingestStopped: stopped,
      });
    } finally {
      ingest.cancel();
      await player.destroy().catch(() => undefined);
    }
  }
  return cases;
}

/**
 * `restart()` plays from the start whatever the state was: after the end, while playing and
 * while paused. Short silent buffers with volume 0.
 */
async function pcmRestartChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const ms = (us: number) => Math.round(us / 1000);
  const make = async (seconds: number) => {
    const live = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 1000,
      retention: { mode: 'maxDuration', maxMs: 60000 },
    });
    for (let i = 0; i < seconds; i++) {
      appendSamplesToLiveAudioBuffer(live, new Float32Array(16000), 16000);
    }
    await finalizeLiveAudioBuffer(live);
    const buffer = await createOfflineAudioBufferFromLive(live, {
      mode: 'fullIfSpooled',
    });
    return { live, buffer };
  };
  const waitFor = async (cond: () => boolean, maxMs: number) => {
    for (let t = 0; t < maxMs && !cond(); t += 50) await sleep(50);
    return cond();
  };
  type BufRef = Parameters<typeof releasePipelineAudioBuffer>[0];
  const free = async (live: BufRef, buffer: BufRef) => {
    await releasePipelineAudioBuffer(buffer).catch(() => undefined);
    await releasePipelineAudioBuffer(live).catch(() => undefined);
  };

  // After the end: the status says ended, restart() plays from 0 and ends again.
  {
    const { live, buffer } = await make(2);
    let ended = 0;
    const player = await createPcmPlayer(buffer, {
      volume: 0,
      onEnded: () => {
        ended += 1;
      },
    });
    try {
      const first = await waitFor(() => ended >= 1, 6000);
      const a = await player.getStatus();
      await player.restart();
      await sleep(400);
      const b = await player.getStatus();
      const second = await waitFor(() => ended >= 2, 6000);
      const c = await player.getStatus();
      cases.push({
        name: 'pcm_restart_after_end_plays_from_start',
        ok:
          first &&
          a.state === 'ended' &&
          b.state === 'playing' &&
          b.positionUs > 100_000 &&
          b.positionUs < 1_500_000 &&
          second &&
          c.state === 'ended',
        endedState: a.state,
        afterRestartState: b.state,
        afterRestartMs: ms(b.positionUs),
        endedAgain: second,
        finalState: c.state,
      });
    } finally {
      await player.destroy().catch(() => undefined);
      await free(live, buffer);
    }
  }

  // While playing: back to 0 and still playing.
  {
    const { live, buffer } = await make(8);
    const player = await createPcmPlayer(buffer, { volume: 0 });
    try {
      await sleep(1500);
      const a = await player.getStatus();
      await player.restart();
      await sleep(300);
      const b = await player.getStatus();
      cases.push({
        name: 'pcm_restart_while_playing_plays_from_start',
        ok:
          a.positionUs > 1_000_000 &&
          b.state === 'playing' &&
          b.positionUs > 50_000 &&
          b.positionUs < 1_000_000,
        beforeMs: ms(a.positionUs),
        afterRestartState: b.state,
        afterRestartMs: ms(b.positionUs),
      });
    } finally {
      await player.destroy().catch(() => undefined);
      await free(live, buffer);
    }
  }

  // While paused: restart() plays from 0 (it does not stay paused).
  {
    const { live, buffer } = await make(8);
    const player = await createPcmPlayer(buffer, { volume: 0 });
    try {
      await sleep(1200);
      await player.pause();
      const a = await player.getStatus();
      await player.restart();
      await sleep(400);
      const b = await player.getStatus();
      cases.push({
        name: 'pcm_restart_while_paused_plays_from_start',
        ok:
          a.state === 'paused' &&
          b.state === 'playing' &&
          b.positionUs > 100_000 &&
          b.positionUs < 1_500_000,
        pausedState: a.state,
        pausedMs: ms(a.positionUs),
        afterRestartState: b.state,
        afterRestartMs: ms(b.positionUs),
      });
    } finally {
      await player.destroy().catch(() => undefined);
      await free(live, buffer);
    }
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
            p.currentSegmentDurationUs === 0 &&
            p.currentSegmentStartUs === undefined
        ),
      segments: progress.length,
      durationsUs: progress.map((p) => p.currentSegmentDurationUs),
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
      'TTS_INSTANCE_NOT_FOUND',
    ],
    [
      'tts_num_speakers_unknown',
      () => native.getTtsNumSpeakers('tts_release_check_none'),
      'TTS_INSTANCE_NOT_FOUND',
    ],
    [
      'diarization_stream_flush_unknown',
      () => native.flushStreamingDiarization('diar_release_check_none'),
      'DIARIZATION_INSTANCE_NOT_FOUND',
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
      'VAD_INSTANCE_NOT_FOUND',
    ],
    [
      'vad_offline_blank_instance',
      () =>
        native.runVadOffline(
          '',
          'off_release_check_none',
          'seg_off_release_check_none',
          {}
        ),
      'VAD_INVALID_ARGUMENT',
    ],
    [
      'separation_sample_rate_unknown',
      () => native.getSeparationSampleRate('sep_release_check_none'),
      'SEPARATION_INSTANCE_NOT_FOUND',
    ],
    [
      'enhancement_sample_rate_unknown',
      () => native.getEnhancementSampleRate('enh_release_check_none'),
      'ENHANCEMENT_INSTANCE_NOT_FOUND',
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
      'DIARIZATION_INSTANCE_NOT_FOUND',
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

const LICENSE_KEYS = [
  'assetName',
  'commercialUse',
  'confidence',
  'convertedBy',
  'creator',
  'detectionSource',
  'licenseType',
  'licenseUrl',
  'obligations',
  'sourceUrl',
];

/** getModelLicenses() returns camelCase records read from the bundled CSVs. */
async function licenseFieldChecks(): Promise<CaseResult[]> {
  const licenses = await getModelLicenses();
  const row = licenses.find(
    (l) => l.assetName === 'wespeaker_en_voxceleb_resnet34.onnx'
  );
  return [
    {
      name: 'licenses_camel_case_keys',
      ok:
        licenses.length > 3000 &&
        licenses.every(
          (l) => Object.keys(l).sort().join(',') === LICENSE_KEYS.join(',')
        ),
      count: licenses.length,
    },
    {
      name: 'licenses_known_model_fields',
      ok:
        row !== undefined &&
        row.licenseType === 'cc-by-4.0' &&
        row.commercialUse === 'yes' &&
        row.detectionSource === 'manual' &&
        row.creator === 'WeSpeaker' &&
        row.convertedBy === 'k2-fsa/sherpa-onnx' &&
        row.obligations.join('|') === 'attribution',
      row,
    },
  ];
}

/**
 * Execution providers, plumbing level (no accelerator is needed; SDK-5 runs the device
 * gate): the attempt outcomes per module, the forced failures and their phase, the probes
 * with their reasons and `getAvailableProviders`.
 *
 * - Every module with a bundled model is created with the default request, with
 *   `[offPlatform, 'cpu']` (falls back: the first attempt is `unavailable` / `platform`, the
 *   engine runs on cpu) and with `offPlatform` alone (one attempt, no implicit cpu: the create
 *   call rejects with `<MODULE>_PROVIDER_FAILED`, `userInfo.phase` `init`, one attempt).
 * - The forced failures of one module (VAD): an unreadable options file is
 *   `failed` / `options_rejected`, an unknown name `unavailable` / `unknown_provider`, a list
 *   that ends in cpu falls back, a failing cpu is `<MODULE>_INIT_FAILED`, an invalid request is
 *   `PROVIDER_INVALID_REQUEST`, a `file://` options entry is read as a path.
 * - The probes: `canInit` and `reason` agree, off-platform probes say `platform`, NNAPI below
 *   API 27 says `os_version`, a bad entry is `PROVIDER_INVALID_REQUEST`, bad base64 rejects.
 * - `getAvailableProviders` has lower-case names and always `cpu`.
 */
type ProbeFn = (
  modelBase64?: string,
  provider?: string
) => Promise<AccelerationSupport>;

type ProviderEngine = {
  executionProvider: string;
  providerAttempts: readonly ProviderAttempt[];
  destroy: () => Promise<void>;
};

type ProviderFailure = {
  code?: string;
  provider?: string;
  phase?: string;
  attempts: readonly ProviderAttempt[];
  /** `userInfo.attempts` was an array (not absent). */
  attemptsArray: boolean;
};

const RELEASE_ATTEMPT_OUTCOMES = ['created', 'unavailable', 'failed'];

/** Why an attempt list is well formed: the shape every engine and error reports. */
function attemptsAreWellFormed(
  attempts: readonly ProviderAttempt[] | undefined
): boolean {
  if (!Array.isArray(attempts)) return false;
  return attempts.every(
    (a) =>
      typeof a.provider === 'string' &&
      RELEASE_ATTEMPT_OUTCOMES.includes(a.outcome) &&
      typeof a.durationMs === 'number' &&
      a.durationMs >= 0 &&
      (a.outcome === 'created') === (a.reason === undefined) &&
      (a.message === undefined || a.message.length <= 400)
  );
}

async function tryCreate(
  create: (provider?: ProviderRequest) => Promise<ProviderEngine>,
  provider?: ProviderRequest
): Promise<{ engine?: ProviderEngine; failure?: ProviderFailure }> {
  try {
    const engine = await create(provider);
    return { engine };
  } catch (e) {
    const err = e as {
      code?: string;
      userInfo?: {
        provider?: string;
        phase?: string;
        attempts?: ProviderAttempt[];
      };
    };
    return {
      failure: {
        code: err.code,
        provider: err.userInfo?.provider,
        phase: err.userInfo?.phase,
        attempts: err.userInfo?.attempts ?? [],
        attemptsArray: Array.isArray(err.userInfo?.attempts),
      },
    };
  }
}

/** The bundled models of the modules; the checks only create engines, they run nothing. */
function providerModuleFactories(): Array<{
  module: string;
  prefix: string;
  /** Models of the engine: each one tries the request (offline diarization has two). */
  models?: number;
  create: (provider?: ProviderRequest) => Promise<ProviderEngine>;
}> {
  const src = getBundledModelFileSource;
  return [
    {
      module: 'vad',
      prefix: 'VAD',
      create: (provider) =>
        createStreamingVad({ modelSource: src('silero_vad_v5'), provider }),
    },
    {
      module: 'kws',
      prefix: 'KWS',
      create: (provider) =>
        createKws({
          modelSource: src('sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20'),
          provider,
        }),
    },
    {
      module: 'tts',
      prefix: 'TTS',
      create: (provider) =>
        createTts({
          modelSource: src('vits-piper-en_US-lessac-low'),
          modelType: 'vits',
          provider,
        }),
    },
    {
      module: 'enhancement',
      prefix: 'ENHANCEMENT',
      create: (provider) =>
        createEnhancement({ modelSource: src('gtcrn_simple'), provider }),
    },
    {
      module: 'audio_tagging',
      prefix: 'AUDIO_TAGGING',
      create: (provider) =>
        createAudioTagging({
          modelSource: src('sherpa-onnx-ced-mini-audio-tagging-2024-04-19'),
          provider,
        }),
    },
    {
      module: 'speaker_embedding',
      prefix: 'SPEAKER_EMBEDDING',
      create: (provider) =>
        createSpeakerIdentification({
          modelSource: src('nemo_en_titanet_small'),
          provider,
        }),
    },
    {
      module: 'stt',
      prefix: 'STT',
      create: (provider) =>
        createStt({
          modelSource: src('sherpa-onnx-whisper-tiny'),
          quantization: 'int8',
          provider,
        }),
    },
    {
      module: 'language_id',
      prefix: 'LANGUAGE_ID',
      create: (provider) =>
        createLanguageId({
          modelSource: src('sherpa-onnx-whisper-tiny'),
          provider,
        }),
    },
    {
      module: 'ocr',
      prefix: 'OCR',
      create: (provider) =>
        createOcr({
          modelSource: src('ppocrv6-tiny'),
          modelType: 'ppocr',
          provider,
        }),
    },
    {
      module: 'separation',
      prefix: 'SEPARATION',
      create: (provider) =>
        createSeparation({
          modelSource: src('sherpa-onnx-spleeter-2stems-fp16'),
          provider,
        }),
    },
    {
      module: 'diarization',
      prefix: 'DIARIZATION',
      models: 2,
      create: (provider) =>
        createDiarization({
          segmentation: {
            modelSource: src('sherpa-onnx-pyannote-segmentation-3-0'),
          },
          embedding: { modelSource: src('nemo_en_titanet_small') },
          provider,
        }),
    },
  ];
}

/** The attempt outcomes of every module for the default, a falling-back list and a lone off-platform entry. */
async function moduleAttemptChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const offPlatform = Platform.OS === 'ios' ? 'nnapi' : 'coreml';
  for (const f of providerModuleFactories()) {
    const models = f.models ?? 1;
    // default request: one attempt, cpu
    const dflt = await tryCreate(f.create);
    cases.push({
      name: `provider_${f.module}_default_is_one_cpu_attempt`,
      ok:
        dflt.engine !== undefined &&
        dflt.engine.executionProvider === 'cpu' &&
        dflt.engine.providerAttempts.length === models &&
        dflt.engine.providerAttempts.every(
          (x) => x.provider === 'cpu' && x.outcome === 'created'
        ) &&
        attemptsAreWellFormed(dflt.engine.providerAttempts),
      attempts: dflt.engine?.providerAttempts,
      failure: dflt.failure,
    });
    await dflt.engine?.destroy();

    // a list: the first entry cannot work on this platform, cpu creates the engine
    const listed = await tryCreate(f.create, [offPlatform, 'cpu']);
    const a = listed.engine?.providerAttempts ?? [];
    cases.push({
      name: `provider_${f.module}_list_falls_back_to_cpu`,
      ok:
        listed.engine !== undefined &&
        listed.engine.executionProvider === 'cpu' &&
        a.length === 2 * models &&
        a.every((x, i) =>
          i % 2 === 0
            ? x.provider === offPlatform &&
              x.outcome === 'unavailable' &&
              x.reason === 'platform'
            : x.provider === 'cpu' && x.outcome === 'created'
        ) &&
        attemptsAreWellFormed(a),
      attempts: a,
      failure: listed.failure,
    });
    await listed.engine?.destroy();

    // a string is one attempt: no implicit cpu, the create call rejects in the init phase
    const lone = await tryCreate(f.create, offPlatform);
    cases.push({
      name: `provider_${f.module}_string_is_one_attempt_without_cpu`,
      ok:
        lone.engine === undefined &&
        lone.failure?.code === `${f.prefix}_PROVIDER_FAILED` &&
        lone.failure.phase === 'init' &&
        lone.failure.provider === offPlatform &&
        lone.failure.attempts.length === 1 &&
        lone.failure.attempts[0]?.outcome === 'unavailable' &&
        lone.failure.attempts[0]?.reason === 'platform' &&
        attemptsAreWellFormed(lone.failure.attempts),
      failure: lone.failure,
    });
    await lone.engine?.destroy();
  }
  return cases;
}

/** The forced failures, on the VAD (the cheapest engine). */
async function forcedFailureChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const create = (provider?: ProviderRequest) =>
    createStreamingVad({
      modelSource: getBundledModelFileSource('silero_vad_v5'),
      provider,
    });
  const offPlatform = Platform.OS === 'ios' ? 'nnapi' : 'coreml';

  const expectFailure = async (
    name: string,
    provider: ProviderRequest,
    code: string,
    outcome: string,
    reason: string
  ) => {
    const r = await tryCreate(create, provider);
    const first = r.failure?.attempts[0];
    cases.push({
      name,
      ok:
        r.engine === undefined &&
        r.failure?.code === code &&
        (code.endsWith('_PROVIDER_FAILED')
          ? r.failure.phase === 'init'
          : r.failure?.phase === undefined) &&
        first?.outcome === outcome &&
        first?.reason === reason &&
        r.failure?.attemptsArray === true &&
        attemptsAreWellFormed(r.failure?.attempts),
      provider,
      failure: r.failure,
    });
    await r.engine?.destroy();
  };

  await expectFailure(
    `provider_${offPlatform}_off_its_platform_is_unavailable_platform`,
    offPlatform,
    'VAD_PROVIDER_FAILED',
    'unavailable',
    'platform'
  );
  await expectFailure(
    'provider_xnnpack_missing_options_file_is_options_rejected',
    'xnnpack:/missing.cfg',
    'VAD_PROVIDER_FAILED',
    'failed',
    'options_rejected'
  );
  await expectFailure(
    'provider_cpu_missing_options_file_is_init_failed',
    'cpu:/missing.cfg',
    'VAD_INIT_FAILED',
    'failed',
    'options_rejected'
  );
  await expectFailure(
    'provider_unknown_name_is_unavailable_unknown_provider',
    'bogus',
    'VAD_PROVIDER_FAILED',
    'unavailable',
    'unknown_provider'
  );

  // a list that ends in cpu falls back, whatever the first entries did
  for (const bad of ['bogus', 'xnnpack:/missing.cfg', offPlatform] as const) {
    const r = await tryCreate(create, [bad, 'cpu']);
    const a = r.engine?.providerAttempts ?? [];
    cases.push({
      name: `provider_list_${bad.replace(/[^a-z]/g, '_')}_then_cpu_falls_back`,
      ok:
        r.engine?.executionProvider === 'cpu' &&
        a.length === 2 &&
        a[0]?.provider === bad &&
        a[0]?.outcome !== 'created' &&
        a[1]?.outcome === 'created' &&
        attemptsAreWellFormed(a),
      attempts: a,
      failure: r.failure,
    });
    await r.engine?.destroy();
  }

  // a create that fails before the first attempt (no such model): INIT_FAILED with an empty list
  const missing = await tryCreate(() =>
    createStreamingVad({
      modelSource: { kind: 'fs', path: '/nonexistent/provider-checks/vad' },
    })
  );
  cases.push({
    name: 'provider_init_failed_before_the_first_attempt_has_an_empty_attempts_array',
    ok:
      missing.engine === undefined &&
      missing.failure?.code === 'VAD_INIT_FAILED' &&
      missing.failure.attemptsArray &&
      missing.failure.attempts.length === 0,
    failure: missing.failure,
  });
  await missing.engine?.destroy();

  // a list in which nothing can work and cpu is not last: PROVIDER_FAILED names the last entry
  const none = await tryCreate(create, ['bogus', offPlatform]);
  cases.push({
    name: 'provider_list_without_working_entry_names_the_last_attempt',
    ok:
      none.engine === undefined &&
      none.failure?.code === 'VAD_PROVIDER_FAILED' &&
      none.failure.phase === 'init' &&
      none.failure.provider === offPlatform &&
      none.failure.attempts.length === 2 &&
      attemptsAreWellFormed(none.failure.attempts) &&
      none.failure.attempts[0]?.provider === 'bogus' &&
      none.failure.attempts[0]?.outcome === 'unavailable' &&
      none.failure.attempts[0]?.reason === 'unknown_provider' &&
      none.failure.attempts[1]?.provider === offPlatform &&
      none.failure.attempts[1]?.outcome === 'unavailable' &&
      none.failure.attempts[1]?.reason === 'platform',
    failure: none.failure,
  });
  await none.engine?.destroy();

  // an invalid request is rejected before any native call
  for (const [label, bad] of [
    ['empty_string', ''],
    ['empty_list', []],
    ['list_with_empty_entry', ['cpu', '']],
    ['entry_with_a_line_break', ['cpu\ncoreml']],
  ] as Array<[string, ProviderRequest]>) {
    const r = await tryCreate(create, bad);
    cases.push({
      name: `provider_invalid_request_${label}`,
      ok:
        r.engine === undefined &&
        r.failure?.code === 'PROVIDER_INVALID_REQUEST',
      failure: r.failure,
    });
    await r.engine?.destroy();
  }

  // a file:// URI in an options entry is the plain path, in the report too
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  const config = `${base}/${DIR}/provider-uri.cfg`;
  await writeFile(config, 'LogSeverityLevel=3\n', 'utf8');
  const viaUri = await tryCreate(create, `cpu:file://${config}`);
  cases.push({
    name: 'provider_options_file_uri_is_read_as_a_path',
    ok:
      viaUri.engine?.executionProvider === 'cpu' &&
      viaUri.engine.providerAttempts[0]?.provider === `cpu:${config}`,
    attempts: viaUri.engine?.providerAttempts,
    failure: viaUri.failure,
  });
  await viaUri.engine?.destroy();

  // sherpa-onnx takes only intra_op_num_threads for XNNPACK: another key is options_rejected
  const xnnpackConfig = `${base}/${DIR}/provider-xnnpack-unknown-key.cfg`;
  await writeFile(xnnpackConfig, 'foo=1\n', 'utf8');
  const badXnnpack = await tryCreate(create, `xnnpack:${xnnpackConfig}`);
  cases.push({
    name: 'provider_xnnpack_unknown_option_key_is_options_rejected',
    ok:
      badXnnpack.engine === undefined &&
      badXnnpack.failure?.code === 'VAD_PROVIDER_FAILED' &&
      badXnnpack.failure.attempts[0]?.outcome === 'failed' &&
      badXnnpack.failure.attempts[0]?.reason === 'options_rejected' &&
      attemptsAreWellFormed(badXnnpack.failure.attempts),
    failure: badXnnpack.failure,
  });
  await badXnnpack.engine?.destroy();
  const missingUri = await tryCreate(create, 'xnnpack:file:///no/such/x.cfg');
  cases.push({
    name: 'provider_missing_options_file_uri_is_options_rejected',
    ok:
      missingUri.failure?.code === 'VAD_PROVIDER_FAILED' &&
      missingUri.failure.attempts[0]?.reason === 'options_rejected' &&
      missingUri.failure.attempts[0]?.provider === 'xnnpack:/no/such/x.cfg',
    failure: missingUri.failure,
  });

  if (Platform.OS === 'ios') {
    // ML Program first, the ONNX Runtime default second, cpu last; whichever creates it, the
    // report says which attempt did and every earlier one is not `created`.
    const mlProgram = `${base}/${DIR}/provider-mlprogram.cfg`;
    await writeFile(mlProgram, 'ModelFormat=MLProgram\n', 'utf8');
    const r = await tryCreate(create, [`coreml:${mlProgram}`, 'coreml', 'cpu']);
    const a = r.engine?.providerAttempts ?? [];
    const created = a.findIndex((x) => x.outcome === 'created');
    cases.push({
      name: 'provider_coreml_mlprogram_then_default_then_cpu_reports_the_creating_attempt',
      ok:
        r.engine !== undefined &&
        created >= 0 &&
        created === a.length - 1 &&
        r.engine.executionProvider === a[created]?.provider.split(':')[0] &&
        attemptsAreWellFormed(a),
      attempts: a,
      failure: r.failure,
    });
    await r.engine?.destroy();

    // Core ML's compute units CPUAndNeuralEngine exist from iOS 16: below it the attempt is
    // options_rejected and nothing is remapped.
    const neural = `${base}/${DIR}/provider-neural.cfg`;
    await writeFile(neural, 'MLComputeUnits=CPUAndNeuralEngine\n', 'utf8');
    const below16 = Number.parseInt(String(Platform.Version), 10) < 16;
    const hasNeuralEngine = (await getCoreMlSupport()).hasAccelerator;
    const n = await tryCreate(create, [`coreml:${neural}`, 'cpu']);
    const na = n.engine?.providerAttempts ?? [];
    // Below iOS 16 the SDK rejects the units itself. From 16 on it does not: with a Neural Engine
    // the engine is created on Core ML; without one (the simulator) ONNX Runtime refuses the
    // units, so the attempt fails for a reason of its own, never the iOS 16 pre-check.
    cases.push(
      below16
        ? {
            name: 'provider_coreml_neural_engine_units_below_ios16_are_options_rejected',
            ok:
              na[0]?.outcome === 'failed' &&
              na[0]?.reason === 'options_rejected',
            attempts: na,
            failure: n.failure,
          }
        : skippedCase(
            'provider_coreml_neural_engine_units_below_ios16_are_options_rejected',
            'not applicable on this OS version'
          )
    );
    cases.push(
      below16
        ? skippedCase(
            'provider_coreml_neural_engine_units_from_ios16_reach_core_ml',
            'not applicable on this OS version'
          )
        : {
            name: 'provider_coreml_neural_engine_units_from_ios16_reach_core_ml',
            // With a Neural Engine the engine is created on Core ML. Without one (the simulator)
            // ONNX Runtime may create it as well or refuse it; either way the answer is its own,
            // never the SDK's iOS 16 pre-check.
            ok: hasNeuralEngine
              ? na[0]?.outcome === 'created'
              : (na[0]?.outcome === 'created' ||
                  (na[0]?.outcome === 'failed' &&
                    !(na[0]?.message ?? '').includes('iOS 16'))) &&
                n.engine !== undefined,
            hasNeuralEngine,
            attempts: na,
            failure: n.failure,
          }
    );
    await n.engine?.destroy();
  }
  return cases;
}

const PROBE_REASONS = [
  'unknown_provider',
  'platform',
  'not_compiled',
  'os_version',
  'options_rejected',
  'soc_unknown',
  'not_qualcomm',
  'unsupported_soc',
  'create_failed',
  'out_of_memory',
  'no_nodes',
  'placement_unknown',
  'run_failed',
  'output_mismatch',
];

/** The probes: the shape, the reasons, the entries they refuse and bad base64. */
async function probeChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const probes: Array<[string, ProbeFn]> = [
    ['coreml', getCoreMlSupport],
    ['nnapi', getNnapiSupport],
    ['xnnpack', getXnnpackSupport],
    ['qnn', getQnnSupport],
  ];
  const platformOf = (name: string) =>
    name === 'coreml'
      ? 'ios'
      : name === 'xnnpack'
      ? 'both'
      : name === 'nnapi' || name === 'qnn'
      ? 'android'
      : 'both';
  const api = Platform.OS === 'android' ? Number(Platform.Version) : 0;
  const simulator =
    (Platform.constants as { isSimulator?: boolean } | undefined)
      ?.isSimulator === true;
  for (const [name, probe] of probes) {
    const s = await probe();
    const offPlatform =
      platformOf(name) !== 'both' && platformOf(name) !== Platform.OS;
    const shapeOk =
      typeof s.providerCompiled === 'boolean' &&
      typeof s.hasAccelerator === 'boolean' &&
      typeof s.canInit === 'boolean' &&
      s.canInit === (s.reason === undefined) &&
      (s.reason === undefined || PROBE_REASONS.includes(s.reason)) &&
      (s.message === undefined || s.message.length <= 400);
    cases.push({
      name: `probe_${name}_shape_and_reason_agree`,
      ok: shapeOk,
      ...s,
    });
    if (offPlatform) {
      cases.push({
        name: `probe_${name}_off_platform_says_platform`,
        ok: !s.canInit && !s.hasAccelerator && s.reason === 'platform',
        ...s,
      });
    }
  }
  if (Platform.OS === 'ios') {
    const s = await getCoreMlSupport();
    cases.push({
      name: 'probe_coreml_can_init_without_reason',
      ok:
        s.providerCompiled &&
        s.canInit &&
        s.reason === undefined &&
        (!simulator || s.hasAccelerator === false),
      ...s,
      simulator,
    });
  } else {
    const s = await getXnnpackSupport();
    cases.push({
      name: 'probe_xnnpack_can_init_without_reason',
      ok: s.providerCompiled && s.canInit && s.reason === undefined,
      ...s,
    });
    const nn = await getNnapiSupport();
    // Both sides of the boundary: API 26 and below say os_version, API 27 and up never do.
    // Each side is a check of its own and the other is skipped on this device.
    cases.push(
      api < 27
        ? {
            name: 'probe_nnapi_below_api_27_says_os_version',
            ok: !nn.canInit && nn.reason === 'os_version',
            api,
            ...nn,
          }
        : skippedCase(
            'probe_nnapi_below_api_27_says_os_version',
            'not applicable on this OS version'
          )
    );
    cases.push(
      api >= 27
        ? {
            name: 'probe_nnapi_from_api_27_is_not_os_version',
            ok: nn.reason !== 'os_version',
            api,
            ...nn,
          }
        : skippedCase(
            'probe_nnapi_from_api_27_is_not_os_version',
            'not applicable on this OS version'
          )
    );
  }

  // entries and inputs the probes refuse
  const own = Platform.OS === 'ios' ? getCoreMlSupport : getXnnpackSupport;
  const ownName = Platform.OS === 'ios' ? 'coreml' : 'xnnpack';
  const other = ownName === 'coreml' ? 'xnnpack' : 'coreml';
  const wrongEntry = await own(undefined, other).then(
    () => undefined,
    (e: unknown) => codeOf(e)
  );
  cases.push({
    name: 'probe_entry_of_another_provider_is_invalid_request',
    ok: wrongEntry === 'PROVIDER_INVALID_REQUEST',
    code: wrongEntry,
  });
  const emptyEntry = await own(undefined, '  ').then(
    () => undefined,
    (e: unknown) => codeOf(e)
  );
  cases.push({
    name: 'probe_blank_entry_is_invalid_request',
    ok: emptyEntry === 'PROVIDER_INVALID_REQUEST',
    code: emptyEntry,
  });
  const badBase64 = await own('###not base64###').then(
    () => undefined,
    (e: unknown) => codeOf(e)
  );
  cases.push({
    name: 'probe_invalid_base64_rejects_with_the_probe_code',
    ok: badBase64 === `PROVIDER_${ownName.toUpperCase()}_PROBE_FAILED`,
    code: badBase64,
  });
  const missingFile = await own(undefined, `${ownName}:/missing.cfg`);
  cases.push({
    name: 'probe_missing_options_file_is_options_rejected',
    ok: !missingFile.canInit && missingFile.reason === 'options_rejected',
    ...missingFile,
  });
  return cases;
}

const QNN_RUNTIME_REASONS = [
  'ok',
  'platform',
  'soc_unknown',
  'not_qualcomm',
  'unsupported_soc',
  'library_missing',
  'symbol_missing',
  'no_provider',
  'backend_create_failed',
  'device_create_failed',
];

/**
 * QNN rows that mean something on any phone: the device is read honestly, the runtime calls
 * answer without a Qualcomm device (no-op / library_missing, never a crash), the simulation
 * drives the Snapdragon decision paths, and detect reads the SoC from pack files.
 */
async function qnnChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const info = await getQnnDeviceInfo();
  cases.push({
    name: 'qnn_device_info_is_consistent',
    ok:
      (info.platform === 'ios') === (Platform.OS === 'ios') &&
      info.eligible === (info.reason === 'ok') &&
      (info.eligible
        ? info.soc !== null && info.isQualcomm
        : info.soc === null && info.htpArch === null) &&
      (Platform.OS !== 'ios' || info.reason === 'platform'),
    ...info,
  });

  const probe = await probeQnnRuntime();
  cases.push({
    ...probe,
    name: 'qnn_probe_runtime_answers_with_a_reason_and_never_exits',
    ok:
      typeof probe.ok === 'boolean' &&
      QNN_RUNTIME_REASONS.includes(probe.reason) &&
      probe.ok === (probe.reason === 'ok') &&
      (info.eligible || probe.reason === info.reason),
  });
  const prep = await prepareQnnRuntime();
  cases.push({
    ...prep,
    name: 'qnn_prepare_runtime_is_a_noop_off_snapdragon',
    ok: info.eligible
      ? typeof prep.ok === 'boolean' && prep.adspLibraryPath !== null
      : !prep.ok &&
        prep.reason === info.reason &&
        prep.adspLibraryPath === null &&
        !prep.backendLoaded &&
        !prep.systemLoaded,
  });
  const badSkel = await prepareQnnRuntime({ skelDir: 'relative/dir' }).then(
    () => undefined,
    (e: unknown) => codeOf(e)
  );
  cases.push({
    name: 'qnn_prepare_refuses_a_relative_skel_dir',
    ok: badSkel === 'PROVIDER_INVALID_REQUEST',
    code: badSkel,
  });
  const support = await getQnnSupport();
  cases.push({
    name: 'qnn_support_refuses_an_ineligible_device_with_its_device_reason',
    ok: info.eligible
      ? true
      : !support.canInit &&
        !support.hasAccelerator &&
        support.reason === info.reason,
    deviceReason: info.reason,
    ...support,
  });
  cases.push({
    name: 'qnn_support_has_no_accelerator_without_the_runtime',
    ok: probe.ok ? true : !support.hasAccelerator && !support.canInit,
    probeReason: probe.reason,
    ...support,
  });

  // The Snapdragon decision paths through the test simulation (a debuggable Android app).
  try {
    const available =
      Platform.OS === 'android' &&
      (await setDebugQnnSimulation({
        soc: 'SM8650',
        manufacturer: 'QTI',
        api: 34,
        runtime: 'library_missing',
      }));
    if (!available) {
      cases.push(
        skippedCase(
          'qnn_simulated_snapdragon_paths',
          'the QNN simulation is not available in this build'
        )
      );
    } else {
      const sim = await getQnnDeviceInfo();
      cases.push({
        name: 'qnn_simulated_snapdragon_is_eligible_with_its_htp',
        ok:
          sim.eligible &&
          sim.soc === 'SM8650' &&
          sim.htpArch === 'V75' &&
          sim.simulated,
        ...sim,
      });
      const stages = [
        'library_missing',
        'symbol_missing',
        'no_provider',
        'backend_create_failed',
        'device_create_failed',
      ] as const;
      for (const runtime of stages) {
        await setDebugQnnSimulation({
          soc: 'SM8650',
          manufacturer: 'QTI',
          api: 34,
          runtime,
        });
        const r = await probeQnnRuntime();
        cases.push({
          ...r,
          name: `qnn_simulated_runtime_${runtime}`,
          ok: !r.ok && r.reason === runtime && r.simulated,
        });
      }
      await setDebugQnnSimulation({
        soc: 'SM8650',
        manufacturer: 'QTI',
        api: 34,
        runtime: 'ok',
      });
      const okProbe = await probeQnnRuntime();
      const okPrep = await prepareQnnRuntime({ skelDir: '/data/local/tmp' });
      const okSupport = await getQnnSupport();
      cases.push({
        name: 'qnn_simulated_runtime_ok_reaches_probe_prepare_and_support',
        ok:
          okProbe.ok &&
          okProbe.simulated &&
          okPrep.ok &&
          okPrep.simulated &&
          okSupport.hasAccelerator,
        probe: okProbe,
        prepare: okPrep,
        hasAccelerator: okSupport.hasAccelerator,
      });
      for (const [man, soc, reason] of [
        ['Mediatek', 'MT6789', 'not_qualcomm'],
        ['QTI', 'SM8150', 'unsupported_soc'],
      ] as const) {
        await setDebugQnnSimulation({ soc, manufacturer: man, api: 34 });
        const d = await getQnnDeviceInfo();
        const p = await prepareQnnRuntime();
        const q = await probeQnnRuntime();
        const s = await getQnnSupport();
        cases.push({
          name: `qnn_simulated_${reason}_is_refused_before_any_library`,
          ok:
            !d.eligible &&
            d.reason === reason &&
            !p.ok &&
            p.reason === reason &&
            !q.ok &&
            q.reason === reason &&
            !s.canInit &&
            !s.hasAccelerator &&
            s.reason === reason,
          device: d,
          prepare: p,
          probe: q,
          support: s,
        });
      }
    }
  } finally {
    await setDebugQnnSimulation(null).catch(() => false);
  }
  const back = await getQnnDeviceInfo();
  cases.push({
    name: 'qnn_simulation_is_cleared',
    ok: !back.simulated && back.reason === info.reason,
    ...back,
  });

  // Pack structure and input window come from the files and need no QNN runtime; the SoC comes
  // only from the QNN System API (libQnnSystem.so, which this build may or may not ship). The
  // fixture is not a real context binary, so with the library present the System API refuses it.
  const root = `${baseDir()}/qnn-pack-fixture`;
  const dir = `${root}/some-folder-name`;
  const files: Array<[string, string]> = [
    ['model.bin', 'not a real context binary '.repeat(20)],
    ['info.txt', 'num_frames=100\n'],
    ['tokens.txt', '<blk> 0\na 1\n'],
  ];
  try {
    await mkdir(dir);
    for (const [name, data] of files) {
      await writeFile(`${dir}/${name}`, data, 'utf8');
    }
    const hit = await detectModel({ kind: 'fs', path: dir });
    const qnn = hit.matched ? hit.qnn : undefined;
    cases.push({
      name: 'qnn_detect_pack_structure_and_window_from_the_files',
      ok:
        hit.matched &&
        qnn !== undefined &&
        qnn.contextBinaries.length === 1 &&
        qnn.inputFrames === 100 &&
        qnn.inputWindowSec === undefined &&
        qnn.socModel === undefined &&
        qnn.binaryInfo !== 'ok',
      matched: hit.matched,
      qnn,
    });
  } catch (e) {
    cases.push({ name: 'qnn_detect_fixture', ok: false, error: String(e) });
  } finally {
    await unlink(root).catch(() => undefined);
  }
  return cases;
}

/** QNN pack info from a real context binary through the QNN System API (see only: 'qnn_pack'). */
async function qnnPackInfoChecks(params: unknown): Promise<CaseResult[]> {
  const p = (params ?? {}) as { packDir?: unknown; expectSoc?: unknown };
  if (typeof p.packDir !== 'string' || p.packDir.length === 0) {
    return [
      skippedCase(
        'qnn_pack_info_from_context_binary',
        'request params.packDir (a downloaded QNN pack folder) is missing'
      ),
    ];
  }
  const hit = await detectModel({ kind: 'fs', path: p.packDir });
  const qnn = hit.matched ? hit.qnn : undefined;
  if (!qnn) {
    return [
      {
        name: 'qnn_pack_info_from_context_binary',
        ok: false,
        error: 'detect found no QNN context binaries',
        matched: hit.matched,
      },
    ];
  }
  if (qnn.binaryInfo === 'library_missing') {
    return [
      skippedCase(
        'qnn_pack_info_from_context_binary',
        'libQnnSystem.so is not in this build (-PexampleQnnRuntime=system)'
      ),
    ];
  }
  const expect = typeof p.expectSoc === 'string' ? p.expectSoc : undefined;
  return [
    {
      name: 'qnn_pack_info_from_context_binary',
      ok:
        qnn.binaryInfo === 'ok' &&
        qnn.socModelId !== undefined &&
        (expect === undefined || qnn.socModel === expect),
      expectSoc: expect,
      qnn,
    },
  ];
}

/** A create call: the engine's provider and attempts, or the failure's code and attempts. */
type CreateOutcome = {
  created: boolean;
  code?: string;
  executionProvider?: string;
  attempts: string[];
  reasons: string[];
  message?: string;
};

async function createOutcome(
  create: () => Promise<{
    executionProvider?: string;
    providerAttempts?: readonly ProviderAttempt[];
    destroy: () => Promise<void>;
  }>
): Promise<CreateOutcome> {
  const text = (a: ProviderAttempt) =>
    `${a.provider} ${a.outcome}${a.reason ? `/${a.reason}` : ''}${
      a.message ? `: ${a.message.slice(0, 160)}` : ''
    }`;
  try {
    const engine = await create();
    const attempts = engine.providerAttempts ?? [];
    await engine.destroy().catch(() => undefined);
    return {
      created: true,
      executionProvider: engine.executionProvider,
      attempts: attempts.map(text),
      reasons: attempts.map((a) => a.reason ?? a.outcome),
    };
  } catch (e) {
    const err = e as {
      userInfo?: { attempts?: readonly ProviderAttempt[] };
      message?: string;
    };
    const attempts = err?.userInfo?.attempts ?? [];
    return {
      created: false,
      code: codeOf(e),
      attempts: attempts.map(text),
      reasons: attempts.map((a) => a.reason ?? a.outcome),
      message: String(err?.message ?? e).slice(0, 300),
    };
  }
}

const QNN_RUNTIME_MISSING_STATUS = [
  'library_missing',
  'symbol_missing',
  'no_provider',
];
/** A QNN SoC of the SDK's table other than `soc` (for a wrong-SoC injection). */
const otherQnnSoc = (soc: string) => (soc === 'SM8650' ? 'SM8750' : 'SM8650');

/** Role keys of a QNN pack for a customConfig, by the file names of its context binaries. */
const QNN_ROLE_KEYS: Record<string, string> = {
  'model.bin': 'qnnModel',
  'encoder.bin': 'qnnEncoder',
  'predictor.bin': 'qnnPredictor',
  'decoder.bin': 'qnnDecoder',
  'joiner.bin': 'qnnJoiner',
};

/**
 * Detect smoke (only: 'detect_smoke'): the native detect of every category that has a model in
 * `params.root`, through the per-category bridge (the Kotlin/Swift layer that hands the native
 * `paths` on to JS) and through the unified detect (both must carry `expectPaths`). `params.entries`: `{ category, method, dir,
 * expectPaths, unified?, unifiedExpectPaths? }` where `method` is the native `detect<Category>Model`, `dir` a folder under
 * `root` and `expectPaths` the path keys the result must carry (non-empty strings). A folder whose files also fit another
 * category (a Whisper pack is both an STT and a language-id model) names the keys of the category the unified detect
 * picks in `unifiedExpectPaths`; `unified: false` skips the unified detect. A category without a model on the device is
 * not listed, so its absence shows in the result, not as a failure.
 */
async function detectSmokeChecks(params: unknown): Promise<CaseResult[]> {
  const p = (params ?? {}) as {
    root?: string;
    entries?: {
      category: string;
      method: string;
      dir: string;
      expectPaths: string[];
      unified?: boolean;
      unifiedExpectPaths?: string[];
    }[];
  };
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  for (const e of p.entries ?? []) {
    const modelDir = `${p.root}/${e.dir}`;
    try {
      // Alignment and OCR take no asset name; every other category takes (dir, asset, type, quant).
      const r =
        e.method === 'detectAlignmentModel' || e.method === 'detectOcrModel'
          ? await native[e.method](modelDir, 'auto', null)
          : e.method === 'detectSttModel'
          ? await native[e.method](modelDir, null, 'auto', null, false)
          : await native[e.method](modelDir, null, 'auto', null);
      const alwaysOffline = [
        'detectOcrModel',
        'detectSeparationModel',
        'detectAlignmentModel',
        'detectSpeakerEmbeddingModel',
        'detectLanguageIdModel',
        'detectAudioTaggingModel',
      ];
      cases.push({
        name: `detect_smoke_${e.category}_result_fields`,
        ok:
          typeof r?.success === 'boolean' &&
          typeof r.isStreaming === 'boolean' &&
          (!alwaysOffline.includes(e.method) || !r.isStreaming) &&
          (e.method !== 'detectTtsModel' || r.isStreaming) &&
          Array.isArray(r.detectedModels) &&
          r.detectedModels.every((m: unknown) =>
            hasOnlyResultKeys(m, ['type', 'modelDir'])
          ) &&
          (r.languages === undefined ||
            (Array.isArray(r.languages) &&
              r.languages.every((l: unknown) =>
                hasOnlyResultKeys(l, ['iso6391Hint', 'id'])
              ))),
        keys: Object.keys(r ?? {}),
      });
      const paths = (r?.paths ?? {}) as Record<string, unknown>;
      const missing = e.expectPaths.filter(
        (k) => typeof paths[k] !== 'string' || (paths[k] as string).length === 0
      );
      cases.push({
        name: `detect_smoke_${e.category}_bridge`,
        ok: r?.success === true && missing.length === 0,
        modelType: r?.modelType,
        pathKeys: Object.keys(paths),
        missing,
        error: r?.error,
      });
    } catch (err) {
      cases.push({
        name: `detect_smoke_${e.category}_bridge`,
        ok: false,
        error: String(err),
      });
    }
    if (e.unified === false) continue;
    try {
      // The unified detect names the category and type and carries the same `paths` map as the
      // per-category bridge (Android and iOS both), so the same keys are expected here.
      const u = await detectModel({ kind: 'fs', path: modelDir });
      const uPaths = (u.matched ? u.paths : undefined) ?? {};
      const uMissing = (e.unifiedExpectPaths ?? e.expectPaths).filter(
        (k) => typeof uPaths[k] !== 'string' || uPaths[k].length === 0
      );
      cases.push({
        name: `detect_smoke_${e.category}_unified`,
        ok:
          u.matched &&
          typeof u.isStreaming === 'boolean' &&
          uMissing.length === 0,
        category: u.matched ? u.category : undefined,
        modelType: u.matched ? u.modelType : undefined,
        pathKeys: Object.keys(uPaths),
        missing: uMissing,
      });
    } catch (err) {
      cases.push({
        name: `detect_smoke_${e.category}_unified`,
        ok: false,
        error: String(err),
      });
    }
  }
  return cases;
}

/**
 * QNN engine wiring (only: 'qnn_engine'): a QNN pack through createStt (auto-detect and custom
 * init) and, when `params.streamingPackDir` is given, a streaming QNN pack through
 * createStreamingStt. Every row runs on any Android phone: off a matching Snapdragon the
 * pre-check refuses the pack before anything is loaded (`model_mismatch`, `runtime_missing`),
 * and the debug simulation of the pack's SoC makes the create really load the QNN runtime the
 * app ships (-PexampleQnnRuntime=full) and fail cleanly on a phone without an HTP; the process
 * stays alive (each later row is the proof). Params: `packDir` (an offline QNN pack folder),
 * `expectSoc` (the pack's SoC when libQnnSystem.so is not in the build; default SM8650),
 * `repeat` (simulated creates, default 5), `streamingPackDir`, `prepare` (true: call
 * prepareQnnRuntime({ skelDir }) before the creates; false or absent: never call it, so a
 * create on a real Snapdragon shows the "prepareQnnRuntime has not succeeded" hint), `skelDir`.
 */
async function qnnEngineChecks(params: unknown): Promise<CaseResult[]> {
  const p = (params ?? {}) as {
    packDir?: unknown;
    expectSoc?: unknown;
    repeat?: unknown;
    streamingPackDir?: unknown;
    prepare?: unknown;
    skelDir?: unknown;
  };
  if (typeof p.packDir !== 'string' || p.packDir.length === 0) {
    return [
      skippedCase(
        'qnn_engine',
        'request params.packDir (a downloaded QNN pack folder) is missing'
      ),
    ];
  }
  const packDir = p.packDir;
  const repeat =
    typeof p.repeat === 'number' && p.repeat > 0 ? Math.min(p.repeat, 20) : 5;
  const cases: CaseResult[] = [];
  const pack: FileSource = { kind: 'fs', path: packDir };
  const onnx = getBundledModelFileSource('sherpa-onnx-whisper-tiny');
  const android = Platform.OS === 'android';

  const hit = await detectModel(pack);
  const qnn = hit.matched ? hit.qnn : undefined;
  const modelType = hit.matched ? hit.modelType : 'unknown';
  cases.push({
    name: 'qnn_engine_pack_detects_its_context_binaries',
    ok: hit.matched && qnn !== undefined && qnn.contextBinaries.length > 0,
    modelType,
    qnn,
  });
  if (!qnn) return cases;
  const packSoc =
    qnn.socModel ?? (typeof p.expectSoc === 'string' ? p.expectSoc : 'SM8650');
  const runtimeMissing = QNN_RUNTIME_MISSING_STATUS.includes(qnn.binaryInfo);
  const device = await getQnnDeviceInfo();
  if (p.prepare === true) {
    const prepared = await prepareQnnRuntime(
      typeof p.skelDir === 'string' ? { skelDir: p.skelDir } : undefined
    );
    cases.push({
      ...prepared,
      name: 'qnn_engine_prepare_runtime_before_the_creates',
      ok: device.eligible ? typeof prepared.ok === 'boolean' : !prepared.ok,
    });
  }
  // What the pre-check answers on an eligible device whose SoC matches: runtime_missing when
  // libQnnHtp.so cannot be loaded (the probe's library_missing), else the create is attempted.
  const realProbe = await probeQnnRuntime();
  const htpMissing = realProbe.reason === 'library_missing';
  // binaryInfo values that are a file fact (an old binary info, unreadable, mixed SoCs).
  const binaryRefused =
    !runtimeMissing && qnn.binaryInfo !== 'ok' && qnn.binaryInfo !== 'platform';

  const stt = (provider: ProviderRequest) => () =>
    createStt({ modelSource: pack, numThreads: 1, provider });

  // The real device, ['qnn']: a refusal before anything is loaded unless this is a Snapdragon
  // of the pack's SoC with the runtime in the app.
  const real = await createOutcome(stt(['qnn']));
  const realExpected = !android
    ? 'platform'
    : !device.eligible
    ? 'model_mismatch'
    : runtimeMissing
    ? 'runtime_missing'
    : binaryRefused || qnn.socModel !== device.soc
    ? 'model_mismatch'
    : htpMissing
    ? 'runtime_missing'
    : undefined;
  cases.push({
    name: 'qnn_engine_qnn_on_the_pack_follows_the_device',
    ok:
      realExpected === undefined
        ? real.created || real.reasons[0] === 'create_failed'
        : !real.created &&
          real.code === 'STT_PROVIDER_FAILED' &&
          real.reasons[0] === realExpected,
    expected:
      realExpected ?? 'created or create_failed (a matching Snapdragon)',
    device: `${device.reason} ${device.soc ?? device.socModel ?? ''}`,
    probe: realProbe.reason,
    binaryInfo: qnn.binaryInfo,
    ...real,
  });

  const cpu = await createOutcome(stt('cpu'));
  cases.push({
    name: 'qnn_engine_cpu_on_the_pack_is_model_mismatch',
    ok:
      !cpu.created &&
      cpu.code === 'STT_INIT_FAILED' &&
      cpu.reasons.length === 1 &&
      cpu.reasons[0] === 'model_mismatch',
    ...cpu,
  });
  const list = await createOutcome(stt(['qnn', 'cpu']));
  cases.push({
    name: 'qnn_engine_qnn_then_cpu_on_the_pack_ends_init_failed',
    ok:
      realExpected !== undefined
        ? !list.created &&
          list.code === 'STT_INIT_FAILED' &&
          list.reasons.length === 2 &&
          list.reasons[1] === 'model_mismatch'
        : true,
    ...list,
  });

  const onnxQnn = await createOutcome(() =>
    createStt({
      modelSource: onnx,
      quantization: 'int8',
      numThreads: 1,
      provider: ['qnn'],
    })
  );
  cases.push({
    name: 'qnn_engine_qnn_on_an_onnx_model_is_model_mismatch',
    ok:
      !onnxQnn.created &&
      onnxQnn.code === 'STT_PROVIDER_FAILED' &&
      onnxQnn.reasons[0] === (android ? 'model_mismatch' : 'platform'),
    ...onnxQnn,
  });

  // Custom init with the qnn* keys of the same files: the same attempts as the auto-detect.
  const customConfig: Record<string, FileSource> = {};
  for (const bin of qnn.contextBinaries) {
    const key = QNN_ROLE_KEYS[bin.split('/').pop()!.toLowerCase()];
    if (key) customConfig[key] = { kind: 'fs', path: bin };
  }
  const tokensDir = qnn.contextBinaries[0]!.replace(/\/[^/]+$/, '');
  customConfig.tokens = { kind: 'fs', path: `${tokensDir}/tokens.txt` };
  const concreteType = modelType as SttConcreteModelType;
  const custom = await createOutcome(() =>
    createStt({
      initMode: 'custom',
      modelType: concreteType,
      customConfig: customConfig as unknown as SttCustomConfig,
      numThreads: 1,
      provider: ['qnn'],
    })
  );
  cases.push({
    name: 'qnn_engine_custom_init_gives_the_attempts_of_the_auto_detect',
    ok:
      custom.created === real.created &&
      custom.code === real.code &&
      JSON.stringify(custom.reasons) === JSON.stringify(real.reasons),
    customKeys: Object.keys(customConfig),
    ...custom,
  });
  const firstKey = Object.keys(customConfig).find((k) => k.startsWith('qnn'))!;
  const missing = await createOutcome(() =>
    createStt({
      initMode: 'custom',
      modelType: concreteType,
      customConfig: {
        ...customConfig,
        [firstKey]: { kind: 'fs', path: `${tokensDir}/missing.bin` },
      } as unknown as SttCustomConfig,
      numThreads: 1,
      provider: ['qnn'],
    })
  );
  // A path that does not exist: FILEIO_NOT_FOUND, as for every customConfig file.
  cases.push({
    name: 'qnn_engine_custom_missing_context_binary_is_file_not_found',
    ok: !missing.created && missing.code === 'FILEIO_NOT_FOUND',
    ...missing,
  });
  // A path that exists but is no regular file (the pack folder): the native QNN file rule.
  const folder = await createOutcome(() =>
    createStt({
      initMode: 'custom',
      modelType: concreteType,
      customConfig: {
        ...customConfig,
        [firstKey]: { kind: 'fs', path: tokensDir },
      } as unknown as SttCustomConfig,
      numThreads: 1,
      provider: ['qnn'],
    })
  );
  cases.push({
    name: 'qnn_engine_custom_folder_as_context_binary_is_invalid_argument',
    ok: !folder.created && folder.code === 'STT_INVALID_ARGUMENT',
    ...folder,
  });
  // The model type's own ONNX key next to the qnn* keys: the native mixing rule.
  const schema = await getCustomModelPathRequirements('stt', concreteType);
  const onnxKey = schema.fields.find(
    (f) => f.required && f.key !== 'tokens' && !f.key.startsWith('qnn')
  )?.key;
  const mixed = await createOutcome(() =>
    createStt({
      initMode: 'custom',
      modelType: concreteType,
      customConfig: {
        ...customConfig,
        ...(onnxKey ? { [onnxKey]: customConfig.tokens } : {}),
      } as unknown as SttCustomConfig,
      numThreads: 1,
      provider: ['qnn'],
    })
  );
  cases.push({
    name: 'qnn_engine_custom_qnn_and_onnx_keys_mixed_is_invalid_argument',
    ok:
      onnxKey !== undefined &&
      !mixed.created &&
      mixed.code === 'STT_INVALID_ARGUMENT',
    onnxKey,
    ...mixed,
  });

  if (android) {
    const dir = baseDir();
    await mkdir(dir).catch(() => undefined);
    const badCfg = `${dir}/qnn_bad_htp.cfg`;
    await writeFile(badCfg, 'htp_perf_mode=fast\n', 'utf8');
    const bad = await createOutcome(stt([`qnn:${badCfg}`]));
    cases.push({
      name: 'qnn_engine_bad_htp_perf_mode_is_options_rejected',
      ok: !bad.created && bad.reasons[0] === 'options_rejected',
      ...bad,
    });
  }

  // The device simulated as the pack's SoC (debuggable builds): the pre-check passes the SoC.
  try {
    const available =
      android &&
      (await setDebugQnnSimulation({
        soc: packSoc,
        manufacturer: 'QTI',
        api: 34,
      }));
    if (!available) {
      cases.push(
        skippedCase(
          'qnn_engine_simulated_snapdragon',
          'the QNN simulation is not available in this build'
        )
      );
    } else {
      const probe = await probeQnnRuntime();
      // Without libQnnSystem.so the pack's SoC cannot be read, without libQnnHtp.so (the
      // pre-check only loads it) the engine cannot be built: runtime_missing. With both, the
      // create loads the real runtime. Binaries that do not state their SoC: model_mismatch.
      const expectRuntimeMissing =
        runtimeMissing || probe.reason === 'library_missing';
      // A loaded libQnnHtp.so always exports its interface: symbol_missing here means the pinned
      // handle went stale (the library was unloaded under it).
      const probeSound = probe.reason !== 'symbol_missing';
      for (let i = 1; i <= repeat; i++) {
        const sim = await createOutcome(stt(['qnn']));
        cases.push({
          name: `qnn_engine_simulated_${packSoc}_create#${i}`,
          ok: binaryRefused
            ? !sim.created && sim.reasons[0] === 'model_mismatch'
            : expectRuntimeMissing
            ? !sim.created && sim.reasons[0] === 'runtime_missing'
            : probeSound &&
              (sim.created ||
                (sim.code === 'STT_PROVIDER_FAILED' &&
                  sim.reasons[0] === 'create_failed')),
          expected: expectRuntimeMissing
            ? 'runtime_missing'
            : 'create_failed (no HTP)',
          probe: probe.reason,
          probeMessage: probe.message,
          ...sim,
        });
      }
      if (!runtimeMissing && !binaryRefused) {
        await setDebugQnnSimulation({
          soc: otherQnnSoc(packSoc),
          manufacturer: 'QTI',
          api: 34,
        });
        const wrong = await createOutcome(stt(['qnn']));
        cases.push({
          name: 'qnn_engine_simulated_other_soc_is_model_mismatch',
          ok:
            !wrong.created &&
            wrong.reasons[0] === 'model_mismatch' &&
            wrong.attempts[0]!.includes(`for ${packSoc}`),
          ...wrong,
        });
      }
    }
  } finally {
    await setDebugQnnSimulation(null).catch(() => false);
  }

  // The process lives on and a CPU engine still works after the QNN attempts.
  const after = await createOutcome(() =>
    createStt({
      modelSource: onnx,
      quantization: 'int8',
      numThreads: 1,
      provider: 'cpu',
    })
  );
  cases.push({
    name: 'qnn_engine_cpu_engine_works_after_the_qnn_attempts',
    ok: after.created && after.executionProvider === 'cpu',
    ...after,
  });

  // A streaming QNN pack (createStreamingStt, streaming auto-detect).
  if (typeof p.streamingPackDir === 'string' && p.streamingPackDir.length > 0) {
    const sPack: FileSource = { kind: 'fs', path: p.streamingPackDir };
    const sHit = await detectModel(sPack);
    const sQnn = sHit.matched ? sHit.qnn : undefined;
    cases.push({
      name: 'qnn_engine_streaming_pack_detects_as_streaming',
      ok:
        sHit.matched &&
        sHit.isStreaming === true &&
        sQnn !== undefined &&
        sQnn.contextBinaries.length === 3,
      modelType: sHit.matched ? sHit.modelType : undefined,
      qnn: sQnn,
    });
    const streaming = (provider: ProviderRequest) => () =>
      createStreamingStt({
        modelSource: sPack,
        modelType: 'auto',
        enableEndpoint: false,
        provider,
      });
    const sReal = await createOutcome(streaming(['qnn']));
    cases.push({
      name: 'qnn_engine_streaming_qnn_follows_the_device',
      ok: !android
        ? sReal.reasons[0] === 'platform'
        : !device.eligible
        ? sReal.reasons[0] === 'model_mismatch'
        : sReal.created ||
          ['runtime_missing', 'model_mismatch', 'create_failed'].includes(
            sReal.reasons[0] ?? ''
          ),
      ...sReal,
    });
    const sCpu = await createOutcome(streaming('cpu'));
    cases.push({
      name: 'qnn_engine_streaming_cpu_on_the_pack_is_model_mismatch',
      ok: !sCpu.created && sCpu.reasons[0] === 'model_mismatch',
      ...sCpu,
    });
  }
  return cases;
}

async function providerChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const available = await getAvailableProviders();
  cases.push({
    name: 'providers_available_are_lower_case_and_have_cpu',
    ok:
      available.includes('cpu') &&
      available.every(
        (p) => p === p.toLowerCase() && !p.includes('provider')
      ) &&
      new Set(available).size === available.length &&
      (Platform.OS !== 'ios' || available.includes('coreml')) &&
      (Platform.OS !== 'android' || !available.includes('coreml')),
    available,
  });
  cases.push(...(await probeChecks()));
  cases.push(...(await qnnChecks()));
  cases.push(...(await forcedFailureChecks()));
  cases.push(...(await moduleAttemptChecks()));
  return cases;
}

/**
 * Model of the end-of-stream check: Kroko has the largest encoder chunk (T = 141 frames, so an
 * input of less than 1.415 s never reached its encoder before the SDK padded the end of the
 * audio). It is not bundled: like the provider checks it is read from
 * `provider-models/<id>` next to `release-checks/`. Only a missing model directory skips the
 * check; any other failure fails it.
 */
const STREAMING_STT_TAIL_MODEL =
  'sherpa-onnx-streaming-zipformer-en-kroko-2025-08-06';

type LivePayload = Record<string, unknown>;

// Compare raw bridge events with live_event_payload_goldens.txt. The public callbacks
// normalize fields and suppress duplicate segment indices, which would hide wire errors.
function livePayloadShape(
  event: LivePayload,
  strings: string[],
  numbers: string[]
): boolean {
  return (
    Object.keys(event).length === strings.length + numbers.length &&
    strings.every((key) => typeof event[key] === 'string') &&
    numbers.every((key) => Number.isFinite(event[key]))
  );
}

function observeLivePayloads(textId: string, segmentId?: string) {
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  const partials: LivePayload[] = [];
  const commits: LivePayload[] = [];
  const segments: LivePayload[] = [];
  const subscriptions = [
    emitter.addListener('pipelineLiveTextPartial', (raw: unknown) => {
      const e = raw as LivePayload;
      if (e?.liveBufferId === textId) partials.push(e);
    }),
    emitter.addListener('pipelineLiveTextSegmentAppended', (raw: unknown) => {
      const e = raw as LivePayload;
      if (e?.liveBufferId === textId) commits.push(e);
    }),
  ];
  if (segmentId) {
    subscriptions.push(
      emitter.addListener('pipelineLiveSegmentAppended', (raw: unknown) => {
        const e = raw as LivePayload;
        if (e?.segmentBufferId === segmentId) segments.push(e);
      })
    );
  }
  return {
    remove() {
      for (const subscription of subscriptions) subscription.remove();
    },
    async checks(prefix: string): Promise<CaseResult[]> {
      const info = await getPipelineTextBufferInfo(textId);
      if (info.kind !== 'liveTextBuffer') throw new Error('Expected live text');
      const count = segmentId
        ? await getLiveSegmentBufferSegmentCount(segmentId)
        : 0;
      const records =
        segmentId && count
          ? await getLiveSegmentBufferSegments(segmentId, 0, count)
          : [];
      // Completion can beat main-queue delivery. Wait for the final events, then
      // leave the listeners up for late duplicates from a second emit path.
      for (let i = 0; i < 100; i++) {
        if (
          partials[partials.length - 1]?.revision === info.revision &&
          commits.length >= info.segmentCount &&
          segments.length >= count
        )
          break;
        await sleep(20);
      }
      await sleep(100);
      const revisions = partials.map((e) => e.revision);
      const indices = commits.map((e) => e.segmentIndex);
      const rows: CaseResult[] = [
        {
          name: `${prefix}_text_partial_payload`,
          ok:
            partials.length > 0 &&
            partials.every((e) =>
              livePayloadShape(
                e,
                ['liveBufferId', 'source'],
                ['utf16Length', 'revision']
              )
            ),
          observed: partials.length,
        },
        {
          name: `${prefix}_text_partial_revisions_strictly_increasing`,
          ok:
            revisions.length > 0 &&
            revisions.every(
              (r, i) =>
                typeof r === 'number' && r > (i ? Number(revisions[i - 1]) : 0)
            ),
          revisions,
        },
        {
          name: `${prefix}_text_partial_final_revision`,
          ok:
            revisions.length > 0 &&
            revisions[revisions.length - 1] === info.revision,
          revision: info.revision,
          last: revisions[revisions.length - 1],
        },
        {
          name: `${prefix}_text_segment_appended_payload`,
          ok:
            commits.length > 0 &&
            commits.every((e) =>
              livePayloadShape(
                e,
                ['liveBufferId', 'source'],
                ['totalSegments', 'segmentIndex', 'utf16Length']
              )
            ),
          observed: commits.length,
        },
        {
          name: `${prefix}_text_segment_appended_once_per_commit`,
          ok:
            info.segmentCount > 0 &&
            indices.length === info.segmentCount &&
            indices.every((_, i) => indices.includes(i)),
          expected: info.segmentCount,
          indices,
        },
      ];
      if (segmentId) {
        rows.push(
          {
            name: `${prefix}_segment_appended_payload`,
            ok:
              segments.length > 0 &&
              segments.every((e) => {
                const record = records.find((r) => r.id === e.segmentId);
                return (
                  record !== undefined &&
                  livePayloadShape(
                    e,
                    [
                      'segmentBufferId',
                      'segmentId',
                      'kind',
                      'sourceAudioBufferId',
                      'reason',
                      'source',
                    ],
                    [
                      'segmentIndex',
                      'totalSegments',
                      'startSample',
                      'endSample',
                      'sampleRate',
                      'durationUs',
                      'createdAtMs',
                      ...(record.confidence == null ? [] : ['confidence']),
                    ]
                  )
                );
              }),
            observed: segments.length,
          },
          {
            name: `${prefix}_segment_appended_once_per_commit`,
            ok:
              count > 0 &&
              records.length === count &&
              segments.length === count &&
              records.every((r, i) =>
                segments.some(
                  (e) => e.segmentIndex === i && e.segmentId === r.id
                )
              ),
            expected: count,
            indices: segments.map((e) => e.segmentIndex),
          }
        );
      }
      return rows;
    },
  };
}

/** What a streaming STT session wrote for `pcm`. */
type StreamingSttRun = { text: string; segmentCount: number };

/**
 * Runs a streaming STT session over `pcm` (16 kHz mono). `enableEndpoint` is passed only when the
 * run sets it (omitted = the native default); `chunkSize` is the pipeline chunk (omitted = native).
 */
async function streamingSttRun(
  modelSource: FileSource,
  pcm: Float32Array,
  opts: {
    enableEndpoint?: boolean;
    chunkSize?: number;
    eventChecks?: CaseResult[];
  } = {}
): Promise<StreamingSttRun> {
  const engine = await createStreamingStt({
    modelSource,
    modelType: 'auto',
    ...(opts.enableEndpoint === undefined
      ? {}
      : { enableEndpoint: opts.enableEndpoint }),
  });
  let audioIn:
    | Awaited<ReturnType<typeof createEmptyLiveAudioBuffer>>
    | undefined;
  let textOut:
    | Awaited<ReturnType<typeof createEmptyLiveTextBuffer>>
    | undefined;
  let offline:
    | Awaited<ReturnType<typeof createOfflineTextBufferFromLive>>
    | undefined;
  let events: ReturnType<typeof observeLivePayloads> | undefined;
  try {
    audioIn = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      channelCount: 1,
    });
    textOut = await createEmptyLiveTextBuffer({
      maxSegments: 64,
      ...(opts.eventChecks
        ? { streamEvents: { partial: { enabled: true, minIntervalMs: 50 } } }
        : {}),
    });
    if (opts.eventChecks) events = observeLivePayloads(textOut.bufferId);
    const pipeline = await engine.transcribe(
      audioIn,
      textOut,
      opts.chunkSize === undefined ? undefined : { chunkSize: opts.chunkSize }
    );
    // 0.1 s pieces, as a recording would deliver them.
    for (let at = 0; at < pcm.length; at += 1600) {
      appendSamplesToLiveAudioBuffer(audioIn, pcm.slice(at, at + 1600), 16000);
    }
    await finalizeLiveAudioBuffer(audioIn);
    await pipeline.completed;
    await finalizeLiveTextBuffer(textOut);
    if (events && opts.eventChecks) {
      opts.eventChecks.push(...(await events.checks('stt_stream')));
      const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
      const stream = await native.getLiveTextBufferSegments(
        textOut.bufferId,
        0,
        64,
        { includeTokens: true, includeTimestamps: true }
      );
      opts.eventChecks.push({
        name: 'stt_stream_buffer_result_fields',
        ok:
          hasOnlyResultKeys(stream, ['segments']) &&
          Array.isArray(stream.segments) &&
          stream.segments.length > 0 &&
          stream.segments.every(
            (row: any) =>
              typeof row.text === 'string' &&
              Array.isArray(row.tokens) &&
              row.tokens.every((token: unknown) => typeof token === 'string') &&
              Array.isArray(row.timestampsUs) &&
              row.timestampsUs.every(Number.isSafeInteger) &&
              (!('startTimeUs' in row) || Number.isSafeInteger(row.startTimeUs))
          ),
      });
    }
    const liveInfo = await getPipelineTextBufferInfo(textOut);
    const segmentCount =
      liveInfo.kind === 'liveTextBuffer' ? liveInfo.segmentCount : 0;
    offline = await createOfflineTextBufferFromLive(textOut);
    const length = offline.info.utf16Length;
    return {
      text:
        length > 0
          ? await getOfflineTextBufferTextSlice(offline, 0, length)
          : '',
      segmentCount,
    };
  } finally {
    events?.remove();
    if (offline)
      await releasePipelineTextBuffer(offline).catch(() => undefined);
    if (textOut)
      await releasePipelineTextBuffer(textOut).catch(() => undefined);
    if (audioIn)
      await releasePipelineAudioBuffer(audioIn).catch(() => undefined);
    await engine.destroy().catch(() => undefined);
  }
}

/** The text a streaming STT session writes for `pcm`: no endpoint detection, chunk 3200. */
async function streamingSttTextOfPcm(
  modelPath: string,
  pcm: Float32Array
): Promise<string> {
  return (
    await streamingSttRun({ kind: 'fs', path: modelPath }, pcm, {
      enableEndpoint: false,
      chunkSize: 3200,
    })
  ).text;
}

/**
 * End of a streaming STT session, on the clip `TEST_AUDIO_FILES.EN_1` (its transcript ends with
 * "brothels"): the first 1.2 s (shorter than the encoder chunk of Kroko) gives text, the whole
 * clip keeps its last word, and a session that only got silence still ends with an empty text.
 * Without the zero padding the SDK appends before it ends the audio, the short input gave an
 * empty text and the long one lost its last words.
 */
async function streamingSttTailChecks(): Promise<CaseResult[]> {
  const names = [
    'stt_stream_short_input_gives_text',
    'stt_stream_whole_clip_keeps_last_word',
    'stt_stream_silence_only_gives_empty_text',
  ];
  const modelPath = `${baseDir()}/../provider-models/${STREAMING_STT_TAIL_MODEL}`;
  if (!(await exists(modelPath).catch(() => false))) {
    return names.map((name) =>
      skippedCase(name, `model not on the device (${STREAMING_STT_TAIL_MODEL})`)
    );
  }
  let clip: OfflineAudioBufferRef | undefined;
  try {
    clip = await createOfflineAudioBufferFromFile(
      fileSourceFromBundledPath(TEST_AUDIO_FILES.EN_1),
      { targetSampleRateHz: 16000 }
    );
    const all = getOfflineAudioBufferSamplesSlice(
      clip,
      0,
      clip.info.numSamples
    );
    const head = await streamingSttTextOfPcm(
      modelPath,
      all.slice(0, Math.min(Math.round(1.2 * 16000), all.length))
    );
    const whole = await streamingSttTextOfPcm(modelPath, all);
    const silence = await streamingSttTextOfPcm(
      modelPath,
      new Float32Array(2 * 16000)
    );
    return [
      {
        name: names[0]!,
        ok: head.trim().length > 0,
        model: STREAMING_STT_TAIL_MODEL,
        head,
      },
      {
        name: names[1]!,
        ok: whole.toLowerCase().includes('brothel'),
        model: STREAMING_STT_TAIL_MODEL,
        whole,
      },
      {
        name: names[2]!,
        ok: silence.trim().length === 0,
        model: STREAMING_STT_TAIL_MODEL,
        silence,
      },
    ];
  } finally {
    if (clip) await releasePipelineAudioBuffer(clip).catch(() => undefined);
  }
}

/**
 * STT model options (parsed once in shared native code with their types kept), on the bundled
 * Whisper tiny:
 * - `tailPaddings: 12345678` (a number the old text round trip turned into 1 on Android) creates the
 *   engine and it transcribes the clip;
 * - an empty block `whisper: {}` is the same as none (the transcript equals a run without a block);
 * - a value of the wrong type, an integer option that is not a whole number (1.5), a whole number
 *   outside the 32-bit range and an array value reject the init with `STT_INVALID_ARGUMENT` that
 *   names the key.
 * The large-number row is a smoke test only (the engine accepts it and runs): that the value arrives
 * unchanged is proven by the host test `stt_model_options_host_test` (seed 123456789).
 */
async function sttModelOptionsChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const modelSource = getBundledModelFileSource('sherpa-onnx-whisper-tiny');
  const transcribeClip = async (modelOptions: any): Promise<string> => {
    const engine = await createStt({
      modelSource,
      quantization: 'int8',
      modelOptions,
    });
    let clip: OfflineAudioBufferRef | undefined;
    let textOut:
      | Awaited<ReturnType<typeof createEmptyOfflineTextBuffer>>
      | undefined;
    try {
      clip = await createOfflineAudioBufferFromFile(
        fileSourceFromBundledPath(TEST_AUDIO_FILES.EN_1),
        { targetSampleRateHz: 16000 }
      );
      textOut = await createEmptyOfflineTextBuffer();
      await engine.transcribe(clip, textOut);
      if (modelOptions === undefined) {
        const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
        const id = textOut.bufferId;
        const tokens = await native.getOfflineTextBufferTokensSlice(id, 0, 64);
        const times = await native.getOfflineTextBufferTimestampsSlice(
          id,
          0,
          64
        );
        const durations = await native.getOfflineTextBufferDurationsSlice(
          id,
          0,
          64
        );
        const labels = [
          await native.getOfflineTextBufferLang(id),
          await native.getOfflineTextBufferEmotion(id),
          await native.getOfflineTextBufferEvent(id),
        ];
        cases.push({
          name: 'stt_offline_buffer_result_fields',
          ok:
            Array.isArray(tokens) &&
            tokens.every((token: unknown) => typeof token === 'string') &&
            Array.isArray(times) &&
            times.every(Number.isSafeInteger) &&
            Array.isArray(durations) &&
            durations.every(Number.isSafeInteger) &&
            labels.every((label) => typeof label === 'string'),
        });
      }
      const info = await getPipelineTextBufferInfo(textOut);
      const length = info.kind === 'offlineTextBuffer' ? info.utf16Length : 0;
      return length > 0
        ? await getOfflineTextBufferTextSlice(textOut, 0, length)
        : '';
    } finally {
      if (textOut)
        await releasePipelineTextBuffer(textOut).catch(() => undefined);
      if (clip) await releasePipelineAudioBuffer(clip).catch(() => undefined);
      await engine.destroy().catch(() => undefined);
    }
  };
  const rejection = async (modelOptions: any) => {
    try {
      await transcribeClip(modelOptions);
      return { code: 'resolved', message: '' };
    } catch (e) {
      return {
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      };
    }
  };
  try {
    // Smoke only: the host test proves the value fidelity of large whole numbers.
    const large = await transcribeClip({ whisper: { tailPaddings: 12345678 } });
    cases.push({
      name: 'stt_model_options_large_whole_number_smoke',
      ok: large.trim().length > 0,
      text: large,
    });
    const none = await transcribeClip(undefined);
    const empty = await transcribeClip({ whisper: {} });
    cases.push({
      name: 'stt_model_options_empty_block_is_the_same_as_none',
      ok: none.trim().length > 0 && empty === none,
      text: empty,
      textWithoutBlock: none,
    });
  } catch (e) {
    cases.push({
      name: 'stt_model_options_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  }
  const wrongType = await rejection({ whisper: { tailPaddings: 'many' } });
  cases.push({
    name: 'stt_model_options_wrong_type_rejects_the_init',
    ok:
      wrongType.code === 'STT_INVALID_ARGUMENT' &&
      wrongType.message.includes('tailPaddings'),
    ...wrongType,
  });
  const fractional = await rejection({ whisper: { tailPaddings: 1.5 } });
  cases.push({
    name: 'stt_model_options_fractional_integer_rejects_the_init',
    ok:
      fractional.code === 'STT_INVALID_ARGUMENT' &&
      fractional.message.includes('tailPaddings') &&
      fractional.message.includes('must be a whole number'),
    ...fractional,
  });
  const arrayValue = await rejection({ whisper: { language: ['en'] } });
  cases.push({
    name: 'stt_model_options_array_value_rejects_the_init',
    ok:
      arrayValue.code === 'STT_INVALID_ARGUMENT' &&
      arrayValue.message.includes('language') &&
      arrayValue.message.includes('unsupported value type'),
    ...arrayValue,
  });
  const outOfRange = await rejection({ whisper: { tailPaddings: 3e9 } });
  cases.push({
    name: 'stt_model_options_out_of_range_rejects_the_init',
    ok:
      outOfRange.code === 'STT_INVALID_ARGUMENT' &&
      outOfRange.message.includes('tailPaddings'),
    ...outOfRange,
  });
  return cases;
}

/** The streaming model of the default-endpoint rows: on the device as an asset and in `provider-models`. */
const STREAMING_STT_DEFAULTS_MODEL =
  'sherpa-onnx-streaming-zipformer-en-20M-2023-02-17-mobile';

/**
 * Streaming defaults owned by the shared native code (the same values on both platforms):
 * - a session created without `enableEndpoint` commits a segment at the pause between two
 *   utterances (clip, 2 s of silence, clip: at least two segments), and the same input with
 *   `enableEndpoint: false` stays one segment;
 * - a pipeline `chunkSize` of 0 (and a negative one) uses the native default and still gives text;
 *   a chunkSize that is not a whole number (1.5) or above 30 s of audio rejects the start with
 *   `STT_INVALID_ARGUMENT`;
 * - a keyword spotting session started with `chunkSize: 0` or `-1` runs to its end (it used to
 *   allocate a zero-length drain buffer on Android), within a timeout, and a fractional one rejects
 *   the start with `KWS_INVALID_ARGUMENT`.
 */
async function onlineSttDefaultsChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const providerPath = `${baseDir()}/../provider-models/${STREAMING_STT_DEFAULTS_MODEL}`;
  const modelSource: FileSource = (await exists(providerPath).catch(
    () => false
  ))
    ? { kind: 'fs', path: providerPath }
    : getBundledModelFileSource(STREAMING_STT_DEFAULTS_MODEL);
  let clip: OfflineAudioBufferRef | undefined;
  try {
    clip = await createOfflineAudioBufferFromFile(
      fileSourceFromBundledPath(TEST_AUDIO_FILES.EN_1),
      { targetSampleRateHz: 16000 }
    );
    const all = getOfflineAudioBufferSamplesSlice(
      clip,
      0,
      clip.info.numSamples
    );
    const speech = all.slice(0, Math.min(Math.round(4 * 16000), all.length));
    // 3 s of silence between the two utterances: longer than every endpoint rule needs.
    const twice = new Float32Array(speech.length * 2 + 3 * 16000);
    twice.set(speech, 0);
    twice.set(speech, speech.length + 3 * 16000);
    const byDefault = await streamingSttRun(modelSource, twice, {
      eventChecks: cases,
    });
    const noEndpoint = await streamingSttRun(modelSource, twice, {
      enableEndpoint: false,
    });
    cases.push({
      name: 'stt_stream_default_endpoint_commits_at_the_pause',
      ok: byDefault.segmentCount >= 2 && noEndpoint.segmentCount === 1,
      model: STREAMING_STT_DEFAULTS_MODEL,
      defaultSegments: byDefault.segmentCount,
      noEndpointSegments: noEndpoint.segmentCount,
      text: byDefault.text,
    });
    for (const chunkSize of [0, -1]) {
      const run = await streamingSttRun(modelSource, speech, { chunkSize });
      cases.push({
        name: `stt_stream_chunk_size_${
          chunkSize < 0 ? 'negative' : 'zero'
        }_uses_the_default`,
        ok: run.text.trim().length > 0,
        model: STREAMING_STT_DEFAULTS_MODEL,
        text: run.text,
      });
    }
    for (const chunkSize of [1.5, 10_000_000]) {
      const rejected = await streamingSttRun(modelSource, speech, {
        chunkSize,
      }).then(
        () => 'resolved',
        (e) => `${codeOf(e)}`
      );
      cases.push({
        name: `stt_stream_chunk_size_${
          chunkSize === 1.5 ? 'fractional' : 'above_30s'
        }_rejects_the_start`,
        ok: rejected.startsWith('STT_INVALID_ARGUMENT'),
        model: STREAMING_STT_DEFAULTS_MODEL,
        result: rejected,
      });
    }
  } catch (e) {
    cases.push({
      name: 'stt_stream_defaults_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    if (clip) await releasePipelineAudioBuffer(clip).catch(() => undefined);
  }

  // KWS: a chunkSize of 0 / -1 runs to its end (within 20 s, so a stuck worker fails the row
  // instead of hanging the run); a fractional one rejects the start.
  const kwsRun = async (chunkSize: number): Promise<string> => {
    let kws: Awaited<ReturnType<typeof createKws>> | undefined;
    let audioIn:
      | Awaited<ReturnType<typeof createEmptyLiveAudioBuffer>>
      | undefined;
    let textOut:
      | Awaited<ReturnType<typeof createEmptyLiveTextBuffer>>
      | undefined;
    let timer: ReturnType<typeof setTimeout> | undefined;
    try {
      kws = await createKws({
        modelSource: getBundledModelFileSource(
          'sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20'
        ),
      });
      audioIn = await createEmptyLiveAudioBuffer({
        sampleRate: 16000,
        channelCount: 1,
      });
      textOut = await createEmptyLiveTextBuffer({ maxSegments: 16 });
      const pipeline = await kws.spot(audioIn, textOut, { chunkSize });
      for (let at = 0; at < 10; at++) {
        appendSamplesToLiveAudioBuffer(audioIn, new Float32Array(1600), 16000);
      }
      await finalizeLiveAudioBuffer(audioIn);
      const outcome = await Promise.race([
        pipeline.completed.then(() => 'completed'),
        new Promise<string>((resolve) => {
          timer = setTimeout(() => resolve('timeout'), 20000);
        }),
      ]);
      if (outcome === 'timeout') await pipeline.stop().catch(() => undefined);
      return outcome;
    } catch (e) {
      return codeOf(e);
    } finally {
      if (timer !== undefined) clearTimeout(timer);
      if (textOut)
        await releasePipelineTextBuffer(textOut).catch(() => undefined);
      if (audioIn)
        await releasePipelineAudioBuffer(audioIn).catch(() => undefined);
      await kws?.destroy().catch(() => undefined);
    }
  };
  for (const chunkSize of [0, -1]) {
    const outcome = await kwsRun(chunkSize);
    cases.push({
      name: `kws_chunk_size_${
        chunkSize < 0 ? 'negative' : 'zero'
      }_runs_to_its_end`,
      ok: outcome === 'completed',
      result: outcome,
    });
  }
  const kwsFractional = await kwsRun(1.5);
  cases.push({
    name: 'kws_chunk_size_fractional_rejects_the_start',
    ok: kwsFractional === 'KWS_INVALID_ARGUMENT',
    result: kwsFractional,
  });
  return cases;
}

/**
 * The shared STT init (one C++ resolve and two lease registries, offline and streaming, for both
 * platforms), on the bundled Whisper tiny (offline) and the streaming zipformer:
 * - an init with no option, and with every public option set once (a negative `hotwordsScore`
 *   passes through), loads;
 * - an option that is not usable (not whole, negative dither) rejects with `STT_INVALID_ARGUMENT`;
 * - a re-init with an invalid option keeps the old engine usable (resolved before any release);
 * - a re-init whose load fails releases first and leaves the id without an engine: every use
 *   (`setSttConfig`, `transcribe`, a live start, a streaming pipeline start) answers
 *   `STT_INSTANCE_NOT_FOUND` (the streaming start no longer `STT_PIPELINE_INSTANCE_NOT_FOUND`),
 *   and a later successful init of the same id works again;
 * - a blank id is `STT_INVALID_ARGUMENT` (on an init too), an unknown id `STT_INSTANCE_NOT_FOUND`;
 * - `quantization` is honoured on an auto init (offline: the detect echoes the chosen files;
 *   streaming: the option is forwarded and the model loads with each preference);
 * - the effective options echo back (the offline init reports its decoding method), the offline
 *   text options are checked at init (`hotwordsFile` on a kind without hotwords and an unknown
 *   `modelingUnit` reject with `STT_INVALID_ARGUMENT`), `setConfig` rejects a value that is not
 *   usable with `STT_INVALID_ARGUMENT` and keeps a negative `blankPenalty`;
 * - every streaming option loads once.
 * The same codes on both platforms. The QNN rows (`qnn_engine_*`) keep their expectations.
 */
async function sttInitChecks(params: unknown): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const { streamingSttModelDirs } = (params ?? {}) as {
    streamingSttModelDirs?: Record<string, unknown>;
  };
  // The existing Zipformer rows cover transducers. Supply staged model dirs for the other families.
  for (const family of [
    'nemo_transducer',
    'paraformer',
    'zipformer2_ctc',
    'nemo_ctc',
    'tone_ctc',
  ]) {
    const name = `stt_stream_auto_${family}_init_and_release`;
    const path = streamingSttModelDirs?.[family];
    if (typeof path !== 'string' || path.trim().length === 0) {
      cases.push(
        skippedCase(name, `provide params.streamingSttModelDirs.${family}`)
      );
      continue;
    }
    try {
      const engine = await createStreamingStt({
        modelSource: { kind: 'fs', path },
        modelType: 'auto',
      });
      await engine.destroy();
      cases.push({ name, modelDir: path, ok: true });
    } catch (e) {
      cases.push({
        name,
        modelDir: path,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    }
  }
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  const offlineSource = getBundledModelFileSource('sherpa-onnx-whisper-tiny');
  const streamingPath = `${baseDir()}/../provider-models/${STREAMING_STT_DEFAULTS_MODEL}`;
  const streamingSource: FileSource = (await exists(streamingPath).catch(
    () => false
  ))
    ? { kind: 'fs', path: streamingPath }
    : getBundledModelFileSource(STREAMING_STT_DEFAULTS_MODEL);

  const load = async (name: string, extra: Record<string, unknown>) => {
    let engine: Awaited<ReturnType<typeof createStt>> | undefined;
    try {
      engine = await createStt({
        modelSource: offlineSource,
        quantization: 'int8',
        ...extra,
      } as Parameters<typeof createStt>[0]);
      cases.push({ name, ok: true });
    } catch (e) {
      cases.push({
        name,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  };
  const rejects = async (
    name: string,
    create: () => Promise<{ destroy(): Promise<void> }>,
    expected: string
  ) => {
    let code = 'resolved';
    let engine: { destroy(): Promise<void> } | undefined;
    try {
      engine = await create();
    } catch (e) {
      code = codeOf(e);
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
    cases.push({ name, ok: code === expected, got: code });
  };

  await load('stt_init_defaults_loads', {});
  const options: Array<[string, Record<string, unknown>]> = [
    ['num_threads', { numThreads: 2 }],
    ['provider', { provider: 'cpu' }],
    ['debug', { debug: true }],
    ['hotwords_score_negative', { hotwordsScore: -1.5 }],
    ['dither', { dither: 0.5 }],
  ];
  for (const [name, extra] of options) {
    await load(`stt_init_option_${name}_loads`, extra);
  }
  const invalid: Array<[string, Record<string, unknown>]> = [
    ['num_threads_not_whole', { numThreads: 1.5 }],
    ['negative_dither', { dither: -1 }],
  ];
  for (const [name, extra] of invalid) {
    await rejects(
      `stt_init_${name}_rejects`,
      () =>
        createStt({
          modelSource: offlineSource,
          quantization: 'int8',
          ...extra,
        } as Parameters<typeof createStt>[0]),
      'STT_INVALID_ARGUMENT'
    );
  }
  for (const [name, extra] of [
    ['num_threads_not_whole', { numThreads: 1.5 }],
    ['negative_dither', { dither: -1 }],
  ] as Array<[string, Record<string, unknown>]>) {
    await rejects(
      `stt_stream_init_${name}_rejects`,
      () =>
        createStreamingStt({
          modelSource: streamingSource,
          modelType: 'auto',
          ...extra,
        } as Parameters<typeof createStreamingStt>[0]),
      'STT_INVALID_ARGUMENT'
    );
  }

  // quantization is honoured on an auto init: the detect (the one the init runs) echoes the files
  // it picks; the init loads with each preference, offline and streaming.
  for (const [quant, fragment] of [
    ['int8', '.int8.'],
    ['fp32', ''],
  ] as const) {
    try {
      const detected = await detectSttModel(offlineSource, {
        modelType: 'auto',
        quantization: quant,
      });
      const encoder = String(
        (detected.paths as Record<string, string> | undefined)
          ?.whisperEncoder ?? ''
      );
      cases.push({
        name: `stt_init_quantization_${quant}_is_honoured_on_auto_init`,
        ok:
          encoder.length > 0 &&
          (quant === 'int8'
            ? encoder.includes(fragment)
            : !encoder.includes('.int8.')),
        encoder,
      });
    } catch (e) {
      cases.push({
        name: `stt_init_quantization_${quant}_is_honoured_on_auto_init`,
        ok: false,
        code: codeOf(e),
      });
    }
    await load(`stt_init_quantization_${quant}_loads`, { quantization: quant });
    let streamEngine:
      | Awaited<ReturnType<typeof createStreamingStt>>
      | undefined;
    try {
      streamEngine = await createStreamingStt({
        modelSource: streamingSource,
        modelType: 'auto',
        quantization: quant,
      } as Parameters<typeof createStreamingStt>[0]);
      cases.push({
        name: `stt_stream_init_quantization_${quant}_loads`,
        ok: true,
      });
    } catch (e) {
      cases.push({
        name: `stt_stream_init_quantization_${quant}_loads`,
        ok: false,
        code: codeOf(e),
      });
    } finally {
      await streamEngine?.destroy().catch(() => undefined);
    }
  }

  // Effective options: the offline init reports the decoding method it runs (no hotwords: greedy).
  // Hotwords on a model kind without hotwords, and an unknown modeling unit, are invalid options.
  const hotwordsFile = `${baseDir()}/stt-hotwords-check.txt`;
  await writeFile(hotwordsFile, 'hello world\n', 'utf8');
  try {
    const detected = await detectSttModel(offlineSource, {
      modelType: 'auto',
      quantization: 'int8',
    });
    const whisperPaths = (detected.paths ?? {}) as Record<string, string>;
    const echoOptions = (extra = {}) => ({
      initMode: 'custom',
      modelType: 'whisper',
      modelPaths: whisperPaths,
      ...extra,
    });
    const echoId = 'stt-init-echo-check';
    const echo = await native.initializeStt(echoId, echoOptions()).then(
      (r: { decodingMethod?: string }) => r,
      (e: unknown) => ({ decodingMethod: codeOf(e) })
    );
    cases.push({
      name: 'stt_init_effective_decoding_method_is_echoed',
      ok: echo.decodingMethod === 'greedy_search',
      got: echo.decodingMethod,
    });
    cases.push({
      name: 'stt_init_result_fields',
      ok: hasInitFields(echo, [
        'modelType',
        'decodingMethod',
        'detectedModels',
      ]),
    });
    const hotwordsOnWhisper = await native
      .initializeStt(echoId, echoOptions({ hotwordsFile }))
      .then(
        () => ({ code: 'resolved', message: '' }),
        (e: unknown) => ({
          code: codeOf(e),
          message: String((e as { message?: unknown })?.message ?? ''),
        })
      );
    // Resolved before any release: the engine of the id answers afterwards.
    const keptAfterHotwords = await outcome(native.setSttConfig(echoId, {}));
    cases.push({
      name: 'stt_init_hotwords_on_a_kind_without_hotwords_rejects',
      ok:
        hotwordsOnWhisper.code === 'STT_INVALID_ARGUMENT' &&
        hotwordsOnWhisper.message.includes('STT_HOTWORDS_UNSUPPORTED') &&
        keptAfterHotwords === 'resolved',
      hotwordsOnWhisper,
      keptAfterHotwords,
    });
    const unknownUnit = await outcome(
      native.initializeStt(echoId, echoOptions({ modelingUnit: 'phone' }))
    );
    cases.push({
      name: 'stt_init_unknown_modeling_unit_rejects',
      ok: unknownUnit === 'STT_INVALID_ARGUMENT',
      got: unknownUnit,
    });
    const missingFst = await outcome(
      native.initializeStt(
        echoId,
        echoOptions({ ruleFsts: '/nonexistent/stt-rule-check/itn.fst' })
      )
    );
    cases.push({
      name: 'stt_init_rule_fsts_missing_file_does_not_load',
      ok: missingFst !== 'resolved',
      got: missingFst,
    });
    // setConfig: a value that is not usable rejects; a negative blank penalty is a value.
    // The row has its own engine: a failed load of the rows above frees the id by design.
    const configId = 'stt-set-config-check';
    const configLoad = await outcome(
      native.initializeStt(configId, echoOptions())
    );
    const badConfig = await outcome(
      native.setSttConfig(configId, { maxActivePaths: 1.5 })
    );
    const negativeBlank = await outcome(
      native.setSttConfig(configId, { blankPenalty: -0.5 })
    );
    await native.destroyStt(configId).catch(() => undefined);
    cases.push({
      name: 'stt_set_config_invalid_value_rejects_and_negative_blank_penalty_passes',
      ok:
        configLoad === 'resolved' &&
        badConfig === 'STT_INVALID_ARGUMENT' &&
        negativeBlank === 'resolved',
      configLoad,
      badConfig,
      negativeBlank,
    });
    // A blank id on an init is an invalid argument (checked before the options).
    const blankInit = await outcome(native.initializeStt('  ', echoOptions()));
    cases.push({
      name: 'stt_init_blank_id_is_invalid_argument',
      ok: blankInit === 'STT_INVALID_ARGUMENT',
      got: blankInit,
    });
    // A destroy resolves at once (never busy): the id is gone for every later use, and a second
    // destroy of it is a no-op.
    const destroyed = await outcome(native.destroyStt(echoId));
    const afterDestroy = await outcome(native.setSttConfig(echoId, {}));
    const destroyedAgain = await outcome(native.destroyStt(echoId));
    cases.push({
      name: 'stt_destroy_resolves_at_once_and_the_id_is_gone',
      ok:
        destroyed === 'resolved' &&
        afterDestroy === 'STT_INSTANCE_NOT_FOUND' &&
        destroyedAgain === 'resolved',
      destroyed,
      afterDestroy,
      destroyedAgain,
    });
  } catch (e) {
    cases.push({
      name: 'stt_init_effective_options_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  }

  // Streaming: every public option once (the rule and the files that need a real FST are left out).
  const streamingOptions: Array<[string, Record<string, unknown>]> = [
    ['num_threads', { numThreads: 2 }],
    ['provider', { provider: 'cpu' }],
    ['debug', { debug: true }],
    ['enable_endpoint', { enableEndpoint: false }],
    ['decoding_method', { decodingMethod: 'greedy_search' }],
    ['max_active_paths', { maxActivePaths: 6 }],
    ['hotwords_score_negative', { hotwordsScore: -1.5 }],
    ['blank_penalty_negative', { blankPenalty: -0.5 }],
    ['dither', { dither: 0.5 }],
    ['modeling_unit', { modelingUnit: 'cjkchar' }],
    [
      'endpoint_rules',
      {
        endpointConfig: {
          rule1: {
            mustContainNonSilence: false,
            minTrailingSilenceMs: 2400,
            minUtteranceLengthMs: 0,
          },
          rule2: {
            mustContainNonSilence: true,
            minTrailingSilenceMs: 1200,
            minUtteranceLengthMs: 300,
          },
          rule3: {
            mustContainNonSilence: false,
            minTrailingSilenceMs: 0,
            minUtteranceLengthMs: 15000,
          },
        },
      },
    ],
    [
      'hotwords_file',
      {
        hotwordsFile: { kind: 'fs', path: hotwordsFile },
        decodingMethod: 'modified_beam_search',
      },
    ],
  ];
  for (const [name, extra] of streamingOptions) {
    let streamEngine:
      | Awaited<ReturnType<typeof createStreamingStt>>
      | undefined;
    try {
      streamEngine = await createStreamingStt({
        modelSource: streamingSource,
        modelType: 'auto',
        ...extra,
      } as Parameters<typeof createStreamingStt>[0]);
      cases.push({ name: `stt_stream_init_option_${name}_loads`, ok: true });
    } catch (e) {
      cases.push({
        name: `stt_stream_init_option_${name}_loads`,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      await streamEngine?.destroy().catch(() => undefined);
    }
  }
  for (const key of ['hotwordsFile', 'ruleFsts', 'ruleFars']) {
    await rejects(
      `stt_stream_init_${key}_string_rejects`,
      () =>
        createStreamingStt({
          modelSource: streamingSource,
          modelType: 'auto',
          [key]: hotwordsFile,
        } as unknown as Parameters<typeof createStreamingStt>[0]),
      'STT_INVALID_ARGUMENT'
    );
  }
  await rejects(
    'stt_stream_init_unknown_modeling_unit_rejects',
    () =>
      createStreamingStt({
        modelSource: streamingSource,
        modelType: 'auto',
        modelingUnit: 'phone',
      } as unknown as Parameters<typeof createStreamingStt>[0]),
    'STT_INVALID_ARGUMENT'
  );

  // Offline re-init: an invalid option keeps the old engine; a failed load leaves the id without one.
  let engine: Awaited<ReturnType<typeof createStt>> | undefined;
  try {
    const detected = await detectSttModel(offlineSource, {
      modelType: 'auto',
      quantization: 'int8',
    });
    const modelPaths = detected.paths;
    engine = await createStt({
      modelSource: offlineSource,
      quantization: 'int8',
    });
    const id = engine.instanceId;
    const custom = (paths: Record<string, string>, extra = {}) => ({
      initMode: 'custom',
      modelType: 'whisper',
      modelPaths: paths,
      ...extra,
    });
    const invalidReinit = await outcome(
      native.initializeStt(id, custom(modelPaths ?? {}, { numThreads: 1.5 }))
    );
    const keptAfterInvalid = await outcome(native.setSttConfig(id, {}));
    cases.push({
      name: 'stt_reinit_with_an_invalid_option_keeps_the_old_engine',
      ok:
        invalidReinit === 'STT_INVALID_ARGUMENT' &&
        keptAfterInvalid === 'resolved',
      invalidReinit,
      keptAfterInvalid,
    });

    const failed = await outcome(
      native.initializeStt(
        id,
        custom({
          whisperEncoder: '/nonexistent/stt-reinit-check/encoder.onnx',
          whisperDecoder: '/nonexistent/stt-reinit-check/decoder.onnx',
          tokens: '/nonexistent/stt-reinit-check/tokens.txt',
        })
      )
    );
    const config = await outcome(native.setSttConfig(id, {}));
    const run = await outcome(
      native.transcribe(id, 'off_missing', 'txt_off_missing')
    );
    const live = await outcome(
      native.startSttOfflineLivePipeline(
        id,
        'live_missing',
        'txt_live_missing',
        {
          attachedSegmentationEngineId: 'seg_missing',
          segmentLiveBufferId: 'seg_live_missing',
        }
      )
    );
    cases.push({
      name: 'stt_failed_reinit_leaves_the_instance_without_an_engine',
      ok:
        failed === 'STT_INIT_FAILED' &&
        config === 'STT_INSTANCE_NOT_FOUND' &&
        run === 'STT_INSTANCE_NOT_FOUND' &&
        live === 'STT_INSTANCE_NOT_FOUND',
      failed,
      config,
      run,
      live,
    });
    const again = await outcome(
      native.initializeStt(id, custom(modelPaths ?? {}))
    );
    const usable = await outcome(native.setSttConfig(id, {}));
    cases.push({
      name: 'stt_reinit_after_a_failed_one_loads_again',
      ok: again === 'resolved' && usable === 'resolved',
      again,
      usable,
    });
    const blank = await outcome(native.setSttConfig('  ', {}));
    const unknown = await outcome(native.setSttConfig('stt-never-created', {}));
    cases.push({
      name: 'stt_instance_codes_blank_is_invalid_unknown_is_not_found',
      ok:
        blank === 'STT_INVALID_ARGUMENT' &&
        unknown === 'STT_INSTANCE_NOT_FOUND',
      blank,
      unknown,
    });
  } catch (e) {
    cases.push({
      name: 'stt_reinit_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }

  // Streaming re-init: the same rules; a pipeline start is the use that shows the state.
  let stream: Awaited<ReturnType<typeof createStreamingStt>> | undefined;
  try {
    stream = await createStreamingStt({
      modelSource: streamingSource,
      modelType: 'auto',
    });
    const id = stream.instanceId;
    const detected = await detectSttModel(streamingSource, {
      modelType: 'auto',
    });
    const modelPaths = detected.paths;
    const modelType = detected.modelType;
    const custom = (paths: Record<string, string>, extra = {}) => ({
      initMode: 'custom',
      modelType,
      modelPaths: paths,
      ...extra,
    });
    const invalidReinit = await outcome(
      native.initializeStreamingStt(
        id,
        custom(modelPaths ?? {}, { numThreads: 1.5 })
      )
    );
    // The engine still answers: the start gets as far as its buffer check.
    const keptAfterInvalid = await outcome(
      native.startSttPipeline(id, 'live_missing', 'txt_live_missing', 0)
    );
    cases.push({
      name: 'stt_stream_reinit_with_an_invalid_option_keeps_the_old_engine',
      ok:
        invalidReinit === 'STT_INVALID_ARGUMENT' &&
        keptAfterInvalid !== 'STT_INSTANCE_NOT_FOUND' &&
        keptAfterInvalid !== 'STT_INVALID_ARGUMENT',
      invalidReinit,
      keptAfterInvalid,
    });
    const failed = await outcome(
      native.initializeStreamingStt(
        id,
        custom({
          encoder: '/nonexistent/stt-stream-reinit/encoder.onnx',
          decoder: '/nonexistent/stt-stream-reinit/decoder.onnx',
          joiner: '/nonexistent/stt-stream-reinit/joiner.onnx',
          tokens: '/nonexistent/stt-stream-reinit/tokens.txt',
        })
      )
    );
    const start = await outcome(
      native.startSttPipeline(id, 'live_missing', 'txt_live_missing', 0)
    );
    cases.push({
      name: 'stt_stream_failed_reinit_leaves_the_instance_without_an_engine',
      ok: failed === 'STT_INIT_FAILED' && start === 'STT_INSTANCE_NOT_FOUND',
      failed,
      start,
    });
    const init = native.initializeStreamingStt(id, custom(modelPaths ?? {}));
    const again = await outcome(init);
    cases.push({
      name: 'stt_stream_init_result_fields',
      ok: again === 'resolved' && hasInitFields(await init, []),
    });
    cases.push({
      name: 'stt_stream_reinit_after_a_failed_one_loads_again',
      ok: again === 'resolved',
      again,
    });
    const blank = await outcome(
      native.startSttPipeline('  ', 'live_missing', 'txt_live_missing', 0)
    );
    const unknown = await outcome(
      native.startSttPipeline(
        'stt-stream-never-created',
        'live_missing',
        'txt_live_missing',
        0
      )
    );
    const blankInit = await outcome(
      native.initializeStreamingStt('  ', custom(modelPaths ?? {}))
    );
    cases.push({
      name: 'stt_stream_init_blank_id_is_invalid_argument',
      ok: blankInit === 'STT_INVALID_ARGUMENT',
      got: blankInit,
    });
    cases.push({
      name: 'stt_stream_instance_codes_blank_is_invalid_unknown_is_not_found',
      ok:
        blank === 'STT_INVALID_ARGUMENT' &&
        unknown === 'STT_INSTANCE_NOT_FOUND',
      blank,
      unknown,
    });
  } catch (e) {
    cases.push({
      name: 'stt_stream_reinit_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await stream?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * The shared TTS init and generation options (one C++ resolve and one lease registry for both
 * platforms), on the bundled piper VITS (lessac low):
 * - an init with no option, and with every public option set once, loads; the engine echoes
 *   `acceptsText` and its sample rate;
 * - an option that is not usable (not whole, negative, wrong type) rejects with
 *   `TTS_INVALID_ARGUMENT`; `quantization` is honoured on an auto init (a pack without that file
 *   answers a coded failure on both platforms, never a silent default);
 * - a re-init with an invalid option leaves the old engine usable (resolved before any release);
 * - a re-init whose load fails releases first and leaves the id without an engine: every use
 *   (`getTtsSampleRate`, `updateTtsParams`, `synthesizeTts`, a live start) answers
 *   `TTS_INSTANCE_NOT_FOUND`, and a
 *   later successful init of the same id works again; a blank id is `TTS_INVALID_ARGUMENT`;
 * - a re-init while a synthesis runs (started by its first progress event, not by a clock) waits
 *   for it (the run holds a lease) or answers `TTS_INSTANCE_BUSY`, and the synthesis ends
 *   normally: no use after free; a destroy during a synthesis resolves at once, the synthesis
 *   finishes, and a later use is `TTS_INSTANCE_NOT_FOUND`;
 * - an update never stops a live pipeline: it is `TTS_INSTANCE_BUSY` at once while one runs; a
 *   destroy ends that pipeline as stopped;
 * - quantization on an auto init is deterministic: a temporary copy of the bundled piper pack
 *   with the real model as `model.int8.onnx` and a 1-byte `model.onnx` loads with
 *   `quantization: 'int8'` and fails (`TTS_INIT_FAILED`) without it;
 * - generation options: `silenceScale` + `lang` on the plain path and an `extra` with numbers
 *   resolve; a `silenceScale` / `speed` / `numSteps` / `lengthScale` out of range is
 *   `TTS_INVALID_ARGUMENT`; `numSteps` on VITS is `TTS_NUM_STEPS_UNSUPPORTED`; `silenceScale` is
 *   observable (a longer value gives longer audio on multi-sentence text), per call and at init.
 * The same codes on both platforms.
 */
async function ttsInitChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  const source = getBundledModelFileSource('vits-piper-en_US-lessac-low');
  // A piper pack has no text frontend of its own, and the app bundle is read-only: the engines
  // that take plain text get the bundled en-US lexicon (an auto init: option `lexicon`; a custom
  // init: `modelPaths.lexicon`), the same on both platforms.
  const enUsLexicon = bundledEnUsTtsLexicon();
  const enUsLexiconPath = await resolveFileSource(enUsLexicon, 'dir');

  const load = async (name: string, extra: Record<string, unknown>) => {
    let engine: Awaited<ReturnType<typeof createTts>> | undefined;
    try {
      engine = await createTts({
        modelSource: source,
        modelType: 'vits',
        ...extra,
      } as Parameters<typeof createTts>[0]);
      const sampleRate = await engine.getSampleRate();
      cases.push({
        name,
        ok: sampleRate > 0,
        sampleRate,
        acceptsText: engine.acceptsText,
      });
    } catch (e) {
      cases.push({
        name,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  };
  const rejects = async (
    name: string,
    create: () => Promise<{ destroy(): Promise<void> }>,
    expected: string[]
  ) => {
    let code = 'resolved';
    let engine: { destroy(): Promise<void> } | undefined;
    try {
      engine = await create();
    } catch (e) {
      code = codeOf(e);
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
    cases.push({ name, ok: expected.includes(code), got: code });
  };

  await load('tts_init_defaults_loads', {});
  const options: Array<[string, Record<string, unknown>]> = [
    ['num_threads', { numThreads: 2 }],
    ['provider', { provider: 'cpu' }],
    ['debug', { debug: true }],
    ['silence_scale', { silenceScale: 0.5 }],
    ['max_num_sentences', { maxNumSentences: 2 }],
    [
      'noise_and_length_scales',
      {
        modelOptions: {
          vits: { noiseScale: 0.5, noiseScaleW: 0.6, lengthScale: 1.1 },
        },
      },
    ],
  ];
  for (const [name, extra] of options) {
    await load(`tts_init_option_${name}_loads`, extra);
  }
  const invalid: Array<[string, Record<string, unknown>]> = [
    ['num_threads_not_whole', { numThreads: 1.5 }],
    ['negative_silence_scale', { silenceScale: -1 }],
    ['zero_silence_scale', { silenceScale: 0 }],
    ['too_large_silence_scale', { silenceScale: 11 }],
    ['negative_length_scale', { modelOptions: { vits: { lengthScale: -1 } } }],
    ['zero_length_scale', { modelOptions: { vits: { lengthScale: 0 } } }],
  ];
  for (const [name, extra] of invalid) {
    await rejects(
      `tts_init_${name}_rejects`,
      () =>
        createTts({
          modelSource: source,
          modelType: 'vits',
          ...extra,
        } as Parameters<typeof createTts>[0]),
      ['TTS_INVALID_ARGUMENT']
    );
  }
  // Through the public API: the TypeScript builder checks the shape of the option (a string for a
  // number) before the call, the same on both platforms (iOS codegen would drop it unseen).
  const wrongType = await outcome(
    createTts({
      initMode: 'custom',
      modelType: 'vits',
      customConfig: {
        ttsModel: { kind: 'fs', path: '/x.onnx' },
        tokens: { kind: 'fs', path: '/t.txt' },
      },
      numThreads: 'two',
    } as unknown as Parameters<typeof createTts>[0])
  );
  cases.push({
    name: 'tts_init_wrong_type_rejects',
    ok: wrongType === 'TTS_INVALID_ARGUMENT',
    got: wrongType,
  });
  // Quantization reaches the detection of an auto init (on both platforms): a temporary copy of the
  // bundled pack holds the real model as model.int8.onnx and a 1-byte model.onnx. With 'int8' the
  // int8 file is chosen and loads; without it the 1-byte model.onnx is chosen and the init fails.
  const quantRoot = `${baseDir()}/tts-quantization-pack`;
  try {
    const detectedPack = await detectTtsModel(source, { modelType: 'vits' });
    const realModel = detectedPack.paths?.ttsModel;
    if (!realModel) throw new Error('the bundled pack has no model path');
    const packDir = realModel.slice(0, realModel.lastIndexOf('/'));
    await unlink(quantRoot).catch(() => undefined);
    await mkdir(quantRoot);
    // Everything of the pack but its model (tokens, the espeak data, ...), by a readDir loop.
    const copyTree = async (from: string, to: string, top: boolean) => {
      for (const entry of await readDir(from)) {
        if (top && entry.name.endsWith('.onnx')) continue;
        if (entry.isDirectory()) {
          await mkdir(`${to}/${entry.name}`);
          await copyTree(entry.path, `${to}/${entry.name}`, false);
        } else {
          await copyFile(entry.path, `${to}/${entry.name}`);
        }
      }
    };
    await copyTree(packDir, quantRoot, true);
    await copyFile(realModel, `${quantRoot}/model.int8.onnx`);
    await writeFile(`${quantRoot}/model.onnx`, 'x', 'utf8');
    const quantSource = { kind: 'fs', path: quantRoot } as FileSource;
    let int8: string = 'resolved';
    let plain: string = 'resolved';
    let int8Engine: Awaited<ReturnType<typeof createTts>> | undefined;
    let plainEngine: Awaited<ReturnType<typeof createTts>> | undefined;
    try {
      int8Engine = await createTts({
        modelSource: quantSource,
        modelType: 'vits',
        quantization: 'int8',
      });
      if ((await int8Engine.getSampleRate()) <= 0) int8 = 'no sample rate';
    } catch (e) {
      int8 = codeOf(e);
    } finally {
      await int8Engine?.destroy().catch(() => undefined);
    }
    try {
      // With no preference the largest file wins (model.int8.onnx); fp32 asks for the 1-byte
      // model.onnx, which is not a model.
      plainEngine = await createTts({
        modelSource: quantSource,
        modelType: 'vits',
        quantization: 'fp32',
      });
    } catch (e) {
      plain = codeOf(e);
    } finally {
      await plainEngine?.destroy().catch(() => undefined);
    }
    cases.push({
      name: 'tts_init_quantization_is_honoured_on_auto_init',
      ok: int8 === 'resolved' && plain === 'TTS_INIT_FAILED',
      int8,
      fp32: plain,
    });
  } catch (e) {
    cases.push({
      name: 'tts_init_quantization_is_honoured_on_auto_init',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await unlink(quantRoot).catch(() => undefined);
  }

  // Re-init: an invalid option keeps the old engine; a failed load leaves the id without one.
  let engine: Awaited<ReturnType<typeof createTts>> | undefined;
  try {
    const detected = await detectTtsModel(source, { modelType: 'vits' });
    const modelPaths = { ...(detected.paths ?? {}), lexicon: enUsLexiconPath };
    engine = await createTts({
      modelSource: source,
      modelType: 'vits',
      lexicon: enUsLexicon,
    });
    const id = engine.instanceId;
    const custom = (paths: Record<string, string>, extra = {}) => ({
      initMode: 'custom',
      modelType: 'vits',
      modelPaths: paths,
      ...extra,
    });
    const invalidReinit = await outcome(
      native.initializeTts(id, custom(modelPaths ?? {}, { numThreads: 1.5 }))
    );
    const keptAfterInvalid = await outcome(native.getTtsSampleRate(id));
    cases.push({
      name: 'tts_reinit_with_an_invalid_option_keeps_the_old_engine',
      ok:
        invalidReinit === 'TTS_INVALID_ARGUMENT' &&
        keptAfterInvalid === 'resolved',
      invalidReinit,
      keptAfterInvalid,
    });

    const failed = await outcome(
      native.initializeTts(
        id,
        custom({
          ttsModel: '/nonexistent/tts-reinit-check/model.onnx',
          tokens: '/nonexistent/tts-reinit-check/tokens.txt',
        })
      )
    );
    const rate = await outcome(native.getTtsSampleRate(id));
    const speakers = await outcome(native.getTtsNumSpeakers(id));
    const update = await outcome(native.updateTtsParams(id, 1, 1, 1));
    const run = await outcome(
      native.synthesizeTts(id, 'txt_off_missing', 'off_missing', {})
    );
    const live = await outcome(
      native.startTtsOfflineLivePipeline(
        id,
        'txt_live_missing',
        'live_missing',
        {
          attachedSegmentationEngineId: 'seg_missing',
          segmentLiveBufferId: 'seg_live_missing',
        }
      )
    );
    cases.push({
      name: 'tts_failed_reinit_leaves_the_instance_without_an_engine',
      ok:
        failed === 'TTS_INIT_FAILED' &&
        rate === 'TTS_INSTANCE_NOT_FOUND' &&
        speakers === 'TTS_INSTANCE_NOT_FOUND' &&
        update === 'TTS_INSTANCE_NOT_FOUND' &&
        run === 'TTS_INSTANCE_NOT_FOUND' &&
        live === 'TTS_INSTANCE_NOT_FOUND',
      failed,
      rate,
      speakers,
      update,
      run,
      live,
    });
    const again = await outcome(
      native.initializeTts(id, custom(modelPaths ?? {}))
    );
    const usable = await outcome(native.getTtsSampleRate(id));
    cases.push({
      name: 'tts_reinit_after_a_failed_one_loads_again',
      ok: again === 'resolved' && usable === 'resolved',
      again,
      usable,
    });
    // A custom init built from the paths of a detect gives the engine of the auto init (same
    // paths, same text frontend): acceptsText is the same after it.
    const autoAcceptsText = engine.acceptsText;
    const customResult: any = await native
      .initializeTts(id, custom(modelPaths ?? {}))
      .catch((e: unknown) => ({ code: codeOf(e) }));
    cases.push({
      name: 'tts_init_result_fields',
      ok: hasInitFields(customResult, [
        'detectedModels',
        'sampleRate',
        'numSpeakers',
        'acceptsText',
      ]),
    });
    cases.push({
      name: 'tts_custom_init_from_detected_paths_keeps_accepts_text',
      ok:
        customResult?.success === true &&
        customResult.acceptsText === autoAcceptsText,
      autoAcceptsText,
      customAcceptsText: customResult?.acceptsText,
      detectedPathKeys: Object.keys(modelPaths ?? {}).join(','),
      detectedLexicon:
        (modelPaths as Record<string, string> | undefined)?.lexicon ?? '',
    });
    const blank = await outcome(native.getTtsSampleRate('  '));
    const unknown = await outcome(native.getTtsSampleRate('tts-never-created'));
    cases.push({
      name: 'tts_instance_codes_blank_is_invalid_unknown_is_not_found',
      ok:
        blank === 'TTS_INVALID_ARGUMENT' &&
        unknown === 'TTS_INSTANCE_NOT_FOUND',
      blank,
      unknown,
    });

    // A synthesis with an operationId has a cancel hook (template v2.5): a re-init or a destroy during it
    // cancels it (it rejects TTS_CANCELLED, never finishes), the re-init then succeeds at once and
    // nothing is freed under the run. The re-init and the destroy start at the first progress event of
    // the synthesis, not after a clock.
    const sampleRate = await engine.getSampleRate();
    const longText = 'The quick brown fox jumps over the lazy dog. '.repeat(40);
    const idOf = (buffer: unknown) => (buffer as any).bufferId ?? buffer;
    const settled = (p: Promise<string>) =>
      p.then((code) => ({ code, at: Date.now() }));
    const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
    const duringSynthesis = async (
      targetId: string,
      action: () => Promise<string>
    ) => {
      const textBuf = await createOfflineTextBufferFromText(longText);
      const audioBuf = await createEmptyOfflineAudioBuffer(sampleRate);
      const operationId = `tts_release_check_${Date.now()}`;
      const state: { triggered?: ReturnType<typeof settled> } = {};
      let synthesisSettledAt = 0;
      const subscription = emitter.addListener(
        'ttsGenerateProgress',
        (event: any) => {
          if (event?.operationId === operationId && !state.triggered) {
            state.triggered = settled(action());
          }
        }
      );
      try {
        const synthesis = await settled(
          outcome(
            native.synthesizeTts(targetId, idOf(textBuf), idOf(audioBuf), {
              operationId,
            })
          )
        );
        synthesisSettledAt = synthesis.at;
        const performed = state.triggered ? await state.triggered : undefined;
        return {
          synthesis,
          action: performed,
          synthesisSettledAt,
          started: state.triggered !== undefined,
        };
      } finally {
        subscription.remove();
        await releasePipelineTextBuffer(textBuf).catch(() => undefined);
        await releasePipelineAudioBuffer(audioBuf).catch(() => undefined);
      }
    };
    const reinitRun = await duringSynthesis(id, () =>
      outcome(native.initializeTts(id, custom(modelPaths ?? {})))
    );
    const afterReinit = await outcome(native.getTtsSampleRate(id));
    cases.push({
      name: 'tts_reinit_during_a_synthesis_cancels_it_and_succeeds',
      ok:
        reinitRun.started &&
        reinitRun.synthesis.code === 'TTS_CANCELLED' &&
        reinitRun.action?.code === 'resolved' &&
        afterReinit === 'resolved',
      started: reinitRun.started,
      synthesis: reinitRun.synthesis.code,
      reinit: reinitRun.action?.code,
      after: afterReinit,
    });

    // A destroy during a synthesis resolves at once and cancels it (TTS_CANCELLED, deterministic); the
    // engine is freed when the cancelled run ends; a later use of the id is TTS_INSTANCE_NOT_FOUND.
    const doomed = await createTts({
      modelSource: source,
      modelType: 'vits',
      lexicon: enUsLexicon,
    });
    try {
      const destroyRun = await duringSynthesis(doomed.instanceId, () =>
        outcome(native.destroyTts(doomed.instanceId))
      );
      const laterUse = await outcome(
        native.getTtsSampleRate(doomed.instanceId)
      );
      cases.push({
        name: 'tts_destroy_during_a_synthesis_resolves_at_once_and_cancels_it',
        ok:
          destroyRun.started &&
          destroyRun.action?.code === 'resolved' &&
          destroyRun.action.at <= destroyRun.synthesisSettledAt &&
          destroyRun.synthesis.code === 'TTS_CANCELLED' &&
          laterUse === 'TTS_INSTANCE_NOT_FOUND',
        started: destroyRun.started,
        destroy: destroyRun.action?.code,
        destroyBeforeSynthesisEnd:
          destroyRun.action !== undefined &&
          destroyRun.action.at <= destroyRun.synthesisSettledAt,
        synthesis: destroyRun.synthesis.code,
        laterUse,
      });
    } finally {
      await doomed.destroy().catch(() => undefined);
    }

    // Generation options: the same parser on every platform.
    const generate = async (
      name: string,
      generationOptions: Record<string, unknown>,
      expected: string
    ) => {
      const text = await createOfflineTextBufferFromText('Hello there.');
      const audio = await createEmptyOfflineAudioBuffer(sampleRate);
      try {
        const got = await outcome(
          native.synthesizeTts(
            id,
            (text as any).bufferId ?? text,
            (audio as any).bufferId ?? audio,
            generationOptions
          )
        );
        cases.push({ name, ok: got === expected, got, expected });
      } finally {
        await releasePipelineTextBuffer(text).catch(() => undefined);
        await releasePipelineAudioBuffer(audio).catch(() => undefined);
      }
    };
    await generate(
      'tts_generate_silence_scale_and_lang_resolve',
      { silenceScale: 0.5, lang: 'en' },
      'resolved'
    );
    await generate(
      'tts_generate_extra_numbers_resolve',
      { extra: { temperature: 0.5, seed: 7, flag: true } },
      'resolved'
    );
    await generate(
      'tts_generate_negative_silence_scale_rejects',
      { silenceScale: -1 },
      'TTS_INVALID_ARGUMENT'
    );
    for (const [name, rangeOptions] of [
      ['zero_speed', { speed: 0 }],
      ['zero_silence_scale', { silenceScale: 0 }],
      ['too_large_silence_scale', { silenceScale: 11 }],
      ['zero_num_steps', { numSteps: 0 }],
    ] as Array<[string, Record<string, unknown>]>) {
      await generate(
        `tts_generate_${name}_rejects`,
        rangeOptions,
        'TTS_INVALID_ARGUMENT'
      );
    }
    await generate(
      'tts_generate_num_steps_on_vits_is_unsupported',
      { numSteps: 4 },
      'TTS_NUM_STEPS_UNSUPPORTED'
    );
    const updated = await outcome(
      engine.updateParams({
        modelType: 'vits',
        modelOptions: { vits: { lengthScale: 1.2 } },
      })
    );
    cases.push({
      name: 'tts_update_params_reinits_from_the_same_request',
      ok: updated === 'resolved',
      got: updated,
    });

    // silenceScale is observable: multi-sentence text is longer with 3 than with 0.2, per call and
    // at init (the init level also applies to a call with `extra`, which takes the GenerationConfig path).
    const sentences =
      'Hello there. How are you today. I am fine thank you. See you soon. Have a nice day. Goodbye for now.';
    const lengthWith = async (
      targetId: string,
      generationOptions: Record<string, unknown>
    ): Promise<number> => {
      const text = await createOfflineTextBufferFromText(sentences);
      const audio = await createEmptyOfflineAudioBuffer(sampleRate);
      try {
        const result = await native.synthesizeTts(
          targetId,
          idOf(text),
          idOf(audio),
          generationOptions
        );
        const info = await getPipelineAudioBufferInfo(idOf(audio));
        if (targetId === id && generationOptions.silenceScale === 3) {
          cases.push({
            name: 'tts_generation_buffer_result_fields',
            ok:
              result == null &&
              info.sampleRate === sampleRate &&
              Number.isSafeInteger(info.numSamples) &&
              info.numSamples > 0,
          });
        }
        return info.numSamples ?? 0;
      } finally {
        await releasePipelineTextBuffer(text).catch(() => undefined);
        await releasePipelineAudioBuffer(audio).catch(() => undefined);
      }
    };
    const margin = sampleRate / 4;
    const callLong = await lengthWith(id, { silenceScale: 3 });
    const callShort = await lengthWith(id, { silenceScale: 0.2 });
    cases.push({
      name: 'tts_silence_scale_per_call_changes_the_output_length',
      ok: callShort > 0 && callLong > callShort + margin,
      callLong,
      callShort,
    });
    const initLong = await createTts({
      modelSource: source,
      modelType: 'vits',
      lexicon: enUsLexicon,
      silenceScale: 3,
    });
    const initShort = await createTts({
      modelSource: source,
      modelType: 'vits',
      lexicon: enUsLexicon,
      silenceScale: 0.2,
    });
    try {
      for (const [path, generationOptions] of [
        ['plain', {}],
        ['extra', { extra: { temperature: 0.5 } }],
      ] as Array<[string, Record<string, unknown>]>) {
        // Silence is only scaled where the audio has a pause of 0.2 s or more, which the model
        // does not always produce: an attempt without one is repeated (a bug never differs).
        let longer = 0;
        let shorter = 0;
        for (let attempt = 0; attempt < 4; attempt++) {
          longer = await lengthWith(initLong.instanceId, generationOptions);
          shorter = await lengthWith(initShort.instanceId, generationOptions);
          if (longer > shorter + margin) break;
        }
        cases.push({
          name: `tts_init_silence_scale_changes_the_output_length_on_the_${path}_path`,
          ok: shorter > 0 && longer > shorter + margin,
          longer,
          shorter,
        });
      }
    } finally {
      await initLong.destroy().catch(() => undefined);
      await initShort.destroy().catch(() => undefined);
    }

    // An update never stops a live pipeline: it is busy at once while one runs; a destroy of the
    // instance ends that pipeline as stopped (no error).
    const liveCleanup: Array<() => Promise<unknown>> = [];
    const liveCompletions = new Map<
      string,
      { reason: string; errorCode?: string }
    >();
    const liveSubscription = emitter.addListener(
      'streamingPipelineCompleted',
      (event: any) => {
        if (typeof event?.pipelineId === 'string') {
          liveCompletions.set(event.pipelineId, {
            reason: String(event.reason),
            errorCode:
              typeof event.errorCode === 'string' ? event.errorCode : undefined,
          });
        }
      }
    );
    try {
      const textIn = await prepareStarterBuffer(
        'text',
        'valid',
        sampleRate,
        liveCleanup
      );
      const segIn = await prepareStarterBuffer(
        'seg',
        'valid',
        sampleRate,
        liveCleanup
      );
      const audioOut = await prepareStarterBuffer(
        'audio',
        'valid',
        sampleRate,
        liveCleanup
      );
      const started = await native.startTtsOfflineLivePipeline(
        id,
        textIn,
        audioOut,
        {
          attachedSegmentationEngineId: CONTRACT_SEG_ENGINE_ID,
          segmentLiveBufferId: segIn,
        }
      );
      const pipelineId: string = started.pipelineId;
      const updateWhileLive = await outcome(
        native.updateTtsParams(id, 1, 1, 1)
      );
      const usableWhileLive = await outcome(native.getTtsSampleRate(id));
      const destroyWhileLive = await outcome(native.destroyTts(id));
      let ended: { reason: string; errorCode?: string } | undefined;
      for (let i = 0; i < 50 && !ended; i++) {
        ended = liveCompletions.get(pipelineId);
        if (!ended) await new Promise((resolve) => setTimeout(resolve, 100));
      }
      const afterDestroy = await outcome(native.getTtsSampleRate(id));
      cases.push({
        name: 'tts_update_refuses_while_a_live_pipeline_runs_and_a_destroy_stops_it',
        ok:
          updateWhileLive === 'TTS_INSTANCE_BUSY' &&
          usableWhileLive === 'resolved' &&
          destroyWhileLive === 'resolved' &&
          ended?.reason === 'stopped' &&
          afterDestroy === 'TTS_INSTANCE_NOT_FOUND',
        updateWhileLive,
        usableWhileLive,
        destroyWhileLive,
        ended: ended
          ? `${ended.reason} ${ended.errorCode ?? ''}`.trim()
          : 'no end',
        afterDestroy,
      });
    } finally {
      liveSubscription.remove();
      for (const c of liveCleanup.reverse()) await c().catch(() => undefined);
    }
  } catch (e) {
    cases.push({
      name: 'tts_reinit_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * The shared VAD init (one C++ resolve and one lease registry for both platforms), with the
 * bundled silero_vad_v5:
 * - an init with no option, and with every public option set once, loads;
 * - the window the engine runs with is the resolved one: a 1 s offline buffer takes 32 windows
 *   with the default window of silero_vad and with an explicit windowSize 512 (silero v5 takes
 *   only 512 at 16 kHz, so no other window can be shown with the bundled model);
 * - an option that is not usable (not whole, negative) rejects with `VAD_INVALID_ARGUMENT`;
 * - quantization is a per-file preference on an auto init (int8 is not in the bundled folder: the detection falls back to the file it has);
 * - a re-init with an invalid option leaves the old engine usable (resolved before any release);
 * - a re-init whose load fails releases first and leaves the id without an engine: every use
 *   (isSpeechDetected, runVadOffline, a pipeline start) answers `VAD_INSTANCE_NOT_FOUND`, and a
 *   later successful init of the same id works again; a blank id is `VAD_INVALID_ARGUMENT`.
 * The same codes on both platforms.
 */
async function vadInitChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const source = getBundledModelFileSource('silero_vad_v5');
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  const load = async (name: string, extra: Record<string, unknown>) => {
    let engine: Awaited<ReturnType<typeof createStreamingVad>> | undefined;
    try {
      engine = await createStreamingVad({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createStreamingVad>[0]);
      const speech = await engine.isSpeechDetected();
      cases.push({ name, ok: speech === false });
    } catch (e) {
      cases.push({
        name,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  };
  const rejects = async (
    name: string,
    extra: Record<string, unknown>,
    expected: string,
    messageHas?: string
  ) => {
    let code = 'resolved';
    let message = '';
    let engine: Awaited<ReturnType<typeof createStreamingVad>> | undefined;
    try {
      engine = await createStreamingVad({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createStreamingVad>[0]);
    } catch (e) {
      code = codeOf(e);
      message = e instanceof Error ? e.message : String(e);
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
    cases.push({
      name,
      ok:
        code === expected &&
        (messageHas === undefined || message.includes(messageHas)),
      got: code,
      message,
    });
  };

  await load('vad_init_defaults_loads', {});
  const options: Array<[string, Record<string, unknown>]> = [
    [
      'runtime_options',
      {
        runtimeOptions: {
          sileroVad: {
            scoreThreshold: 0.4,
            minSpeechDurationMs: 200,
            minSilenceDurationMs: 300,
            maxSpeechDurationMs: 6500,
            windowSize: 512,
          },
        },
      },
    ],
    ['sample_rate', { sampleRate: 16000 }],
    ['num_threads', { numThreads: 2 }],
    ['provider_cpu', { provider: 'cpu' }],
    ['debug', { debug: true }],
    ['num_threads_below_one_is_the_default', { numThreads: 0 }],
  ];
  for (const [name, extra] of options) {
    await load(`vad_init_option_${name}_loads`, extra);
  }

  // The effective window, seen through the windows an offline run of 1 s takes.
  const audio = await createOfflineAudioBufferFromSamples(
    new Float32Array(16000).fill(0.01),
    16000
  );
  const segOuts: Array<{ bufferId: string }> = [];
  try {
    for (const [windowSize, windows] of [
      [undefined, 32],
      [512, 32],
    ] as const) {
      let engine: Awaited<ReturnType<typeof createStreamingVad>> | undefined;
      let chunks: unknown = 'no run';
      try {
        engine = await createStreamingVad({
          modelSource: source,
          ...(windowSize === undefined
            ? {}
            : { runtimeOptions: { sileroVad: { windowSize } } }),
        });
        // A fresh output per run: a run fills its segment output once.
        const segOut = await createEmptyOfflineSegmentBuffer();
        segOuts.push(segOut);
        const summary = await native.runVadOffline(
          engine.instanceId,
          audio.bufferId,
          segOut.bufferId,
          {}
        );
        chunks = summary?.chunksProcessed;
      } catch (e) {
        chunks = codeOf(e);
      } finally {
        await engine?.destroy().catch(() => undefined);
      }
      cases.push({
        name: `vad_init_window_${
          windowSize ?? 'default'
        }_is_the_effective_window`,
        ok: chunks === windows,
        chunks,
        expected: windows,
      });
    }
  } finally {
    for (const segOut of segOuts) {
      await releasePipelineSegmentBuffer(segOut as any).catch(() => undefined);
    }
    await releasePipelineAudioBuffer(audio).catch(() => undefined);
  }

  const invalid: Array<[string, Record<string, unknown>]> = [
    ['num_threads_not_whole', { numThreads: 1.5 }],
    ['sample_rate_not_whole', { sampleRate: 16000.5 }],
    [
      'window_size_not_whole',
      { runtimeOptions: { sileroVad: { windowSize: 511.5 } } },
    ],
    [
      'negative_threshold',
      { runtimeOptions: { sileroVad: { scoreThreshold: -0.1 } } },
    ],
    [
      'negative_duration',
      { runtimeOptions: { sileroVad: { minSilenceDurationMs: -1 } } },
    ],
  ];
  for (const [name, extra] of invalid) {
    await rejects(`vad_init_${name}_rejects`, extra, 'VAD_INVALID_ARGUMENT');
  }
  // int8 is not in the bundled folder: the detection falls back per file to the file it has.
  await load('vad_init_quantization_missing_in_the_pack_falls_back_per_file', {
    quantization: 'int8',
  });

  // Re-init: an invalid option keeps the old engine; a failed load leaves the id without one.
  let engine: Awaited<ReturnType<typeof createStreamingVad>> | undefined;
  try {
    const detected = await detectVadModel(source, { modelType: 'auto' });
    const modelPath = detected.paths?.model;
    engine = await createStreamingVad({ modelSource: source });
    const id = engine.instanceId;
    const invalidReinit = await outcome(
      native.initializeVad(id, {
        initMode: 'custom',
        modelType: 'silero_vad',
        modelPaths: { model: modelPath ?? '/missing.onnx' },
        numThreads: 1.5,
      })
    );
    const keptAfterInvalid = await outcome(native.isVadSpeechDetected(id));
    cases.push({
      name: 'vad_reinit_with_an_invalid_option_keeps_the_old_engine',
      ok:
        invalidReinit === 'VAD_INVALID_ARGUMENT' &&
        keptAfterInvalid === 'resolved',
      invalidReinit,
      keptAfterInvalid,
    });

    const failed = await outcome(
      native.initializeVad(id, {
        initMode: 'custom',
        modelType: 'silero_vad',
        modelPaths: { model: '/nonexistent/vad-reinit-check/silero.onnx' },
      })
    );
    const speech = await outcome(native.isVadSpeechDetected(id));
    const offline = await outcome(
      native.runVadOffline(id, 'off_missing', 'seg_off_missing', {})
    );
    const start = await outcome(
      native.startVadPipeline(id, 'live_missing', 'seg_live_missing', {})
    );
    cases.push({
      name: 'vad_failed_reinit_leaves_the_instance_without_an_engine',
      ok:
        failed === 'VAD_INIT_FAILED' &&
        speech === 'VAD_INSTANCE_NOT_FOUND' &&
        offline === 'VAD_INSTANCE_NOT_FOUND' &&
        start === 'VAD_INSTANCE_NOT_FOUND',
      failed,
      speech,
      offline,
      start,
    });
    let again = 'no model path';
    if (modelPath) {
      const init = native.initializeVad(id, {
        initMode: 'custom',
        modelType: 'silero_vad',
        modelPaths: { model: modelPath },
      });
      again = await outcome(init);
      const result = again === 'resolved' ? await init : null;
      cases.push({
        name: 'vad_init_result_omits_success',
        ok:
          omitsSuccess(result) &&
          hasOnlyResultKeys(result, ['executionProvider', 'providerAttempts']),
      });
    }
    const usable = await outcome(native.isVadSpeechDetected(id));
    cases.push({
      name: 'vad_reinit_after_a_failed_one_loads_again',
      ok: again === 'resolved' && usable === 'resolved',
      again,
      usable,
    });
    const blank = await outcome(native.isVadSpeechDetected('  '));
    const unknown = await outcome(
      native.isVadSpeechDetected('vad-never-created')
    );
    cases.push({
      name: 'vad_instance_codes_blank_is_invalid_unknown_is_not_found',
      ok:
        blank === 'VAD_INVALID_ARGUMENT' &&
        unknown === 'VAD_INSTANCE_NOT_FOUND',
      blank,
      unknown,
    });
  } catch (e) {
    cases.push({
      name: 'vad_reinit_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * What the shared init checks of a module drive (punctuation, enhancement, separation, speaker
 * embedding): the bundled model, the public init options and a use of an instance by id.
 */
type ModuleInitSpec = {
  /** Case-name prefix (`punctuation_offline`). */
  prefix: string;
  /** The module code prefix (`PUNCTUATION`). */
  codePrefix: string;
  /** Creates an engine through the public API; `extra` is merged over the bundled model source. */
  create: (extra: Record<string, unknown>) => Promise<{
    instanceId: string;
    managerId?: string;
    destroy(): Promise<void>;
  }>;
  resultChecks?: (
    native: any,
    id: string,
    managerId?: string
  ) => Promise<CaseResult[]>;
  /** A use of the instance by id through the native module; resolves on a usable engine. */
  use: (native: any, id: string) => Promise<unknown>;
  /** A native re-init of the id with a custom model path (`extra` is merged over the options). */
  nativeInit: (
    native: any,
    id: string,
    extra: Record<string, unknown>,
    modelPath: string
  ) => Promise<unknown>;
  /** The path of the bundled model file the custom re-init loads. */
  modelPath: () => Promise<string | undefined>;
  /** Public init options, each loads once. */
  options: Array<[string, Record<string, unknown>]>;
  /** Options that are not usable: `<CODE>_INVALID_ARGUMENT`. */
  invalid: Array<[string, Record<string, unknown>]>;
  /** The quantization option of an auto init whose pack has no such variant: it falls back to the pack's file. */
  quantization: Record<string, unknown>;
  /** The quantization option that matches a file of the bundled pack: the init resolves (positive echo). */
  quantizationHit?: Record<string, unknown>;
  /**
   * An offline run on a real buffer that takes a while (not a getter); resolves when the run
   * finished. Drives the destroy and re-init rows during an in-flight run.
   */
  longRun?: (native: any, id: string) => Promise<unknown>;
  /**
   * The `cursorStarters()` name of the module's live pipeline: its worker ends `stopped` when the
   * engine is destroyed or re-initialized under it.
   */
  liveStarter?: string;
  /** The module's engine also owns a speaker embedding manager (speaker identification). */
  hasManager?: boolean;
  /**
   * The module's run has a cancel hook (template v2.5: offline diarization, OCR). A destroy and a
   * re-init during it cancel it: the run ends with `<CODE>_CANCELLED`, deterministically (never
   * "finishes or is cancelled"), and the re-init succeeds at once instead of waiting for it. Without
   * a hook the run finishes on its lease and a re-init waits for it or answers busy.
   */
  cancellableRun?: boolean;
};

/** The completion reasons of the streaming pipelines, from the completion event. */
function watchPipelineCompletions() {
  const reasons = new Map<string, string>();
  const subscription = new NativeEventEmitter(
    NativeModules.SherpaOnnx as any
  ).addListener('streamingPipelineCompleted', (event: any) => {
    if (typeof event?.pipelineId === 'string') {
      reasons.set(event.pipelineId, String(event.reason));
    }
  });
  return {
    /** The reason a pipeline ended with, waiting up to `ms` for its event. */
    async reasonOf(
      pipelineId: string,
      ms = 10000
    ): Promise<string | undefined> {
      const end = Date.now() + ms;
      while (Date.now() < end && !reasons.has(pipelineId)) await sleep(50);
      return reasons.get(pipelineId);
    },
    remove: () => subscription.remove(),
  };
}

/** A mono noise buffer of `seconds` at `rate` for a run that takes a while. */
function noiseBuffer(rate: number, seconds: number) {
  const samples = new Float32Array(rate * seconds);
  for (let i = 0; i < samples.length; i++) {
    samples[i] =
      0.2 * Math.sin(i * 0.05) * Math.sin(i * 0.0007) +
      (0.01 * ((i * 7919) % 13)) / 13;
  }
  return createOfflineAudioBufferFromSamples(samples, rate, {
    targetSampleRateHz: rate,
  });
}

/**
 * The init rules every migrated module shares, on one bundled model: an init with no option and
 * with each public option loads; an option that is not usable rejects with `<MOD>_INVALID_ARGUMENT`;
 * quantization falls back per file on an auto init (a missing variant loads the file that is there);
 * a re-init with an invalid option keeps the old engine;
 * a re-init whose load fails leaves the id without an engine (every use `<MOD>_INSTANCE_NOT_FOUND`)
 * and a later init works; a blank id is `<MOD>_INVALID_ARGUMENT`, an unknown one
 * `<MOD>_INSTANCE_NOT_FOUND`; a destroy that comes during a use resolves at once (never
 * `<MOD>_INSTANCE_BUSY`) and every later use is `<MOD>_INSTANCE_NOT_FOUND`. Same codes on both
 * platforms.
 */
async function moduleInitChecks(spec: ModuleInitSpec): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const name = (suffix: string) => `${spec.prefix}_${suffix}`;
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  const attempt = async (extra: Record<string, unknown>) => {
    let engine: Awaited<ReturnType<ModuleInitSpec['create']>> | undefined;
    try {
      engine = await spec.create(extra);
      return { code: 'resolved', message: '' };
    } catch (e) {
      return {
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      };
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  };
  const loads = async (caseName: string, extra: Record<string, unknown>) => {
    const r = await attempt(extra);
    cases.push({ name: caseName, ok: r.code === 'resolved', ...r });
  };

  await loads(name('init_defaults_loads'), {});
  for (const [option, extra] of spec.options) {
    await loads(name(`init_option_${option}_loads`), extra);
  }
  for (const [option, extra] of spec.invalid) {
    const r = await attempt(extra);
    cases.push({
      name: name(`init_${option}_rejects`),
      ok: r.code === `${spec.codePrefix}_INVALID_ARGUMENT`,
      got: r.code,
      message: r.message,
    });
  }
  // The requested variant is not in the pack: the pick falls back per file to the file that
  // is there, so the init loads (a request is a preference, never a reason to fail).
  const quantization = await attempt(spec.quantization);
  cases.push({
    name: name('init_quantization_is_honoured_on_auto_init'),
    ok: quantization.code === 'resolved',
    got: quantization.code,
    message: quantization.message,
  });

  if (spec.quantizationHit) {
    const hit = await attempt(spec.quantizationHit);
    cases.push({
      name: name('init_quantization_matching_the_pack_loads'),
      ok: hit.code === 'resolved',
      got: hit.code,
      message: hit.message,
    });
  }

  let engine: Awaited<ReturnType<ModuleInitSpec['create']>> | undefined;
  try {
    const modelPath = await spec.modelPath();
    engine = await spec.create({});
    const id = engine.instanceId;
    if (!modelPath) {
      cases.push(
        skippedCase(name('reinit'), 'no model path of the bundled pack')
      );
      return cases;
    }
    const invalidReinit = await outcome(
      spec.nativeInit(native, id, { numThreads: 1.5 }, modelPath)
    );
    const keptAfterInvalid = await outcome(spec.use(native, id));
    cases.push({
      name: name('reinit_with_an_invalid_option_keeps_the_old_engine'),
      ok:
        invalidReinit === `${spec.codePrefix}_INVALID_ARGUMENT` &&
        keptAfterInvalid === 'resolved',
      invalidReinit,
      keptAfterInvalid,
    });

    const failed = await outcome(
      spec.nativeInit(native, id, {}, '/nonexistent/init-check/model.onnx')
    );
    const afterFailed = await outcome(spec.use(native, id));
    cases.push({
      name: name('failed_reinit_leaves_the_instance_without_an_engine'),
      ok:
        failed === `${spec.codePrefix}_INIT_FAILED` &&
        afterFailed === `${spec.codePrefix}_INSTANCE_NOT_FOUND`,
      failed,
      afterFailed,
    });
    const init = spec.nativeInit(native, id, {}, modelPath);
    const again = await outcome(init);
    const fields = initFields[spec.prefix];
    if (fields) {
      const result = again === 'resolved' ? await init : null;
      cases.push({
        name: name('init_result_fields'),
        ok: hasInitFields(result, fields),
        keys: Object.keys(result ?? {}),
      });
    } else if (spec.codePrefix === 'ALIGNMENT') {
      const result: any = again === 'resolved' ? await init : null;
      cases.push({
        name: name('init_result_fields'),
        ok:
          result?.hasModel === true &&
          result.instanceId === id &&
          hasOnlyResultKeys(result, [
            'instanceId',
            'hasModel',
            'executionProvider',
            'providerAttempts',
            ...(result.vocabPath === undefined ? [] : ['vocabPath']),
          ]),
      });
    }
    if (
      spec.codePrefix === 'PUNCTUATION' ||
      spec.codePrefix === 'LANGUAGE_ID'
    ) {
      const result = again === 'resolved' ? await init : null;
      cases.push({
        name: name('init_result_has_success'),
        ok:
          result !== null &&
          typeof result === 'object' &&
          'success' in result &&
          result.success === true,
      });
      if (spec.codePrefix === 'LANGUAGE_ID' && again === 'resolved') {
        cases.push(...(await languageIdResultChecks(native, id)));
      }
    }
    if (spec.resultChecks && again === 'resolved') {
      try {
        cases.push(...(await spec.resultChecks(native, id, engine.managerId)));
      } catch (e) {
        cases.push({
          name: name('result_setup'),
          ok: false,
          code: codeOf(e),
          message: e instanceof Error ? e.message : String(e),
        });
      }
    }
    const usable = await outcome(spec.use(native, id));
    cases.push({
      name: name('reinit_after_a_failed_one_loads_again'),
      ok: again === 'resolved' && usable === 'resolved',
      again,
      usable,
    });
    const blank = await outcome(spec.use(native, '  '));
    const unknown = await outcome(
      spec.use(native, `${spec.prefix}-never-created`)
    );
    cases.push({
      name: name('instance_codes_blank_is_invalid_unknown_is_not_found'),
      ok:
        blank === `${spec.codePrefix}_INVALID_ARGUMENT` &&
        unknown === `${spec.codePrefix}_INSTANCE_NOT_FOUND`,
      blank,
      unknown,
    });

    // A destroy during a use resolves at once and is never busy; later uses find no engine.
    const running = outcome(spec.use(native, id));
    const destroyed = await outcome(engine.destroy());
    await running;
    const after = await outcome(spec.use(native, id));
    cases.push({
      name: name('destroy_during_a_use_resolves_and_later_uses_find_no_engine'),
      ok:
        destroyed === 'resolved' &&
        after === `${spec.codePrefix}_INSTANCE_NOT_FOUND`,
      destroyed,
      after,
    });
    engine = undefined;

    if (spec.longRun) {
      cases.push(
        ...(await runningUseRows(spec, name, outcome, native, modelPath))
      );
    }
    if (spec.liveStarter) {
      cases.push(
        ...(await liveWorkerRows(spec, name, outcome, native, modelPath))
      );
    }
  } catch (e) {
    cases.push({
      name: name('reinit_setup'),
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * A destroy and a re-init while an offline run holds the engine (a real buffer, not a getter): the
 * destroy resolves at once and the run still finishes; a re-init waits for the run and then
 * succeeds, or answers `<MOD>_INSTANCE_BUSY` (nothing released), and the engine is usable after.
 */
async function runningUseRows(
  spec: ModuleInitSpec,
  name: (suffix: string) => string,
  outcome: (p: Promise<unknown>) => Promise<string>,
  native: any,
  modelPath: string
): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const run = spec.longRun!;
  let engine: Awaited<ReturnType<ModuleInitSpec['create']>> | undefined;
  try {
    engine = await spec.create({});
    const id = engine.instanceId;
    let endedAt = 0;
    const running = outcome(run(native, id)).then((r) => {
      endedAt = Date.now();
      return r;
    });
    await sleep(150);
    const startedDestroy = Date.now();
    const runEndedBeforeDestroy = endedAt !== 0;
    const destroyed = await outcome(engine.destroy());
    const destroyMs = Date.now() - startedDestroy;
    const ran = await running;
    const after = await outcome(spec.use(native, id));
    cases.push({
      name: name(
        spec.cancellableRun === true
          ? 'destroy_during_a_run_resolves_at_once_and_cancels_the_run'
          : 'destroy_during_a_run_resolves_at_once_and_the_run_finishes'
      ),
      ok:
        !runEndedBeforeDestroy &&
        destroyed === 'resolved' &&
        destroyMs < 2000 &&
        // Deterministic: a cancellable run is cancelled, any other run finishes on its lease.
        ran ===
          (spec.cancellableRun === true
            ? `${spec.codePrefix}_CANCELLED`
            : 'resolved') &&
        endedAt >= startedDestroy &&
        after === `${spec.codePrefix}_INSTANCE_NOT_FOUND`,
      runEndedBeforeDestroy,
      destroyed,
      destroyMs,
      ran,
      after,
    });
    engine = undefined;

    engine = await spec.create({});
    const id2 = engine.instanceId;
    const running2 = outcome(run(native, id2));
    await sleep(150);
    const reinit = await outcome(spec.nativeInit(native, id2, {}, modelPath));
    const ran2 = await running2;
    const usable = await outcome(spec.use(native, id2));
    cases.push({
      name: name(
        spec.cancellableRun === true
          ? 'reinit_during_a_run_cancels_it_and_succeeds'
          : 'reinit_during_a_run_waits_then_succeeds_or_is_busy'
      ),
      ok:
        spec.cancellableRun === true
          ? reinit === 'resolved' &&
            ran2 === `${spec.codePrefix}_CANCELLED` &&
            usable === 'resolved'
          : (reinit === 'resolved' ||
              reinit === `${spec.codePrefix}_INSTANCE_BUSY`) &&
            ran2 === 'resolved' &&
            usable === 'resolved',
      reinit,
      ran2,
      usable,
    });
  } catch (e) {
    cases.push({
      name: name('run_rows_setup'),
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * A live worker on the engine ends `stopped` (never an error) when the engine is destroyed or
 * re-initialized under it; speaker identification also when its manager is destroyed or created
 * again. The engine is usable after a re-init.
 */
async function liveWorkerRows(
  spec: ModuleInitSpec,
  name: (suffix: string) => string,
  outcome: (p: Promise<unknown>) => Promise<string>,
  native: any,
  modelPath: string
): Promise<CaseResult[]> {
  const starter = cursorStarters().find((s) => s.name === spec.liveStarter);
  if (!starter) {
    return [skippedCase(name('live_worker'), `no starter ${spec.liveStarter}`)];
  }
  const hows: Array<
    'destroy' | 'reinit' | 'manager_destroy' | 'manager_recreate'
  > = spec.hasManager
    ? ['destroy', 'reinit', 'manager_destroy', 'manager_recreate']
    : ['destroy', 'reinit'];
  const cases: CaseResult[] = [];
  for (const how of hows) {
    const watch = watchPipelineCompletions();
    const cleanup: Array<() => Promise<unknown>> = [];
    let engine: any;
    let pid: string | undefined;
    try {
      engine = await spec.create({});
      const ids: string[] = [];
      for (const role of starter.roles) {
        ids.push(
          await prepareStarterBuffer(role.kind, 'valid', starter.rate, cleanup)
        );
      }
      pid = (await starter.start(native, engine.instanceId, ids, engine))
        .pipelineId;
      await sleep(300);
      let step: string;
      if (how === 'destroy') step = await outcome(engine.destroy());
      else if (how === 'reinit') {
        step = await outcome(
          spec.nativeInit(native, engine.instanceId, {}, modelPath)
        );
      } else if (how === 'manager_destroy') {
        step = await outcome(
          native.destroySpeakerEmbeddingManager(engine.managerId)
        );
      } else {
        step = await outcome(
          native.createSpeakerEmbeddingManager(engine.managerId, 192)
        );
      }
      const reason = await watch.reasonOf(pid);
      const usable =
        how === 'reinit'
          ? await outcome(spec.use(native, engine.instanceId))
          : 'n/a';
      cases.push({
        name: name(`live_worker_ends_stopped_after_${how}`),
        ok:
          step === 'resolved' &&
          reason === 'stopped' &&
          (how !== 'reinit' || usable === 'resolved'),
        step,
        reason,
        usable,
      });
    } catch (e) {
      cases.push({
        name: name(`live_worker_ends_stopped_after_${how}`),
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      watch.remove();
      if (pid) await starter.stop(native, pid).catch(() => undefined);
      for (const c of cleanup.reverse()) await c().catch(() => undefined);
      await engine?.destroy().catch(() => undefined);
    }
  }
  return cases;
}

/** The punctuation init rules (offline CT-Transformer and streaming CNN-BiLSTM) on the bundled packs. */
async function punctuationInitChecks(): Promise<CaseResult[]> {
  const offlineSource = getBundledModelFileSource(
    'sherpa-onnx-punct-ct-transformer-zh-en-vocab272727-2024-04-12-int8'
  );
  const onlineSource = getBundledModelFileSource(
    'sherpa-onnx-online-punct-en-2024-08-06'
  );
  const common: Array<[string, Record<string, unknown>]> = [
    ['num_threads', { numThreads: 2 }],
    ['provider_cpu', { provider: 'cpu' }],
    ['debug', { debug: true }],
    ['num_threads_below_one_is_the_default', { numThreads: 0 }],
  ];
  const invalid: Array<[string, Record<string, unknown>]> = [
    ['num_threads_not_whole', { numThreads: 1.5 }],
    ['num_threads_negative_infinity', { numThreads: Number.NEGATIVE_INFINITY }],
  ];
  const outText = async (run: (outId: string) => Promise<unknown>) => {
    const out = await createEmptyOfflineTextBuffer();
    try {
      return await run(out.bufferId);
    } finally {
      await releasePipelineTextBuffer(out).catch(() => undefined);
    }
  };
  const cases: CaseResult[] = [];
  cases.push(
    ...(await moduleInitChecks({
      prefix: 'punctuation_offline',
      codePrefix: 'PUNCTUATION',
      create: (extra) =>
        createPunctuation({
          modelSource: offlineSource,
          ...extra,
        } as Parameters<typeof createPunctuation>[0]),
      use: (native, id) =>
        outText((outId) =>
          native.punctuateOfflineString(id, 'how are you', outId, undefined)
        ),
      nativeInit: (native, id, extra, modelPath) =>
        native.initializePunctuation(id, {
          initMode: 'custom',
          modelType: 'ct_transformer',
          modelPaths: { ct_transformer: modelPath },
          ...extra,
        }),
      modelPath: async () =>
        (
          await detectPunctuationModel(offlineSource, { modelType: 'auto' })
        ).paths?.ct_transformer,
      options: common,
      invalid,
      quantization: { quantization: 'fp16' },
      // The pack is the int8 one: the matching request finds its file.
      quantizationHit: { quantization: 'int8' },
      liveStarter: 'punctuation_offline_live',
    }))
  );
  cases.push(
    ...(await moduleInitChecks({
      prefix: 'punctuation_streaming',
      codePrefix: 'PUNCTUATION',
      create: (extra) =>
        createStreamingPunctuation({
          modelSource: onlineSource,
          ...extra,
        } as Parameters<typeof createStreamingPunctuation>[0]),
      use: (native, id) =>
        native.processStreamingPunctuationChunk(id, 'how are you', undefined),
      nativeInit: (native, id, extra, modelPath) =>
        native.initializeStreamingPunctuation(id, {
          initMode: 'custom',
          modelType: 'cnn_bilstm',
          modelPaths: {
            cnn_bilstm: modelPath,
            bpe_vocab: modelPath.replace(/[^/]+$/, 'bpe.vocab'),
          },
          ...extra,
        }),
      modelPath: async () =>
        (
          await detectPunctuationModel(onlineSource, { modelType: 'auto' })
        ).paths?.cnn_bilstm,
      options: common,
      invalid,
      quantization: { quantization: 'fp16' },
      liveStarter: 'punctuation_online',
    }))
  );
  return cases;
}

/** The enhancement init rules (offline and streaming engine) on the bundled gtcrn_simple pack. */
async function enhancementInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource('gtcrn_simple');
  const options: Array<[string, Record<string, unknown>]> = [
    ['num_threads', { numThreads: 2 }],
    ['provider_cpu', { provider: 'cpu' }],
    ['debug', { debug: true }],
    ['num_threads_below_one_is_the_default', { numThreads: 0 }],
  ];
  const invalid: Array<[string, Record<string, unknown>]> = [
    ['num_threads_not_whole', { numThreads: 1.5 }],
    ['num_threads_negative_infinity', { numThreads: Number.NEGATIVE_INFINITY }],
  ];
  const modelPath = async () =>
    (await detectEnhancementModel(source, { modelType: 'auto' })).paths?.model;
  // The rate of the engine of an id, from the native lease registry: resolves on a usable engine.
  const use = (native: any, id: string) => native.getEnhancementSampleRate(id);
  const cases: CaseResult[] = [];
  cases.push(
    ...(await moduleInitChecks({
      prefix: 'enhancement_offline',
      codePrefix: 'ENHANCEMENT',
      create: (extra) =>
        createEnhancement({
          modelSource: source,
          ...extra,
        } as Parameters<typeof createEnhancement>[0]),
      use,
      nativeInit: (native, id, extra, path) =>
        native.initializeEnhancement(id, {
          initMode: 'custom',
          modelType: 'gtcrn',
          modelPaths: { model: path },
          ...extra,
        }),
      modelPath,
      options,
      invalid,
      quantization: { quantization: 'int8' },
      longRun: async (native, id) => {
        const input = noiseBuffer(16000, 60);
        const out = await createEmptyOfflineAudioBuffer(16000);
        try {
          return await native.enhanceOfflineAudioBuffers(
            id,
            input.bufferId,
            out.bufferId
          );
        } finally {
          await releasePipelineAudioBuffer(input).catch(() => undefined);
          await releasePipelineAudioBuffer(out).catch(() => undefined);
        }
      },
      liveStarter: 'enhancement_offline_live',
    }))
  );
  cases.push(
    ...(await moduleInitChecks({
      prefix: 'enhancement_streaming',
      codePrefix: 'ENHANCEMENT',
      create: (extra) =>
        createStreamingEnhancement({
          modelSource: source,
          ...extra,
        } as Parameters<typeof createStreamingEnhancement>[0]),
      use,
      nativeInit: (native, id, extra, path) =>
        native.initializeStreamingEnhancement(id, {
          initMode: 'custom',
          modelType: 'gtcrn',
          modelPaths: { model: path },
          ...extra,
        }),
      modelPath,
      options,
      invalid,
      quantization: { quantization: 'int8' },
      liveStarter: 'enhancement_online',
    }))
  );
  return cases;
}

/** The separation init rules on the bundled spleeter pack (fp16 files: an int8 request finds none). */
async function separationInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource('sherpa-onnx-spleeter-2stems-fp16');
  return moduleInitChecks({
    prefix: 'separation',
    codePrefix: 'SEPARATION',
    create: (extra) =>
      createSeparation({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createSeparation>[0]),
    // The stem count of the engine of an id, from the native lease registry: resolves on a usable engine.
    use: (native, id) => native.getSeparationNumStems(id),
    resultChecks: async (native, id) => {
      const rate = await native.getSeparationSampleRate(id);
      const count = await native.getSeparationNumStems(id);
      return [
        {
          name: 'separation_stem_metadata',
          ok: count === 2 && rate === 44100,
          rate,
          count,
        },
      ];
    },
    nativeInit: async (native, id, extra, modelPath) => {
      const vocals = modelPath;
      const accompaniment = (
        await detectSeparationModel(source, { modelType: 'auto' })
      ).paths?.accompaniment;
      return native.initializeSeparation(id, {
        initMode: 'custom',
        modelType: 'spleeter',
        modelPaths: { vocals, accompaniment: accompaniment ?? vocals },
        ...extra,
      });
    },
    modelPath: async () =>
      (await detectSeparationModel(source, { modelType: 'auto' })).paths
        ?.vocals,
    options: [
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['debug', { debug: true }],
      ['num_threads_below_one_is_the_default', { numThreads: 0 }],
    ],
    invalid: [
      ['num_threads_not_whole', { numThreads: 1.5 }],
      [
        'num_threads_negative_infinity',
        { numThreads: Number.NEGATIVE_INFINITY },
      ],
    ],
    quantization: { quantization: 'int8' },
    longRun: async (native, id) => {
      const input = noiseBuffer(44100, 40);
      const outs = [
        await createEmptyOfflineAudioBuffer(44100),
        await createEmptyOfflineAudioBuffer(44100),
      ];
      try {
        return await native.separateOfflineAudioBuffers(
          id,
          input.bufferId,
          outs.map((o) => o.bufferId),
          null
        );
      } finally {
        await releasePipelineAudioBuffer(input).catch(() => undefined);
        for (const o of outs) {
          await releasePipelineAudioBuffer(o).catch(() => undefined);
        }
      }
    },
    liveStarter: 'separation_live',
  });
}

function omitsSuccess(result: unknown): boolean {
  return (
    result !== null && typeof result === 'object' && !('success' in result)
  );
}

// Use the restored whisper instance and one explicit speech span so these checks
// need neither a VAD model nor a recording.
async function languageIdResultChecks(
  native: any,
  id: string
): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const cleanup: Array<() => Promise<unknown>> = [];
  try {
    const input = noiseBuffer(16000, 3);
    cleanup.push(() => releasePipelineAudioBuffer(input));
    const identified = await native.identifyLanguageOffline(
      id,
      input.bufferId,
      null,
      null
    );
    cases.push({
      name: 'language_id_identify_result_omits_success',
      ok: omitsSuccess(identified),
    });
    const live = await createEmptyLiveSegmentBuffer();
    cleanup.push(() => releasePipelineSegmentBuffer(live));
    await appendLiveSegment(live, {
      kind: 'speech',
      sourceAudioBufferId: input.bufferId,
      startSample: 0,
      endSample: 48000,
      sampleRate: 16000,
      durationUs: 3_000_000,
      payload: { source: 'manual' },
    });
    await finalizeLiveSegmentBuffer(live);
    const spans = await createOfflineSegmentBufferFromLive(live);
    cleanup.push(() => releasePipelineSegmentBuffer(spans));
    const target = await createEmptyOfflineSegmentBuffer();
    cleanup.push(() => releasePipelineSegmentBuffer(target));
    const labels = await native.labelLanguageIdOfflineSegments(
      id,
      input.bufferId,
      spans.bufferId,
      target.bufferId
    );
    cases.push({
      name: 'language_id_labels_first_switch_from_is_null',
      ok: labels?.switches?.[0]?.from === null,
    });
  } catch (e) {
    cases.push({
      name: 'language_id_result_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    for (const release of cleanup.reverse())
      await release().catch(() => undefined);
  }
  return cases;
}

/**
 * The language identification init rules on the bundled whisper tiny pack (the int8 files): every
 * option, the invalid ones (a non-whole tailPaddings included), the quantization, the re-init
 * rules, a destroy and a re-init during an identify and the live worker ending `stopped`.
 */
async function languageIdInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource('sherpa-onnx-whisper-tiny');
  const detected = async () =>
    (await detectLanguageIdModel(source, { modelType: 'auto' })).paths;
  return moduleInitChecks({
    prefix: 'language_id',
    codePrefix: 'LANGUAGE_ID',
    create: (extra) =>
      createLanguageId({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createLanguageId>[0]),
    // The instance check of a native call: a usable engine gets past it (an unknown buffer then
    // rejects with its own code, which still proves the engine was found).
    use: async (native, id) => {
      try {
        await native.identifyLanguageOffline(
          id,
          'off_init_check_unknown',
          null,
          null
        );
      } catch (e) {
        const code = codeOf(e);
        if (
          code === 'LANGUAGE_ID_INSTANCE_NOT_FOUND' ||
          code === 'LANGUAGE_ID_INVALID_ARGUMENT'
        ) {
          throw e;
        }
      }
    },
    nativeInit: async (native, id, extra, modelPath) => {
      const decoder = (await detected())?.decoder;
      return native.initializeLanguageId(id, {
        initMode: 'custom',
        modelType: 'whisper',
        modelPaths: { encoder: modelPath, decoder: decoder ?? modelPath },
        ...extra,
      });
    },
    modelPath: async () => (await detected())?.encoder,
    options: [
      ['tail_paddings', { tailPaddings: 300 }],
      ['tail_paddings_zero', { tailPaddings: 0 }],
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['debug', { debug: true }],
      ['num_threads_below_one_is_the_default', { numThreads: 0 }],
    ],
    invalid: [
      ['num_threads_not_whole', { numThreads: 1.5 }],
      ['tail_paddings_not_whole', { tailPaddings: 0.5 }],
      [
        'num_threads_negative_infinity',
        { numThreads: Number.NEGATIVE_INFINITY },
      ],
    ],
    quantization: { quantization: 'fp16' },
    // The pack is the int8 one: the matching request finds its file.
    quantizationHit: { quantization: 'int8' },
    // A long identify (whisper reads at most ~30 s of the buffer).
    longRun: async (native, id) => {
      const input = noiseBuffer(16000, 30);
      try {
        return await native.identifyLanguageOffline(
          id,
          input.bufferId,
          null,
          null
        );
      } finally {
        await releasePipelineAudioBuffer(input).catch(() => undefined);
      }
    },
    liveStarter: 'language_id_live',
  });
}

/**
 * The audio tagging init rules on the bundled audio tagging pack: every option (topK included),
 * the invalid ones (a non-whole topK, a custom init without a concrete type), the quantization,
 * the re-init rules, a destroy and a re-init during a tag run and the live worker ending
 * `stopped`. The resolved default topK echoes back from the init (`topK`) and from a tag run
 * that sets none.
 */
async function audioTaggingInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource(
    'sherpa-onnx-ced-mini-audio-tagging-2024-04-19'
  );
  const detected = async () =>
    (await detectAudioTaggingModel(source, { modelType: 'auto' })).paths;
  const cases = await moduleInitChecks({
    prefix: 'audio_tagging',
    codePrefix: 'AUDIO_TAGGING',
    create: (extra) =>
      createAudioTagging({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createAudioTagging>[0]),
    use: async (native, id) => {
      try {
        await native.tagAudioOffline(
          id,
          'off_init_check_unknown',
          null,
          null,
          null
        );
      } catch (e) {
        const code = codeOf(e);
        if (
          code === 'AUDIO_TAGGING_INSTANCE_NOT_FOUND' ||
          code === 'AUDIO_TAGGING_INVALID_ARGUMENT'
        ) {
          throw e;
        }
      }
    },
    nativeInit: async (native, id, extra, modelPath) => {
      const labels = (await detected())?.labels;
      return native.initializeAudioTagging(id, {
        initMode: 'custom',
        modelType: 'ced',
        modelPaths: { model: modelPath, labels: labels ?? modelPath },
        ...extra,
      });
    },
    modelPath: async () => (await detected())?.model,
    options: [
      ['top_k', { topK: 3 }],
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['debug', { debug: true }],
      ['top_k_below_one_is_the_default', { topK: 0 }],
      ['num_threads_below_one_is_the_default', { numThreads: 0 }],
    ],
    invalid: [
      ['top_k_not_whole', { topK: 2.5 }],
      ['num_threads_not_whole', { numThreads: 1.5 }],
      ['top_k_infinity', { topK: Number.POSITIVE_INFINITY }],
    ],
    quantization: { quantization: 'fp16' },
    longRun: async (native, id) => {
      const input = noiseBuffer(16000, 30);
      try {
        return await native.tagAudioOffline(
          id,
          input.bufferId,
          null,
          null,
          null
        );
      } finally {
        await releasePipelineAudioBuffer(input).catch(() => undefined);
      }
    },
    liveStarter: 'audio_tagging_live',
  });
  // The resolved default topK: 5 with no option, the option value when set; a tag call without
  // topK takes it (the echo of the effective option).
  const echo = async (extra: Record<string, unknown>) => {
    let engine: Awaited<ReturnType<typeof createAudioTagging>> | undefined;
    const input = noiseBuffer(16000, 3);
    try {
      engine = await createAudioTagging({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createAudioTagging>[0]);
      const native = NativeModules.SherpaOnnx as any;
      const r = await native.tagAudioOffline(
        engine.instanceId,
        input.bufferId,
        null,
        null,
        null
      );
      return { topK: r?.topK, omitsSuccess: omitsSuccess(r) };
    } catch (e) {
      return { topK: codeOf(e), omitsSuccess: false };
    } finally {
      await engine?.destroy().catch(() => undefined);
      await releasePipelineAudioBuffer(input).catch(() => undefined);
    }
  };
  const defaultResult = await echo({});
  const defaultTopK = defaultResult.topK;
  const setTopK = (await echo({ topK: 3 })).topK;
  const belowOne = (await echo({ topK: 0 })).topK;
  cases.push({
    name: 'audio_tagging_compute_result_omits_success',
    ok: defaultResult.omitsSuccess,
  });
  cases.push({
    name: 'audio_tagging_init_top_k_echoes_the_resolved_default',
    ok: defaultTopK === 5 && setTopK === 3 && belowOne === 5,
    defaultTopK,
    setTopK,
    belowOne,
  });
  // A model type the kind table does not know rejects as an invalid option (no silent "ced").
  const noKind = async (
    modelType?: string,
    extra: Record<string, unknown> = {}
  ) => {
    let engine: Awaited<ReturnType<typeof createAudioTagging>> | undefined;
    try {
      engine = await createAudioTagging({
        modelSource: source,
        ...(modelType ? { modelType } : {}),
        ...extra,
      } as Parameters<typeof createAudioTagging>[0]);
      return 'resolved';
    } catch (e) {
      return codeOf(e);
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  };
  // The quantization preference reaches the native detection on both platforms: the detect echoes
  // the file it picks and the init loads with each preference.
  for (const quant of ['int8', 'fp32'] as const) {
    let picked = 'none';
    try {
      picked = String(
        (await detectAudioTaggingModel(source, { quantization: quant })).paths
          ?.model ?? ''
      );
    } catch (e) {
      picked = codeOf(e);
    }
    const loaded = await noKind(undefined, { quantization: quant });
    cases.push({
      name: `audio_tagging_init_quantization_${quant}_loads_the_picked_file`,
      ok: picked.length > 0 && loaded === 'resolved',
      picked,
      loaded,
    });
  }
  cases.push({
    name: 'audio_tagging_init_unknown_model_type_rejects',
    ok: (await noKind('spleeter')) === 'AUDIO_TAGGING_INVALID_ARGUMENT',
    got: await noKind('spleeter'),
  });
  return cases;
}

const initFields: Record<string, string[]> = {
  diarization: ['sampleRate'],
  diarization_streaming: [
    'sampleRate',
    'maxSpeakers',
    'feedSamples',
    'strideSamples',
    'latencySeconds',
  ],
  separation: ['modelType', 'sampleRate', 'numStems', 'detectedModels'],
  enhancement_offline: ['modelType', 'sampleRate', 'detectedModels'],
  enhancement_streaming: ['modelType', 'sampleRate', 'frameShiftInSamples'],
  speaker_embedding: ['modelType', 'dim'],
  audio_tagging: ['modelType', 'topK'],
  kws: [],
};

function hasInitFields(value: unknown, fields: string[]): boolean {
  const r = value as Record<string, unknown> | null;
  return (
    r?.success === true &&
    typeof r.executionProvider === 'string' &&
    Array.isArray(r.providerAttempts) &&
    attemptsAreWellFormed(r.providerAttempts) &&
    (!fields.includes('detectedModels') || Array.isArray(r.detectedModels)) &&
    hasOnlyResultKeys(r, [
      'success',
      'executionProvider',
      'providerAttempts',
      ...fields,
    ])
  );
}

function hasOnlyResultKeys(value: unknown, keys: string[]): boolean {
  return (
    value !== null &&
    typeof value === 'object' &&
    Object.keys(value).length === keys.length &&
    keys.every((key) => Object.prototype.hasOwnProperty.call(value, key))
  );
}

function hasEmbedding(value: unknown): value is number[] {
  return (
    Array.isArray(value) && value.length > 0 && value.every(Number.isFinite)
  );
}

async function speakerResultChecks(
  native: any,
  id: string,
  managerId?: string
): Promise<CaseResult[]> {
  if (!managerId) throw new Error('Missing speaker embedding manager');
  const input = noiseBuffer(16000, 3);
  try {
    const compute = (bound: number | null) =>
      native.computeSpeakerEmbeddingOffline(
        id,
        input.bufferId,
        bound,
        bound,
        null
      );
    const result = await compute(null);
    const empty = await compute(0);
    const lookup = () =>
      native.speakerEmbeddingManagerGetEmbedding(managerId, 'fixture');
    const missing = await lookup();
    const added = await native.speakerEmbeddingManagerAdd(
      managerId,
      'fixture',
      result.embedding,
      1
    );
    const found = await lookup();
    const enrolled = await native.enrollSpeakerOffline(
      id,
      managerId,
      'enrolled',
      [input.bufferId, input.bufferId, input.bufferId],
      [0, 0, 16000],
      [32000, 0, 48000]
    );
    const skipped = await native.enrollSpeakerOffline(
      id,
      managerId,
      'skipped',
      [input.bufferId],
      [0],
      [0]
    );
    return [
      {
        name: 'speaker_embedding_compute_only_returns_numbers',
        ok:
          hasOnlyResultKeys(result, ['embedding']) &&
          hasEmbedding(result.embedding),
      },
      {
        name: 'speaker_embedding_empty_range_is_an_empty_array',
        ok:
          hasOnlyResultKeys(empty, ['embedding']) &&
          Array.isArray(empty.embedding) &&
          empty.embedding.length === 0,
      },
      {
        name: 'speaker_embedding_lookup_miss_has_explicit_null',
        ok:
          hasOnlyResultKeys(missing, ['embedding']) &&
          missing.embedding === null,
      },
      {
        name: 'speaker_embedding_lookup_hit_keeps_dimension',
        ok:
          hasOnlyResultKeys(added, ['ok']) &&
          added.ok === true &&
          hasOnlyResultKeys(found, ['embedding']) &&
          hasEmbedding(found.embedding) &&
          found.embedding.length === result.embedding.length,
      },
      {
        name: 'speaker_embedding_enroll_keeps_two_rows_flat',
        ok:
          hasOnlyResultKeys(enrolled, ['ok', 'embeddings']) &&
          enrolled.ok === true &&
          hasEmbedding(enrolled.embeddings) &&
          enrolled.embeddings.length === 2 * result.embedding.length,
      },
      {
        name: 'speaker_embedding_enroll_all_ranges_empty',
        ok:
          hasOnlyResultKeys(skipped, ['ok', 'embeddings']) &&
          skipped.ok === false &&
          Array.isArray(skipped.embeddings) &&
          skipped.embeddings.length === 0,
      },
    ];
  } finally {
    await releasePipelineAudioBuffer(input).catch(() => undefined);
  }
}

async function diarizationResultChecks(
  native: any,
  id: string
): Promise<CaseResult[]> {
  const cleanup: Array<() => Promise<unknown>> = [];
  try {
    const before = await native.getDiarizationClusterEmbeddings(id);
    // The one-window shortcut skips embedding extraction. Repeat bundled speech past 10 s.
    const clip = await createOfflineAudioBufferFromFile(
      fileSourceFromBundledPath(TEST_AUDIO_FILES.EN_1),
      { targetSampleRateHz: 16000 }
    );
    cleanup.push(() => releasePipelineAudioBuffer(clip));
    const samples = getOfflineAudioBufferSamplesSlice(
      clip,
      0,
      clip.info.numSamples
    );
    if (!samples.length) throw new Error('Empty diarization fixture');
    const speech = new Float32Array(16 * 16000);
    for (let i = 0; i < speech.length; i += samples.length) {
      speech.set(samples.subarray(0, speech.length - i), i);
    }
    const input = createOfflineAudioBufferFromSamples(speech, 16000, {
      targetSampleRateHz: 16000,
    });
    cleanup.push(() => releasePipelineAudioBuffer(input));
    const out = await createEmptyOfflineSegmentBuffer();
    cleanup.push(() => releasePipelineSegmentBuffer(out));
    const written = await native.diarizeOffline(
      id,
      input.bufferId,
      out.bufferId,
      true,
      null,
      false
    );
    const rows = await native.getDiarizationClusterEmbeddings(id);
    const inline = await native.reclusterDiarization(id, -1, 0.5, false);
    const common = ['success', 'segments', 'numSpeakers', 'sampleRate'];
    return [
      {
        name: 'diarization_written_count_and_frame_counts',
        ok:
          hasOnlyResultKeys(written, [
            ...common,
            'segmentCount',
            'speakersPerFrame',
          ]) &&
          written.success === true &&
          written.sampleRate === 16000 &&
          Array.isArray(written.segments) &&
          written.segments.length === 0 &&
          Number.isInteger(written.segmentCount) &&
          written.segmentCount > 0 &&
          Array.isArray(written.speakersPerFrame) &&
          written.speakersPerFrame.length > 0 &&
          written.speakersPerFrame.every(Number.isInteger),
      },
      {
        name: 'diarization_recluster_returns_inline_segments',
        ok:
          hasOnlyResultKeys(inline, common) &&
          inline.success === true &&
          Array.isArray(inline.segments) &&
          inline.segments.length > 0 &&
          inline.segments.every((row: unknown) =>
            hasOnlyResultKeys(row, ['start', 'end', 'speaker'])
          ),
      },
      {
        name: 'diarization_cluster_embeddings_are_number_arrays',
        ok:
          Array.isArray(before) &&
          before.length === 0 &&
          Array.isArray(rows) &&
          rows.length > 0 &&
          rows.every(
            (row: any) =>
              hasOnlyResultKeys(row, ['speaker', 'embedding']) &&
              Number.isInteger(row.speaker) &&
              hasEmbedding(row.embedding)
          ),
      },
    ];
  } finally {
    for (const release of cleanup.reverse())
      await release().catch(() => undefined);
  }
}

async function diarizationFeedChecks(
  native: any,
  id: string
): Promise<CaseResult[]> {
  const input = noiseBuffer(16000, 1);
  try {
    const feed = await native.feedStreamingDiarization(id, input.bufferId);
    const flush = await native.flushStreamingDiarization(id);
    return [
      {
        name: 'diarization_feed_and_flush_keep_success_and_segments',
        ok: [feed, flush].every(
          (r) =>
            hasOnlyResultKeys(r, ['success', 'segments']) &&
            r.success === true &&
            Array.isArray(r.segments) &&
            r.segments.every((row: unknown) =>
              hasOnlyResultKeys(row, ['start', 'end', 'speaker'])
            )
        ),
      },
    ];
  } finally {
    await releasePipelineAudioBuffer(input).catch(() => undefined);
  }
}

/**
 * The offline diarization init rules on the bundled pyannote segmentation and titanet embedding
 * packs: every option (the ms durations and the ranges), the invalid ones, the re-init rules, a
 * destroy and a re-init during a diarize run. The quantization is applied by the detection of the
 * model source before the init (no native detect), so the quantization rows load the packs with
 * each preference.
 */
async function diarizationInitChecks(): Promise<CaseResult[]> {
  const segSource = getBundledModelFileSource(
    'sherpa-onnx-pyannote-segmentation-3-0'
  );
  const embSource = getBundledModelFileSource('nemo_en_titanet_small');
  const segPath = async () =>
    (await detectDiarizationModel(segSource, { modelType: 'auto' })).paths
      ?.model;
  const embPath = async () =>
    (await detectSpeakerEmbeddingModel(embSource, { modelType: 'auto' })).paths
      ?.model;
  return moduleInitChecks({
    prefix: 'diarization',
    resultChecks: diarizationResultChecks,
    codePrefix: 'DIARIZATION',
    create: (extra) =>
      createDiarization({
        segmentation: { modelSource: segSource },
        embedding: { modelSource: embSource },
        ...extra,
      } as Parameters<typeof createDiarization>[0]),
    // A usable engine answers the (empty) cluster embeddings; no engine is a coded rejection.
    use: (native, id) => native.getDiarizationClusterEmbeddings(id),
    nativeInit: async (native, id, extra, modelPath) =>
      native.initializeDiarization(id, {
        segmentationModel: modelPath,
        embeddingModel: (await embPath()) ?? modelPath,
        ...extra,
      }),
    modelPath: segPath,
    options: [
      [
        'segmentation_window_shift_ratio',
        { segmentation: { modelSource: segSource, windowShiftRatio: 0.2 } },
      ],
      [
        'clustering',
        {
          clustering: {
            threshold: 0.6,
            computeConfidence: true,
            minActiveRatio: 0.3,
          },
        },
      ],
      ['clustering_num_clusters', { clustering: { numClusters: 2 } }],
      ['min_duration_on_ms', { minDurationOnMs: 0 }],
      ['min_duration_off_ms', { minDurationOffMs: 800 }],
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['debug', { debug: true }],
      ['num_threads_below_one_is_the_default', { numThreads: 0 }],
    ],
    invalid: [
      ['num_threads_not_whole', { numThreads: 1.5 }],
      [
        'min_duration_on_ms_infinite',
        { minDurationOnMs: Number.POSITIVE_INFINITY },
      ],
      ['min_active_ratio_above_one', { clustering: { minActiveRatio: 1.5 } }],
    ],
    // The quantization of a model source is applied by its detection (before the init).
    quantization: {
      segmentation: { modelSource: segSource, quantization: 'fp16' },
    },
    quantizationHit: {
      segmentation: { modelSource: segSource, quantization: 'fp32' },
    },
    // A long diarize run on noise; a destroy and a re-init cancel it (DIARIZATION_CANCELLED).
    cancellableRun: true,
    longRun: async (native, id) => {
      const input = noiseBuffer(16000, 60);
      const out = await createEmptyOfflineSegmentBuffer();
      try {
        return await native.diarizeOffline(
          id,
          input.bufferId,
          out.bufferId,
          false,
          null,
          false
        );
      } finally {
        await releasePipelineAudioBuffer(input).catch(() => undefined);
        await releasePipelineSegmentBuffer(out).catch(() => undefined);
      }
    },
  });
}

/**
 * The streaming diarization init rules on the bundled sortformer pack: every option (medianWindow
 * and the µs / ms units included), the invalid ones, the re-init rules, a destroy and a re-init
 * during a feed and the stream worker ending `stopped`. The resolved options echo back from the
 * init (`sampleRate`, `feedSamples`, `strideSamples`, `latencySeconds`): `chunkLen` and the latency
 * preset change them, `medianWindow` is accepted from 1.
 */
async function streamingDiarizationInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource(
    'diar_streaming_sortformer_4spk-v2.1'
  );
  const detected = async () =>
    (await detectDiarizationModel(source, { modelType: 'sortformer' })).paths;
  const cases = await moduleInitChecks({
    prefix: 'diarization_streaming',
    resultChecks: diarizationFeedChecks,
    codePrefix: 'DIARIZATION',
    create: (extra) =>
      createStreamingDiarization({
        modelSource: source,
        modelType: 'sortformer',
        ...extra,
      } as Parameters<typeof createStreamingDiarization>[0]),
    // A usable engine resets; no engine is a coded rejection.
    use: (native, id) => native.resetStreamingDiarization(id),
    nativeInit: async (native, id, extra, modelPath) =>
      native.initializeStreamingDiarization(id, { model: modelPath, ...extra }),
    modelPath: async () => (await detected())?.model,
    options: [
      ['onset_offset', { onset: 0.6, offset: 0.4 }],
      ['pad_us', { padOnsetUs: 100000, padOffsetUs: 50000 }],
      ['min_duration_ms', { minDurationOnMs: 200, minDurationOffMs: 800 }],
      ['median_window', { medianWindow: 5 }],
      ['median_window_one', { medianWindow: 1 }],
      ['median_window_below_one_is_the_default', { medianWindow: 0 }],
      ['chunk_len', { chunkLen: 6, rightContext: 7, fifoLen: 188 }],
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['debug', { debug: true }],
    ],
    invalid: [
      ['median_window_not_whole', { medianWindow: 2.5 }],
      ['onset_above_one', { onset: 1.5 }],
      ['pad_negative', { padOnsetUs: -1 }],
      ['num_threads_not_whole', { numThreads: 1.5 }],
    ],
    quantization: { quantization: 'fp16' },
    quantizationHit: { quantization: 'fp32' },
    // A long feed (several windows of noise).
    longRun: async (native, id) => {
      const input = noiseBuffer(16000, 120);
      try {
        return await native.feedStreamingDiarization(id, input.bufferId);
      } finally {
        await releasePipelineAudioBuffer(input).catch(() => undefined);
      }
    },
    liveStarter: 'diarization_streaming',
  });
  // The effective options echo back from the init: the default chunk and a chunkLen override
  // change the feed / stride sizes the engine reports; medianWindow does not change them.
  const echo = async (extra: Record<string, unknown>) => {
    let engine:
      | Awaited<ReturnType<typeof createStreamingDiarization>>
      | undefined;
    try {
      engine = await createStreamingDiarization({
        modelSource: source,
        modelType: 'sortformer',
        ...extra,
      } as Parameters<typeof createStreamingDiarization>[0]);
      return { feed: engine.feedSamples, stride: engine.strideSamples };
    } catch (e) {
      return { feed: codeOf(e), stride: '' };
    } finally {
      await engine?.destroy().catch(() => undefined);
    }
  };
  const defaults = await echo({});
  const withMedian = await echo({ medianWindow: 3 });
  const lowLatency = await echo({ chunkLen: 6, rightContext: 7 });
  cases.push({
    name: 'diarization_streaming_init_chunk_len_changes_the_feed_size_median_window_does_not',
    ok:
      typeof defaults.feed === 'number' &&
      defaults.feed === withMedian.feed &&
      typeof lowLatency.feed === 'number' &&
      lowLatency.feed < defaults.feed,
    defaults,
    withMedian,
    lowLatency,
  });
  return cases;
}

/**
 * The keyword spotting init rules on the bundled keyword pack: every option (a negative
 * keywordsScore passes through), the invalid ones (a non-whole count, a non-finite score), a missing
 * model path, the re-init rules (an init of an existing id is a re-init now, not a rejected
 * duplicate), a destroy and a re-init during a running pipeline (the worker ends `stopped`).
 */
async function kwsInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource(
    'sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20'
  );
  const detected = async () => (await detectKwsModel(source)).paths;
  const cases = await moduleInitChecks({
    prefix: 'kws',
    codePrefix: 'KWS',
    create: (extra) =>
      createKws({
        modelSource: source,
        ...extra,
      } as Parameters<typeof createKws>[0]),
    use: async (native, id) => {
      try {
        // The instance is checked before the buffers: an unusable engine answers the instance code.
        await native.startKwsPipeline(
          id,
          'live_init_check_unknown',
          'txt_live_init_check_unknown',
          undefined,
          undefined
        );
      } catch (e) {
        const code = codeOf(e);
        if (
          code === 'KWS_INSTANCE_NOT_FOUND' ||
          code === 'KWS_INVALID_ARGUMENT'
        ) {
          throw e;
        }
      }
    },
    nativeInit: async (native, id, extra, modelPath) => {
      const paths = (await detected()) ?? {};
      return native.initializeKws(id, {
        encoder: modelPath,
        decoder: paths.decoder,
        joiner: paths.joiner,
        tokens: paths.tokens,
        keywords: paths.keywords,
        ...extra,
      });
    },
    modelPath: async () => (await detected())?.encoder,
    options: [
      ['keywords_score', { keywordsScore: 2.5 }],
      ['keywords_score_negative_passes_through', { keywordsScore: -0.5 }],
      ['keywords_threshold', { keywordsThreshold: 0.1 }],
      ['num_trailing_blanks', { numTrailingBlanks: 1 }],
      ['num_trailing_blanks_zero', { numTrailingBlanks: 0 }],
      ['max_active_paths', { maxActivePaths: 8 }],
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['debug', { debug: true }],
      ['num_threads_below_one_is_the_default', { numThreads: 0 }],
      ['max_active_paths_below_one_is_the_default', { maxActivePaths: 0 }],
    ],
    invalid: [
      ['num_trailing_blanks_not_whole', { numTrailingBlanks: 1.5 }],
      ['max_active_paths_not_whole', { maxActivePaths: 2.5 }],
      ['num_threads_not_whole', { numThreads: 1.5 }],
      ['keywords_score_infinity', { keywordsScore: Number.POSITIVE_INFINITY }],
    ],
    quantization: { quantization: 'fp16' },
    liveStarter: 'kws',
  });
  // A native init without a model path is an invalid option (no hidden fallback).
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const missing = await native
    .initializeKws('kws_init_check_missing_path', { numThreads: 1 })
    .then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  await native.destroyKws('kws_init_check_missing_path').catch(() => undefined);
  cases.push({
    name: 'kws_init_missing_model_path_rejects',
    ok: missing === 'KWS_INVALID_ARGUMENT',
    got: missing,
  });
  return cases;
}

/**
 * The OCR init rules on the bundled ppocr pack: the defaults (4 threads, 960 side), every option,
 * invalid values, the quantization fallback, the re-init rules, a destroy and a re-init during a
 * recognize (both cancel the run: `OCR_CANCELLED`), and the early-cancel parity: a cancel sent
 * before the recognize call is dropped on both platforms, a cancel sent right after it applies.
 * The recognize rows need `model-checks/in/page.png` (the model checks input); without it they
 * are skipped.
 */
async function ocrInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource('ppocrv6-tiny');
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  const pagePath = `${base}/model-checks/in/page.png`;
  const hasPage = await exists(pagePath).catch(() => false);
  const detected = async () =>
    (await detectOcrModel(source, { modelType: 'ppocr' })).paths;
  const pageBuffer = (frames: number) =>
    createOfflineImageBufferFromFiles(
      Array.from({ length: frames }, () => ({
        kind: 'fs' as const,
        path: pagePath,
      }))
    );
  const recognize = async (
    native: any,
    id: string,
    frames: number,
    operationId?: string,
    beforeCall?: () => Promise<unknown>
  ) => {
    const image = await pageBuffer(frames);
    const textOut = await createEmptyOfflineTextBuffer();
    try {
      await beforeCall?.();
      return await native.ocrRecognize(
        id,
        image.bufferId,
        textOut.bufferId,
        operationId ? { operationId } : {}
      );
    } finally {
      await releasePipelineImageBuffer(image).catch(() => undefined);
      await releasePipelineTextBuffer(textOut).catch(() => undefined);
    }
  };
  const cases = await moduleInitChecks({
    prefix: 'ocr',
    codePrefix: 'OCR',
    create: (extra) =>
      createOcr({
        modelSource: source,
        modelType: 'ppocr',
        ...extra,
      } as Parameters<typeof createOcr>[0]),
    // The instance check of a native call: a usable engine gets past it (an unknown image then
    // rejects with its own code, which still proves the engine was found).
    use: async (native, id) => {
      const textOut = await createEmptyOfflineTextBuffer();
      try {
        await native.ocrRecognize(
          id,
          'img_off_init_check_unknown',
          textOut.bufferId,
          {}
        );
      } catch (e) {
        const code = codeOf(e);
        if (
          code === 'OCR_INSTANCE_NOT_FOUND' ||
          code === 'OCR_INVALID_ARGUMENT'
        ) {
          throw e;
        }
      } finally {
        await releasePipelineTextBuffer(textOut).catch(() => undefined);
      }
    },
    nativeInit: async (native, id, extra, modelPath) => {
      const paths = await detected();
      return native.initializeOcr(id, {
        initMode: 'custom',
        modelType: 'ppocr',
        modelPaths: {
          det: modelPath,
          rec: paths?.rec ?? modelPath,
          rec_dict: paths?.rec_dict ?? modelPath,
        },
        ...extra,
      });
    },
    modelPath: async () => (await detected())?.det,
    options: [
      ['num_threads', { numThreads: 2 }],
      ['provider_cpu', { provider: 'cpu' }],
      ['max_side_len', { ppocr: { maxSideLen: 640 } }],
      [
        'orientation_classifier_off',
        { ppocr: { enableOrientationClassifier: false } },
      ],
      [
        'det_thresholds',
        {
          ppocr: {
            detBoxThresh: 0.3,
            detBoxScoreThresh: 0.5,
            detUnclipRatio: 2,
          },
        },
      ],
      ['num_threads_below_one_is_the_default', { numThreads: 0 }],
      ['max_side_len_below_one_is_the_default', { ppocr: { maxSideLen: 0 } }],
    ],
    invalid: [
      ['num_threads_not_whole', { numThreads: 1.5 }],
      ['max_side_len_not_whole', { ppocr: { maxSideLen: 960.5 } }],
      [
        'det_unclip_ratio_infinite',
        { ppocr: { detUnclipRatio: Number.POSITIVE_INFINITY } },
      ],
    ],
    quantization: { quantization: 'fp16' },
    cancellableRun: true,
    ...(hasPage
      ? { longRun: (native: any, id: string) => recognize(native, id, 24) }
      : {}),
  });

  const name = (suffix: string) => `ocr_${suffix}`;
  if (!hasPage) {
    cases.push(
      skippedCase(name('early_cancel'), `no ${pagePath} (model checks input)`)
    );
    return cases;
  }
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  let engine: Awaited<ReturnType<typeof createOcr>> | undefined;
  try {
    engine = await createOcr({ modelSource: source, modelType: 'ppocr' });
    const id = engine.instanceId;
    // A cancel that came before the call belongs to an older operation of the id: dropped.
    const droppedOp = `ocr-early-cancel-dropped-${Date.now()}`;
    const dropped = await outcome(
      recognize(native, id, 2, droppedOp, () =>
        native.cancelOcrRecognize(droppedOp)
      )
    );
    cases.push({
      name: name('cancel_before_the_call_is_dropped_on_both_platforms'),
      ok: dropped === 'resolved',
      dropped,
    });
    // A cancel sent right after the call finds the registered operation and ends the run.
    const appliedOp = `ocr-early-cancel-applied-${Date.now()}`;
    const image = await pageBuffer(24);
    const textOut = await createEmptyOfflineTextBuffer();
    let applied: string;
    try {
      const running = outcome(
        native.ocrRecognize(id, image.bufferId, textOut.bufferId, {
          operationId: appliedOp,
        })
      );
      const cancelled = native.cancelOcrRecognize(appliedOp);
      applied = await running;
      await cancelled;
    } finally {
      await releasePipelineImageBuffer(image).catch(() => undefined);
      await releasePipelineTextBuffer(textOut).catch(() => undefined);
    }
    cases.push({
      name: name('cancel_right_after_the_call_ends_the_run'),
      ok: applied === 'OCR_CANCELLED',
      applied,
    });
  } catch (e) {
    cases.push({
      name: name('early_cancel_setup'),
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * The alignment init rules. Without a model: `createAlignment()` registers an engine with no session
 * (`hasModel` false, no provider echo), the proportional mode runs, an accurate call answers
 * `ALIGNMENT_MODEL_MISSING` (not an instance code), a second init of the id is a re-init (no
 * duplicate-id rejection), a blank id is `ALIGNMENT_INVALID_ARGUMENT` and an unknown one
 * `ALIGNMENT_INSTANCE_NOT_FOUND`. With the wav2vec2 pack (`provider-models/wav2vec2-base-960h-int8`,
 * the provider gate's; the model rows are skipped without it): the shared init rows (defaults, each
 * option once, `numThreads` 0 / 1.5 / negative / infinite are invalid, quantization on auto init,
 * a re-init with an invalid option keeps the engine, a failed re-init leaves every use
 * `ALIGNMENT_INSTANCE_NOT_FOUND`), a destroy during a long accurate run resolves at once (never
 * `ALIGNMENT_INSTANCE_BUSY`) while the run finishes on its deferred session, a re-init during it
 * waits or answers busy (alignment has no cancel hook), and a forced-CTC native slice holds its own
 * lease.
 */
async function alignmentInitChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const name = (suffix: string) => `alignment_${suffix}`;
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  const packDir = `${base}/provider-models/wav2vec2-base-960h-int8`;
  const hasPack = await exists(`${packDir}/model.onnx`).catch(() => false);
  const source = { kind: 'fs' as const, path: packDir };

  // The buffers of one run: an audio buffer of `seconds`, a text and an empty segment output.
  const withBuffers = async <T>(
    seconds: number,
    text: string,
    run: (b: { audio: string; text: string; seg: string }) => Promise<T>
  ): Promise<T> => {
    const audio = await noiseBuffer(16000, seconds);
    const textBuffer = await createOfflineTextBufferFromText(text);
    const seg = await createEmptyOfflineSegmentBuffer({
      sourceAudioBufferId: audio,
    });
    try {
      return await run({
        audio: audio.bufferId,
        text: textBuffer.bufferId,
        seg: seg.bufferId,
      });
    } finally {
      await releasePipelineAudioBuffer(audio).catch(() => undefined);
      await releasePipelineTextBuffer(textBuffer).catch(() => undefined);
      await releasePipelineSegmentBuffer(seg).catch(() => undefined);
    }
  };
  const accurate = (id: string, seconds: number, text: string) =>
    withBuffers(seconds, text, (b) =>
      native.alignOfflineTextToAudio(
        id,
        b.text,
        b.audio,
        b.seg,
        'accurate',
        'word',
        {}
      )
    );
  // The instance check of a native call: a usable engine gets past it (the unknown slice then
  // rejects with its own code, which still proves the engine was found).
  const touch = async (n: any, id: string) => {
    try {
      await n.alignAccurateFromPcm(
        id,
        'hello world',
        {
          audioBufferId: 'off_alignment_init_check_none',
          startSample: 0,
          sampleCount: 16,
        },
        16000,
        'word',
        null
      );
    } catch (e) {
      const code = codeOf(e);
      if (
        code === 'ALIGNMENT_INSTANCE_NOT_FOUND' ||
        code === 'ALIGNMENT_INVALID_ARGUMENT'
      ) {
        throw e;
      }
    }
  };

  // ---- an engine without a model ----
  let engine: Awaited<ReturnType<typeof createAlignment>> | undefined;
  try {
    engine = await createAlignment();
    const id = engine.instanceId;
    cases.push({
      name: name('no_model_engine_reports_no_provider'),
      ok:
        engine.executionProvider === undefined &&
        engine.providerAttempts.length === 0,
      executionProvider: engine.executionProvider,
    });
    const proportional = await outcome(
      withBuffers(1, 'hello world', (b) =>
        engine!.alignTextToAudio(b.text, b.audio, b.seg, {
          mode: 'proportional',
        })
      )
    );
    cases.push({
      name: name('no_model_engine_runs_proportional'),
      ok: proportional === 'resolved',
      proportional,
    });
    await withBuffers(1, 'hello world', async (b) => {
      const receipt = await native.alignOfflineTextToAudio(
        id,
        b.text,
        b.audio,
        b.seg,
        'proportional',
        'word',
        {}
      );
      const { segments } = await native.getOfflineSegmentBufferSegments(
        b.seg,
        0,
        10
      );
      cases.push({
        name: name('written_result_and_segment_fields'),
        ok:
          hasOnlyResultKeys(receipt, [
            'outputSegmentBufferId',
            'segmentsWritten',
          ]) &&
          receipt.outputSegmentBufferId === b.seg &&
          receipt.segmentsWritten === 2 &&
          segments.length === 2 &&
          segments.every(
            (row: any) =>
              row.kind === 'alignment' &&
              hasOnlyResultKeys(row.payload, [
                'text',
                'timingMode',
                'granularity',
              ]) &&
              row.payload.timingMode === 'proportional' &&
              row.payload.granularity === 'word' &&
              typeof row.payload.text === 'string' &&
              row.endSample >= row.startSample
          ),
      });
    });
    const missingJs = await outcome(
      withBuffers(1, 'hello world', (b) =>
        engine!.alignTextToAudio(b.text, b.audio, b.seg, { mode: 'accurate' })
      )
    );
    const missingNative = await outcome(accurate(id, 1, 'hello world'));
    cases.push({
      name: name('accurate_without_a_model_is_model_missing'),
      ok:
        missingJs === 'ALIGNMENT_MODEL_MISSING' &&
        missingNative === 'ALIGNMENT_MODEL_MISSING',
      missingJs,
      missingNative,
    });
    // A second init of the id is a re-init (the duplicate-id rejection is gone).
    const noModel = native.initializeAlignment(id, {});
    const again = await outcome(noModel);
    cases.push({
      name: name('model_free_result_fields'),
      ok:
        again === 'resolved' &&
        hasOnlyResultKeys(await noModel, ['instanceId', 'hasModel']),
    });
    const stillThere = await outcome(accurate(id, 1, 'hello world'));
    cases.push({
      name: name('second_init_of_an_id_is_a_reinit'),
      ok: again === 'resolved' && stillThere === 'ALIGNMENT_MODEL_MISSING',
      again,
      stillThere,
    });
    const blank = await outcome(native.initializeAlignment('  ', {}));
    const blankUse = await outcome(touch(native, '  '));
    const unknown = await outcome(touch(native, 'alignment-never-created'));
    cases.push({
      name: name('instance_codes_blank_is_invalid_unknown_is_not_found'),
      ok:
        blank === 'ALIGNMENT_INVALID_ARGUMENT' &&
        blankUse === 'ALIGNMENT_INVALID_ARGUMENT' &&
        unknown === 'ALIGNMENT_INSTANCE_NOT_FOUND',
      blank,
      blankUse,
      unknown,
    });
    // A call after destroy: native code no longer knows the id (INSTANCE_NOT_FOUND); the JS engine
    // answers ALIGNMENT_DESTROYED before any native call.
    const destroyed = await outcome(engine.destroy());
    const afterNative = await outcome(accurate(id, 1, 'hello world'));
    const afterJs = await outcome(
      withBuffers(1, 'hello world', (b) =>
        engine!.alignTextToAudio(b.text, b.audio, b.seg, {
          mode: 'proportional',
        })
      )
    );
    cases.push({
      name: name('calls_after_destroy_are_destroyed_in_js_not_found_native'),
      ok:
        destroyed === 'resolved' &&
        afterNative === 'ALIGNMENT_INSTANCE_NOT_FOUND' &&
        afterJs === 'ALIGNMENT_DESTROYED',
      destroyed,
      afterNative,
      afterJs,
    });
    engine = undefined;
  } catch (e) {
    cases.push({
      name: name('no_model_setup'),
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await engine?.destroy().catch(() => undefined);
  }

  if (!hasPack) {
    cases.push(
      skippedCase(
        name('model_rows'),
        `no ${packDir}/model.onnx (provider-models)`
      )
    );
    return cases;
  }

  // ---- the shared init rows on the wav2vec2 pack ----
  const modelPath = `${packDir}/model.onnx`;
  cases.push(
    ...(await moduleInitChecks({
      prefix: 'alignment',
      codePrefix: 'ALIGNMENT',
      create: (extra) =>
        createAlignment({
          model: { modelSource: source, ...extra },
        } as Parameters<typeof createAlignment>[0]),
      use: touch,
      nativeInit: (n, id, extra, path) =>
        n.initializeAlignment(id, {
          initMode: 'custom',
          modelType: 'wav2vec2',
          modelPaths: { model: path },
          ...extra,
        }),
      modelPath: async () => modelPath,
      options: [
        ['num_threads', { numThreads: 2 }],
        ['num_threads_one', { numThreads: 1 }],
        // 0 and negatives are ONNX Runtime's own choice (the engine default), valid options.
        ['num_threads_zero', { numThreads: 0 }],
        ['num_threads_negative', { numThreads: -1 }],
        ['provider_cpu', { provider: 'cpu' }],
        ['provider_list_ends_in_cpu', { provider: ['cpu'] }],
      ],
      invalid: [
        ['num_threads_not_whole', { numThreads: 1.5 }],
        [
          'num_threads_negative_infinity',
          { numThreads: Number.NEGATIVE_INFINITY },
        ],
      ],
      // The pack has the int8 file only: another variant falls back per file.
      quantization: { quantization: 'fp16' },
      quantizationHit: { quantization: 'int8' },
      // 25 s of noise (~1250 CTC frames at 20 ms) and a text of ~720 tokens: a run that takes a
      // while on its engine yet fits low-RAM phones and resolves (tokens < frames).
      longRun: (_n, id) =>
        accurate(
          id,
          25,
          Array.from({ length: 60 }, () => 'hello world').join(' ')
        ),
    }))
  );

  // ---- a forced-CTC native slice (the chunked / ASR-mediated drivers' call) holds its own lease ----
  let sliceEngine: Awaited<ReturnType<typeof createAlignment>> | undefined;
  try {
    sliceEngine = await createAlignment({ model: { modelSource: source } });
    const slice = await outcome(
      withBuffers(2, 'hello world', async (b) => {
        const pcm = {
          audioBufferId: b.audio,
          startSample: 0,
          sampleCount: 16000,
        };
        const subtitles = await native.alignAccurateFromPcm(
          sliceEngine!.instanceId,
          'hello world',
          pcm,
          16000,
          'word',
          'en'
        );
        cases.push({
          name: name('accurate_slice_result_fields'),
          ok:
            hasOnlyResultKeys(subtitles, ['subtitles', 'timingMode']) &&
            subtitles.timingMode === 'accurate' &&
            Array.isArray(subtitles.subtitles) &&
            subtitles.subtitles.every(
              (row: any) =>
                hasOnlyResultKeys(row, ['text', 'start', 'end']) &&
                typeof row.text === 'string' &&
                Number.isFinite(row.start) &&
                Number.isFinite(row.end) &&
                row.end >= row.start
            ),
        });
        const result = await native.alignAccurateForcedCtcFromPcm(
          sliceEngine!.instanceId,
          'hello world',
          pcm,
          16000,
          'word',
          'en'
        );
        cases.push({
          name: name('forced_ctc_result_fields'),
          ok:
            hasOnlyResultKeys(result, [
              'tokens',
              'consumedTokenCount',
              'diagnostics',
            ]) &&
            Number.isInteger(result.consumedTokenCount) &&
            Array.isArray(result.tokens) &&
            result.tokens.every(
              (token: any) =>
                hasOnlyResultKeys(token, ['text', 'startMs', 'endMs']) &&
                typeof token.text === 'string' &&
                Number.isFinite(token.startMs) &&
                Number.isFinite(token.endMs)
            ) &&
            hasOnlyResultKeys(result.diagnostics, [
              'ctcBlankRatio',
              'framesProcessed',
            ]) &&
            Number.isFinite(result.diagnostics.ctcBlankRatio) &&
            Number.isInteger(result.diagnostics.framesProcessed),
        });
      })
    );
    cases.push({
      name: name('forced_ctc_native_slice_runs_under_a_lease'),
      ok: slice === 'resolved',
      slice,
    });
  } catch (e) {
    cases.push({
      name: name('forced_ctc_native_slice'),
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    await sliceEngine?.destroy().catch(() => undefined);
  }
  return cases;
}

/**
 * The speaker embedding init rules (extractor of a speaker identification engine) on the bundled
 * titanet pack, then the manager rules: a dimension that is not a whole number of at least 1
 * rejects, a manager id never created or destroyed is `SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND`.
 */
async function speakerEmbeddingInitChecks(): Promise<CaseResult[]> {
  const source = getBundledModelFileSource('nemo_en_titanet_small');
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  cases.push(
    ...(await moduleInitChecks({
      prefix: 'speaker_embedding',
      resultChecks: speakerResultChecks,
      codePrefix: 'SPEAKER_EMBEDDING',
      create: (extra) =>
        createSpeakerIdentification({
          modelSource: source,
          ...extra,
        } as Parameters<typeof createSpeakerIdentification>[0]),
      // The instance check of a compute: a usable engine gets past it (the unknown buffer then
      // rejects with its own code, which still proves the engine was found).
      use: async (n, id) => {
        try {
          await n.computeSpeakerEmbeddingOffline(
            id,
            'init-check-no-buffer',
            null,
            null,
            null
          );
        } catch (e) {
          const code = codeOf(e);
          if (
            code === 'SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND' ||
            code === 'SPEAKER_EMBEDDING_INVALID_ARGUMENT'
          ) {
            throw e;
          }
        }
      },
      nativeInit: (n, id, extra, modelPath) =>
        n.initializeSpeakerEmbeddingExtractor(id, {
          initMode: 'custom',
          modelType: 'nemo',
          modelPaths: { model: modelPath },
          ...extra,
        }),
      modelPath: async () =>
        (
          await detectSpeakerEmbeddingModel(source, { modelType: 'auto' })
        ).paths?.model,
      options: [
        ['num_threads', { numThreads: 2 }],
        ['provider_cpu', { provider: 'cpu' }],
        ['debug', { debug: true }],
        ['num_threads_below_one_is_the_default', { numThreads: 0 }],
      ],
      invalid: [
        ['num_threads_not_whole', { numThreads: 1.5 }],
        [
          'num_threads_negative_infinity',
          { numThreads: Number.NEGATIVE_INFINITY },
        ],
      ],
      quantization: { quantization: 'fp16' },
      // The live pipeline holds the extractor and the manager: a destroy or re-init of the
      // extractor and a destroy or re-create of the manager each end it `stopped`.
      liveStarter: 'speaker_identification_live',
      hasManager: true,
    }))
  );
  const outcome = (p: Promise<unknown>): Promise<string> =>
    p.then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
  const managerId = 'speaker-embedding-init-check-manager';
  const badDims = await Promise.all(
    [0, -1, 1.5, Number.NaN].map((dim) =>
      outcome(native.createSpeakerEmbeddingManager(managerId, dim))
    )
  );
  const managerInit = native.createSpeakerEmbeddingManager(managerId, 192);
  const created = await outcome(managerInit);
  cases.push({
    name: 'speaker_embedding_manager_init_result_fields',
    ok:
      created === 'resolved' &&
      hasOnlyResultKeys(await managerInit, ['success']) &&
      (await managerInit).success === true,
  });
  const used = await outcome(
    native.speakerEmbeddingManagerNumSpeakers(managerId)
  );
  const destroyed = await outcome(
    native.destroySpeakerEmbeddingManager(managerId)
  );
  const afterDestroy = await outcome(
    native.speakerEmbeddingManagerNumSpeakers(managerId)
  );
  const blank = await outcome(native.speakerEmbeddingManagerNumSpeakers(' '));
  cases.push({
    name: 'speaker_embedding_manager_rules',
    ok:
      badDims.every((c) => c === 'SPEAKER_EMBEDDING_INVALID_ARGUMENT') &&
      created === 'resolved' &&
      used === 'resolved' &&
      destroyed === 'resolved' &&
      afterDestroy === 'SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND' &&
      blank === 'SPEAKER_EMBEDDING_INVALID_ARGUMENT',
    badDims,
    created,
    used,
    destroyed,
    afterDestroy,
    blank,
  });
  return cases;
}

/**
 * Control calls on a streaming pipeline that already completed (a stop that raced the
 * completion): stop, status and flush resolve, reset rejects with PIPELINE_NOT_RUNNING on both
 * platforms; an id that never existed still answers PIPELINE_NOT_FOUND.
 */
async function pipelineControlAfterCompleteChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  let live: Awaited<ReturnType<typeof createEmptyLiveAudioBuffer>> | undefined;
  let textOut:
    | Awaited<ReturnType<typeof createEmptyLiveTextBuffer>>
    | undefined;
  let segmentOut:
    | Awaited<ReturnType<typeof createEmptyLiveSegmentBuffer>>
    | undefined;
  let events: ReturnType<typeof observeLivePayloads> | undefined;
  let tagging: Awaited<ReturnType<typeof createAudioTagging>> | undefined;
  const outcome = async (run: () => Promise<unknown>): Promise<string> => {
    try {
      await run();
      return 'resolved';
    } catch (e) {
      return codeOf(e);
    }
  };
  try {
    live = await createEmptyLiveAudioBuffer({
      sampleRate: 16000,
      ringMs: 1000,
      retention: { mode: 'maxDuration', maxMs: 60000 },
    });
    textOut = await createEmptyLiveTextBuffer({
      streamEvents: { partial: { enabled: true, minIntervalMs: 0 } },
    });
    segmentOut = await createEmptyLiveSegmentBuffer({
      streamEvents: { segmentAppended: { enabled: true, minIntervalMs: 0 } },
    });
    events = observeLivePayloads(textOut.bufferId, segmentOut.bufferId);
    tagging = await createAudioTagging({
      modelSource: getBundledModelFileSource(
        'sherpa-onnx-ced-mini-audio-tagging-2024-04-19'
      ),
    });
    const pipeline = await tagging.tag(live, textOut, {
      targetSegmentBuffer: segmentOut,
      segmentation: { policy: { evaluator: 'speech_energy_silence' } },
    });
    // Exercise both outputs of this same pipeline with a known speech span.
    await feedSegmentedTone(live.bufferId);
    await pipeline.completed;
    cases.push(...(await events.checks('audio_tagging_live')));
    const id = pipeline.pipelineId;
    cases.push({
      name: 'pipeline_control_after_complete_stop_resolves',
      ok:
        (await outcome(() => native.stopStreamingPipeline(id))) === 'resolved',
    });
    cases.push({
      name: 'pipeline_control_after_complete_stop_twice_resolves',
      ok:
        (await outcome(() => native.stopStreamingPipeline(id))) === 'resolved',
    });
    cases.push({
      name: 'pipeline_control_after_complete_flush_resolves',
      ok:
        (await outcome(() => native.flushStreamingPipeline(id))) === 'resolved',
    });
    cases.push({
      name: 'pipeline_control_after_complete_reset_not_running',
      ok:
        (await outcome(() => native.resetStreamingPipeline(id))) ===
        'PIPELINE_NOT_RUNNING',
    });
    let running: unknown = 'unset';
    const statusOutcome = await outcome(async () => {
      running = (await native.getStreamingPipelineStatus(id)).isRunning;
    });
    cases.push({
      name: 'pipeline_control_after_complete_status_not_running',
      ok: statusOutcome === 'resolved' && running === false,
      got: statusOutcome,
      running,
    });
    const unknown = 'pipeline_release_check_none';
    for (const [name, run] of [
      ['stop', () => native.stopStreamingPipeline(unknown)],
      ['flush', () => native.flushStreamingPipeline(unknown)],
      ['reset', () => native.resetStreamingPipeline(unknown)],
      ['status', () => native.getStreamingPipelineStatus(unknown)],
    ] as Array<[string, () => Promise<unknown>]>) {
      // Android stop on an unknown id has always been a no-op; only iOS rejects it.
      if (name === 'stop' && Platform.OS === 'android') continue;
      const got = await outcome(run);
      cases.push({
        name: `pipeline_control_unknown_id_${name}_not_found`,
        ok: got === 'PIPELINE_NOT_FOUND',
        got,
      });
    }
  } catch (e) {
    cases.push({
      name: 'pipeline_control_after_complete_setup',
      ok: false,
      code: codeOf(e),
      message: e instanceof Error ? e.message : String(e),
    });
  } finally {
    events?.remove();
    await tagging?.destroy().catch(() => undefined);
    if (segmentOut)
      await releasePipelineSegmentBuffer(segmentOut).catch(() => undefined);
    if (textOut)
      await releasePipelineTextBuffer(textOut).catch(() => undefined);
    if (live) await releasePipelineAudioBuffer(live).catch(() => undefined);
  }
  return cases;
}

// ---- Pocket TTS end-of-speech measurement (device verification, request-only) ----

const POCKET_EOS_MODEL = 'sherpa-onnx-pocket-tts-2026-01-26';
const POCKET_EOS_DIR = 'pocket-eos';
const POCKET_EOS_REF = 'ref16k_march.wav';
const POCKET_EOS_ENCODER_FIXED = 'encoder-fixed.onnx';

/** The three-sentence stress text of the host measurements (three chunks). */
const POCKET_EOS_TEXT3 =
  'The old lighthouse keeper climbed the spiral stairs every evening just before sunset, ' +
  'carrying a small lantern and a thermos of tea. From the top he could see the fishing boats ' +
  'returning to the harbor, their engines humming softly across the water. He wrote down each ' +
  'name in his notebook, because someone had to remember who came home safely.';

/** Parameters of the `pocket_eos` group (`request.json` `params`); every field is optional. */
type PocketEosParams = {
  /** `'fixed'` creates the engine with `provider-models/pocket-eos/encoder-fixed.onnx`. */
  encoder?: 'original' | 'fixed';
  /** Which cases run, default `['D1', 'D2', 'D3', 'D6']`. */
  cases?: string[];
  /** Seeds of D1, default 0..9. */
  seeds?: number[];
  /** Seed of D2, default 4. */
  d2Seed?: number;
  /** Runs of the unseeded D3, default 5. */
  d3Runs?: number;
  /** Seeds of D6, default 0..4. */
  d6Seeds?: number[];
  /** Pocket `temperature` extra; unset keeps the model default. */
  temperature?: number;
  numSteps?: number;
  silenceScale?: number;
  /** Optional text for case `T` (a single custom case). */
  text?: string;
};

function pocketEosParams(raw: unknown): PocketEosParams {
  const r = (raw ?? {}) as Record<string, unknown>;
  const nums = (v: unknown): number[] | undefined =>
    Array.isArray(v) && v.every((n) => Number.isFinite(n))
      ? (v as number[])
      : undefined;
  const num = (v: unknown): number | undefined =>
    typeof v === 'number' && Number.isFinite(v) ? v : undefined;
  return {
    encoder: r.encoder === 'fixed' ? 'fixed' : 'original',
    cases:
      Array.isArray(r.cases) && r.cases.every((c) => typeof c === 'string')
        ? (r.cases as string[])
        : undefined,
    seeds: nums(r.seeds),
    d2Seed: num(r.d2Seed),
    d3Runs: num(r.d3Runs),
    d6Seeds: nums(r.d6Seeds),
    temperature: num(r.temperature),
    numSteps: num(r.numSteps),
    silenceScale: num(r.silenceScale),
    text: typeof r.text === 'string' ? r.text : undefined,
  };
}

const range = (n: number) => Array.from({ length: n }, (_, i) => i);

/**
 * Measures where Pocket voice cloning stops, per chunk (one chunk = one sentence: the SDK
 * segments at sentence boundaries, the model re-seeds per chunk, so a segment equals a model
 * chunk). It never passes or fails: every case reports `ok: true` with its numbers, only an
 * error is a failure. The audio is written to a buffer and released, never played.
 */
async function pocketEosChecks(params: PocketEosParams): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const root = `${baseDir()}/../provider-models`;
  const modelDir = `${root}/${POCKET_EOS_MODEL}`;
  const refPath = `${root}/${POCKET_EOS_DIR}/${POCKET_EOS_REF}`;
  const fixedPath = `${root}/${POCKET_EOS_DIR}/${POCKET_EOS_ENCODER_FIXED}`;
  for (const [what, path] of [
    ['model', modelDir],
    ['reference', refPath],
  ] as const) {
    if (!(await exists(path).catch(() => false))) {
      return [skippedCase('pocket_eos', `${what} not on the device (${path})`)];
    }
  }
  const useFixed = params.encoder === 'fixed';
  if (useFixed && !(await exists(fixedPath).catch(() => false))) {
    return [
      skippedCase('pocket_eos', `encoder-fixed.onnx missing (${fixedPath})`),
    ];
  }
  const encoder = useFixed ? 'fixed' : 'original';
  const f = (name: string): { kind: 'fs'; path: string } => ({
    kind: 'fs',
    path: `${modelDir}/${name}`,
  });
  const wanted = params.cases ?? ['D1', 'D2', 'D3', 'D6'];
  const numSteps = params.numSteps ?? 5;
  const silenceScale = params.silenceScale ?? 1;

  type Run = { name: string; text: string; seed?: number };
  const runs: Run[] = [];
  if (wanted.includes('D1')) {
    for (const seed of params.seeds ?? range(10)) {
      runs.push({ name: `D1_seed${seed}`, text: POCKET_EOS_TEXT3, seed });
    }
  }
  if (wanted.includes('D2')) {
    const seed = params.d2Seed ?? 4;
    runs.push({ name: `D2_seed${seed}`, text: POCKET_EOS_TEXT3, seed });
  }
  if (wanted.includes('D3')) {
    for (const i of range(params.d3Runs ?? 5)) {
      runs.push({ name: `D3_unseeded${i + 1}`, text: POCKET_EOS_TEXT3 });
    }
  }
  if (wanted.includes('D6')) {
    for (const [label, text] of [
      ['yes', 'Yes.'],
      ['hello', 'Hello world.'],
    ] as const) {
      for (const seed of params.d6Seeds ?? range(5)) {
        runs.push({ name: `D6_${label}_seed${seed}`, text, seed });
      }
    }
  }
  if (wanted.includes('T') && params.text) {
    for (const seed of params.seeds ?? [0]) {
      runs.push({ name: `T_seed${seed}`, text: params.text, seed });
    }
  }

  let tts: Awaited<ReturnType<typeof createTts>> | undefined;
  let ref:
    | Awaited<ReturnType<typeof createOfflineAudioBufferFromFile>>
    | undefined;
  try {
    tts = await createTts({
      initMode: 'custom',
      modelType: 'pocket',
      customConfig: {
        lmFlow: f('lm_flow.onnx'),
        lmMain: f('lm_main.onnx'),
        encoder: useFixed ? { kind: 'fs', path: fixedPath } : f('encoder.onnx'),
        decoder: f('decoder.onnx'),
        textConditioner: f('text_conditioner.onnx'),
        vocabJson: f('vocab.json'),
        tokenScoresJson: f('token_scores.json'),
      },
    });
    ref = await createOfflineAudioBufferFromFile({ kind: 'fs', path: refPath });
    const sampleRate = await tts.getSampleRate();
    for (const run of runs) {
      const extra: Record<string, string | number | boolean> = {};
      if (run.seed !== undefined) extra.seed = run.seed;
      if (params.temperature !== undefined)
        extra.temperature = params.temperature;
      const row: CaseResult = {
        name: `pocket_eos_${run.name}`,
        ok: true,
        seed: run.seed ?? null,
        extras: extra,
        encoder,
        numSteps,
        silenceScale,
      };
      const textBuf = await createOfflineTextBufferFromText(run.text);
      const audioBuf = await createEmptyOfflineAudioBuffer(sampleRate);
      const t0 = Date.now();
      try {
        const result = await tts.synthesize(textBuf, audioBuf, {
          numSteps,
          silenceScale,
          ...(Object.keys(extra).length > 0 ? { extra } : {}),
          voiceClone: { kind: 'pocket', referenceAudio: ref },
          segmentation: {
            mode: 'auto',
            policy: {
              evaluator: 'text_synthetic_auto',
              sentenceBoundary: true,
              maxLengthChars: 1000,
            } as never,
          },
          timeline: true,
        });
        row.ms = Date.now() - t0;
        row.status = result.status;
        row.perChunkSamples = (result.timeline?.segments ?? []).map(
          (s) => s.numSamples
        );
        const info = await getPipelineAudioBufferInfo(audioBuf.bufferId);
        row.totalSamples = info.numSamples ?? 0;
        row.sampleRate = info.sampleRate;
      } catch (e) {
        row.ok = false;
        row.ms = Date.now() - t0;
        row.error = String(e);
      } finally {
        await releasePipelineTextBuffer(textBuf.bufferId).catch(
          () => undefined
        );
        await releasePipelineAudioBuffer(audioBuf.bufferId).catch(
          () => undefined
        );
      }
      cases.push(row);
      console.log(`[POCKET-EOS] ${JSON.stringify(row)}`);
    }
  } catch (e) {
    cases.push({ name: 'pocket_eos_setup', ok: false, error: String(e) });
  } finally {
    if (ref)
      await releasePipelineAudioBuffer(ref.bufferId).catch(() => undefined);
    await tts?.destroy().catch(() => undefined);
  }
  return cases;
}

// ── Archive extraction (the one shared native extractor of both platforms) ─────────────────────
//
// Every archive is an uncompressed ustar file the check writes itself (no download, no model), so
// the same bytes run on both platforms: a model-shaped tree, a resume run and one hostile archive
// per attack (the extractor must refuse each with a "Blocked" reason and leave nothing outside the
// target).

/* eslint-disable no-bitwise -- byte-level tar and base64 encoding */
type TarEntry = {
  path: string;
  type?: 'file' | 'dir' | 'symlink' | 'hardlink' | 'chardev';
  data?: string;
  link?: string;
};

const TAR_TYPEFLAG = {
  file: '0',
  hardlink: '1',
  symlink: '2',
  chardev: '3',
  dir: '5',
} as const;

function tarField(
  buf: Uint8Array,
  offset: number,
  size: number,
  text: string
): void {
  for (let i = 0; i < text.length && i < size; i++) {
    buf[offset + i] = text.charCodeAt(i) & 0xff;
  }
}

function tarOctal(
  buf: Uint8Array,
  offset: number,
  size: number,
  value: number
): void {
  tarField(buf, offset, size, value.toString(8).padStart(size - 1, '0'));
}

/** Splits a path longer than 100 characters into the ustar prefix and name fields. */
function tarSplitPath(path: string): { prefix: string; name: string } {
  if (path.length <= 100) return { prefix: '', name: path };
  for (let i = path.length - 1; i > 0; i--) {
    if (path[i] === '/' && path.length - i - 1 <= 100 && i <= 155) {
      return { prefix: path.slice(0, i), name: path.slice(i + 1) };
    }
  }
  throw new Error(`tar path too long: ${path}`);
}

/** An uncompressed ustar archive; `data` is Latin-1 text (one byte per character). */
function buildTar(entries: readonly TarEntry[]): Uint8Array {
  const parts: Uint8Array[] = [];
  for (const e of entries) {
    const type = e.type ?? 'file';
    const data = type === 'file' ? e.data ?? '' : '';
    const header = new Uint8Array(512);
    const { prefix, name } = tarSplitPath(e.path);
    tarField(header, 0, 100, name);
    tarOctal(header, 100, 8, type === 'dir' ? 0o755 : 0o644);
    tarOctal(header, 108, 8, 0);
    tarOctal(header, 116, 8, 0);
    tarOctal(header, 124, 12, data.length);
    tarOctal(header, 136, 12, 0);
    tarField(header, 148, 8, '        ');
    tarField(header, 156, 1, TAR_TYPEFLAG[type]);
    tarField(header, 157, 100, e.link ?? '');
    tarField(header, 257, 6, 'ustar\0');
    tarField(header, 263, 2, '00');
    tarField(header, 345, 155, prefix);
    let sum = 0;
    for (const b of header) sum += b;
    tarField(header, 148, 8, `${sum.toString(8).padStart(6, '0')}\0 `);
    parts.push(header);
    if (data.length > 0) {
      const body = new Uint8Array(Math.ceil(data.length / 512) * 512);
      for (let i = 0; i < data.length; i++) body[i] = data.charCodeAt(i) & 0xff;
      parts.push(body);
    }
  }
  parts.push(new Uint8Array(1024));
  const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
  let at = 0;
  for (const p of parts) {
    out.set(p, at);
    at += p.length;
  }
  return out;
}

const BASE64_ALPHABET =
  'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

function toBase64(bytes: Uint8Array): string {
  const chars = BASE64_ALPHABET;
  let out = '';
  for (let i = 0; i < bytes.length; i += 3) {
    const a = bytes[i] ?? 0;
    const b = bytes[i + 1] ?? 0;
    const c = bytes[i + 2] ?? 0;
    out += chars.charAt(a >> 2) + chars.charAt(((a & 3) << 4) | (b >> 4));
    out +=
      i + 1 < bytes.length ? chars.charAt(((b & 15) << 2) | (c >> 6)) : '=';
    out += i + 2 < bytes.length ? chars.charAt(c & 63) : '=';
  }
  return out;
}

async function writeTar(
  path: string,
  entries: readonly TarEntry[]
): Promise<void> {
  await writeFile(path, toBase64(buildTar(entries)), 'base64');
}

/* eslint-enable no-bitwise */

type NativeExtract = {
  success: boolean;
  paused: boolean;
  lastEntryIndex: number;
  lastEntryPath: string;
  bytesExtracted: number;
  sha256?: string;
  reason?: string;
};

async function archiveChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  // The app-internal directory on both platforms: Android's external app directory cannot hold
  // symlinks, which the archives of this group create.
  const root = `${DocumentDirectoryPath}/${DIR}/archive-check`;
  // The SDK's no-follow delete: a hostile case may have left a link pointing out of its target.
  const removeTree = (path: string): Promise<void> =>
    native.removeFileTree(path).catch(() => undefined);
  await removeTree(root);
  await mkdir(root);
  let seq = 0;
  /** A fresh case directory with the path of its `target/` (to extract into) and its archive. */
  const caseDir = async (name: string) => {
    const dir = `${root}/${String(++seq)}-${name}`;
    await mkdir(dir);
    return { dir, target: `${dir}/target`, archive: `${dir}/test.tar` };
  };
  const extract = (
    archive: string,
    target: string,
    skip = 0,
    op = archive
  ): Promise<NativeExtract> =>
    native.extractArchive(
      archive,
      target,
      false,
      skip,
      op,
      false,
      '',
      '',
      false
    );
  const read = (path: string) => readFile(path, 'utf8').catch(() => '');

  try {
    // A model-shaped tree: nested directories, a larger file, a symlink and a hard link inside it.
    {
      const c = await caseDir('model_tree');
      const treeEntries: TarEntry[] = [
        { path: 'model/', type: 'dir' },
        { path: 'model/data/', type: 'dir' },
        { path: 'model/model.onnx', data: 'w'.repeat(40_000) },
        { path: 'model/tokens.txt', data: 'a 0\nb 1\n' },
        { path: 'model/data/en_dict', data: 'dict' },
        { path: 'model/link.txt', type: 'symlink', link: 'tokens.txt' },
      ];
      const hardEntry: TarEntry = {
        path: 'model/hard.txt',
        type: 'hardlink',
        link: 'model/tokens.txt',
      };
      await writeTar(c.archive, [...treeEntries, hardEntry]);
      const probe = await native.probeArchive(c.archive, null);
      const r = await extract(c.archive, c.target);
      // Android app storage can refuse link(2) (SELinux denies it for untrusted_app on
      // app_data_file: EACCES / EPERM), so an archive with a hard link cannot be extracted
      // there; real model archives hold none. The row reports that platform denial as skipped
      // only when the same tree without the hard link extracts cleanly.
      let hardLinkDenied = false;
      if (
        Platform.OS === 'android' &&
        r.success === false &&
        /hard\.txt/.test(r.reason ?? '')
      ) {
        const control = await caseDir('model_tree_without_hard_link');
        await writeTar(control.archive, treeEntries);
        hardLinkDenied = (await extract(control.archive, control.target))
          .success;
      }
      if (hardLinkDenied) {
        cases.push(
          skippedCase(
            'archive_extract_model_tree',
            `Android app storage refused to create the hard link (${r.reason}); the same tree without it extracts`
          )
        );
      } else {
        const sha = await native.computeFileSha256(c.archive);
        const dict = await read(`${c.target}/model/data/en_dict`);
        const viaLink = await read(`${c.target}/model/link.txt`);
        const viaHard = await read(`${c.target}/model/hard.txt`);
        cases.push({
          name: 'archive_extract_model_tree',
          ok:
            probe.ok === true &&
            r.success === true &&
            r.paused === false &&
            r.sha256 === sha &&
            dict === 'dict' &&
            viaLink === 'a 0\nb 1\n' &&
            viaHard === 'a 0\nb 1\n',
          probeOk: probe.ok,
          success: r.success,
          sha256Matches: r.sha256 === sha,
          reason: r.reason,
        });
      }
    }

    // A symlink an archive created inside the target is kept and resolves inside it. A later
    // extraction that would write THROUGH a symlink already on disk is refused, even an in-tree
    // one (libarchive ARCHIVE_EXTRACT_SECURE_SYMLINKS); real model archives contain no symlinks.
    {
      const c = await caseDir('symlink_inside_tree');
      await writeTar(`${c.dir}/first.tar`, [
        { path: 'real/', type: 'dir' },
        { path: 'real/data.txt', data: 'd' },
        { path: 'via', type: 'symlink', link: 'real' },
      ]);
      const first = await extract(`${c.dir}/first.tar`, c.target);
      const keptThroughLink = await read(`${c.target}/via/data.txt`);
      await writeTar(c.archive, [{ path: 'via/inside.txt', data: 'x' }]);
      const second = await extract(c.archive, c.target).catch(
        (e: unknown) => ({ success: false, reason: String(e) } as NativeExtract)
      );
      const written = await exists(`${c.target}/real/inside.txt`);
      cases.push({
        name: 'archive_symlink_inside_tree',
        ok:
          first.success === true &&
          keptThroughLink === 'd' &&
          second.success === false &&
          typeof second.reason === 'string' &&
          second.reason.length > 0 &&
          !written,
        first: first.success,
        keptThroughLink,
        second: second.success,
        written,
        reason: second.reason,
      });
    }

    // Probe: shorter than the expected size, not an archive at all, and a missing file.
    {
      const c = await caseDir('probe');
      await writeTar(c.archive, [{ path: 'a.txt', data: 'a' }]);
      const size = (await stat(c.archive)).size;
      const shorter = await native.probeArchive(c.archive, size + 1);
      await writeFile(
        `${c.dir}/junk.tar`,
        'this is not an archive, only some text',
        'utf8'
      );
      const junk = await native.probeArchive(`${c.dir}/junk.tar`, null);
      const missing = await native.probeArchive(`${c.dir}/missing.tar`, null);
      cases.push({
        name: 'archive_probe_codes',
        ok:
          shorter.ok === false &&
          shorter.code === 'DOWNLOAD_INTEGRITY_TRUNCATED' &&
          junk.ok === false &&
          junk.code === 'DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT' &&
          missing.ok === false &&
          missing.code === 'DOWNLOAD_INTEGRITY_TRUNCATED',
        shorter: shorter.code,
        junk: junk.code,
        missing: missing.code,
      });
    }

    // Resume, deterministic: skipEntries = K into a fresh target writes only the entries from K on
    // (the ones before are skipped, as after a pause) and the SHA-256 still covers the whole archive.
    {
      const c = await caseDir('resume_skip');
      const count = 8;
      const skip = 3;
      const entries: TarEntry[] = [];
      for (let i = 0; i < count; i++) {
        entries.push({ path: `f${i}.txt`, data: `file ${i}` });
      }
      await writeTar(c.archive, entries);
      const r = await extract(c.archive, c.target, skip);
      const sha = await native.computeFileSha256(c.archive);
      const present: number[] = [];
      for (let i = 0; i < count; i++) {
        if ((await read(`${c.target}/f${i}.txt`)) === `file ${i}`) {
          present.push(i);
        }
      }
      const expected = entries.map((_, i) => i).filter((i) => i >= skip);
      cases.push({
        name: 'archive_resume_skip_entries',
        ok:
          r.success === true &&
          r.lastEntryIndex === count - 1 &&
          r.sha256 === sha &&
          JSON.stringify(present) === JSON.stringify(expected),
        success: r.success,
        present,
        sha256Matches: r.sha256 === sha,
        reason: r.reason,
      });
    }

    // Cancel mid-run, then resume with lastEntryIndex + 1 (best effort: on a fast device the run
    // may finish before the cancel arrives; Android cancels on the first progress event).
    {
      const c = await caseDir('cancel_resume');
      const count = 3000;
      const name = (i: number) => `d/f${String(i).padStart(4, '0')}.txt`;
      const entries: TarEntry[] = [];
      for (let i = 0; i < count; i++) {
        entries.push({ path: name(i), data: `file ${i}` });
      }
      await writeTar(c.archive, entries);
      const op = `archive-check-resume-${Date.now()}`;
      let cancelled = false;
      const sub = DeviceEventEmitter.addListener(
        'extractArchiveProgress',
        (e: { operationId?: string; entryIndex?: number }) => {
          const due = Platform.OS === 'android' || (e.entryIndex ?? 0) >= 50;
          if (e.operationId === op && due && !cancelled) {
            cancelled = true;
            native.cancelExtraction(op).catch(() => undefined);
          }
        }
      );
      let first: NativeExtract;
      try {
        first = await extract(c.archive, c.target, 0, op);
      } finally {
        sub.remove();
      }
      if (first.success) {
        // The whole archive was written before the cancel reached the native side.
        cases.push(
          skippedCase(
            'archive_cancel_resume',
            'the extraction finished before the cancel arrived'
          )
        );
      } else {
        const resumeAt = first.lastEntryIndex + 1;
        const second = await extract(c.archive, c.target, resumeAt, op);
        const sha = await native.computeFileSha256(c.archive);
        cases.push({
          name: 'archive_cancel_resume',
          ok:
            first.paused === true &&
            first.lastEntryIndex >= 0 &&
            second.success === true &&
            second.sha256 === sha &&
            (await read(`${c.target}/${name(count - 1)}`)) ===
              `file ${count - 1}` &&
            (await read(`${c.target}/${name(resumeAt)}`)) ===
              `file ${resumeAt}`,
          pausedAt: first.lastEntryIndex,
          resumed: second.success,
          sha256Matches: second.sha256 === sha,
          reason: second.reason,
        });
      }
    }

    // One hostile archive per attack: refused with a "Blocked" reason, nothing outside the target.
    const hostile: {
      name: string;
      entries: (dir: string) => TarEntry[];
      guarded?: string[];
      /** Paths under the target that would reach the case dir's canary.txt through a left link. */
      throughLink?: string[];
    }[] = [
      {
        // "a/." is "a": a link a -> ".." would point at the target's parent.
        name: 'dot_suffixed_symlink',
        entries: () => [
          { path: 'a/', type: 'dir' },
          { path: 'a/.', type: 'symlink', link: '..' },
        ],
        throughLink: ['a/canary.txt'],
      },
      {
        // "./" is the target itself: the link would replace the (empty) target directory.
        name: 'target_replaced_by_link',
        entries: () => [{ path: './', type: 'symlink', link: '.' }],
        throughLink: ['canary.txt'],
      },
      {
        // Each link stays inside by its text; the chain s/up/.. leaves the target.
        name: 'symlink_chain_out',
        entries: () => [
          { path: 's/', type: 'dir' },
          { path: 's/up', type: 'symlink', link: '..' },
          { path: 'esc', type: 'symlink', link: 's/up/..' },
        ],
        throughLink: ['esc/canary.txt'],
      },
      {
        name: 'dotdot_path',
        entries: () => [{ path: '../escape.txt', data: 'x' }],
        guarded: ['escape.txt'],
      },
      {
        name: 'absolute_path',
        entries: (dir) => [{ path: `${dir}/abs-escape.txt`, data: 'x' }],
        guarded: ['abs-escape.txt'],
      },
      {
        name: 'symlink_out',
        entries: () => [{ path: 'evil', type: 'symlink', link: '../outside' }],
        guarded: ['outside'],
      },
      {
        name: 'symlink_absolute',
        entries: (dir) => [{ path: 'evil', type: 'symlink', link: dir }],
      },
      {
        name: 'write_through_symlink',
        entries: () => [
          { path: 'evil', type: 'symlink', link: '../outside' },
          { path: 'evil/payload.txt', data: 'x' },
        ],
        guarded: ['outside'],
      },
      {
        name: 'hardlink_out',
        entries: () => [
          { path: 'h', type: 'hardlink', link: '../outside.txt' },
        ],
      },
      {
        name: 'hardlink_absolute',
        entries: () => [{ path: 'h', type: 'hardlink', link: '/etc/hosts' }],
      },
      {
        name: 'device_node',
        entries: () => [{ path: 'dev', type: 'chardev' }],
      },
    ];
    for (const h of hostile) {
      const c = await caseDir(h.name);
      await writeFile(`${c.dir}/canary.txt`, 'canary', 'utf8');
      await writeTar(c.archive, h.entries(c.dir));
      const r = await extract(c.archive, c.target).catch(
        (e): Partial<NativeExtract> => ({ success: false, reason: String(e) })
      );
      const leaked: string[] = [];
      for (const guarded of h.guarded ?? []) {
        if (await exists(`${c.dir}/${guarded}`).catch(() => false)) {
          leaked.push(guarded);
        }
      }
      // A link left under the target that still leads out of it.
      for (const through of h.throughLink ?? []) {
        if ((await read(`${c.target}/${through}`)) === 'canary') {
          leaked.push(`target/${through}`);
        }
      }
      // The SDK's cleanup of a failed extraction must not reach outside the target either.
      await removeTree(c.target);
      const canaryKept = (await read(`${c.dir}/canary.txt`)) === 'canary';
      cases.push({
        name: `archive_blocks_${h.name}`,
        ok:
          r.success === false &&
          /Blocked/.test(r.reason ?? '') &&
          leaked.length === 0 &&
          canaryKept,
        success: r.success,
        reason: r.reason,
        leaked,
        canaryKept,
      });
    }
  } finally {
    await removeTree(root);
  }
  return cases;
}

/**
 * One offline run of the shared preflight (common/OfflineRunCodes.h): the engine is created and
 * the run is made through the PUBLIC JS wrapper of the module, so a check that the wrapper makes
 * before the native one (a prefix test, an own code) shows up here; the code must be the native one.
 * A run never reaches the model: an input that fails the checks rejects first.
 */
type OfflineRunOuts = {
  audio: () => Promise<string>;
  text: () => Promise<string>;
  seg: () => Promise<string>;
  /** An offline text buffer that holds `text`. */
  textFilled: (text: string) => Promise<string>;
  /** An offline audio buffer that holds samples. */
  audioFilled: () => Promise<string>;
  /** An offline segment buffer that is already populated. */
  segFilled: () => Promise<string>;
};

type OfflineRunRow = {
  name: string;
  /** The module prefix of the codes (`<MODULE>_BUFFER_EMPTY`, ...). */
  module: string;
  /**
   * The code of an empty input (language identification keeps the audio-qualified one); `null`
   * for a run whose audio buffer is an output (TTS), which has no empty-input case.
   */
  empty?: string | null;
  create: () => Promise<any>;
  /** The run through the public wrapper; `input` is the buffer under test. */
  run: (engine: any, input: string, outs: OfflineRunOuts) => Promise<unknown>;
  /** A run whose audio OUTPUT is not empty: the module's code of it. */
  output?: {
    code: string;
    run: (
      engine: any,
      populated: string,
      validIn: string,
      outs: OfflineRunOuts
    ) => Promise<unknown>;
  };
  /**
   * A run whose segment OUTPUT is already populated: `SEGMENT_INVALID_STATE`, before the run
   * (the same on both platforms).
   */
  segmentOutput?: (
    engine: any,
    populatedSeg: string,
    validIn: string,
    outs: OfflineRunOuts
  ) => Promise<unknown>;
  /** The same run straight through the TurboModule, with a live buffer of the wrong kind. */
  native?: (
    native: any,
    instanceId: string,
    input: string,
    outs: OfflineRunOuts
  ) => Promise<unknown>;
};

function offlineRunRows(): OfflineRunRow[] {
  const src = getBundledModelFileSource;
  return [
    {
      name: 'stt',
      module: 'STT',
      create: () =>
        createStt({
          modelSource: src('sherpa-onnx-whisper-tiny'),
          quantization: 'int8',
        }),
      run: async (e, input, outs) => e.transcribe(input, await outs.text()),
      native: async (native, iid, input, outs) =>
        native.transcribe(iid, input, await outs.text()),
    },
    {
      name: 'language_id',
      module: 'LANGUAGE_ID',
      empty: 'LANGUAGE_ID_AUDIO_BUFFER_EMPTY',
      create: () =>
        createLanguageId({ modelSource: src('sherpa-onnx-whisper-tiny') }),
      run: (e, input) => e.identify(input),
      segmentOutput: async (e, populatedSeg, validIn, outs) =>
        e.labelOfflineSegments(validIn, await outs.seg(), populatedSeg),
      native: (native, iid, input) =>
        native.identifyLanguageOffline(iid, input, null, null),
    },
    {
      name: 'audio_tagging',
      module: 'AUDIO_TAGGING',
      create: () =>
        createAudioTagging({
          modelSource: src('sherpa-onnx-ced-mini-audio-tagging-2024-04-19'),
        }),
      run: (e, input) => e.tag(input),
      native: (native, iid, input) =>
        native.tagAudioOffline(iid, input, null, null, null),
    },
    {
      name: 'speaker_embedding',
      module: 'SPEAKER_EMBEDDING',
      create: () =>
        createSpeakerIdentification({
          modelSource: src('nemo_en_titanet_small'),
        }),
      run: (e, input) => e.identify(input),
      segmentOutput: async (e, populatedSeg, validIn, outs) =>
        e.labelOfflineSegments(validIn, await outs.seg(), populatedSeg),
    },
    {
      name: 'enhancement',
      module: 'ENHANCEMENT',
      create: () => createEnhancement({ modelSource: src('gtcrn_simple') }),
      run: async (e, input, outs) => e.enhance(input, await outs.audio()),
      output: {
        code: 'ENHANCEMENT_OUTPUT_NOT_EMPTY',
        run: (e, populated, validIn) => e.enhance(validIn, populated),
      },
      native: async (native, iid, input, outs) =>
        native.enhanceOfflineAudioBuffers(iid, input, await outs.audio()),
    },
    {
      name: 'separation',
      module: 'SEPARATION',
      create: () =>
        createSeparation({
          modelSource: src('sherpa-onnx-spleeter-2stems-fp16'),
        }),
      run: async (e, input, outs) =>
        e.separate(input, [await outs.audio(), await outs.audio()]),
      output: {
        code: 'SEPARATION_OUTPUT_NOT_EMPTY',
        run: async (e, populated, validIn, outs) =>
          e.separate(validIn, [populated, await outs.audio()]),
      },
      native: async (native, iid, input, outs) =>
        native.separateOfflineAudioBuffers(
          iid,
          input,
          [await outs.audio(), await outs.audio()],
          null
        ),
    },
    {
      name: 'diarization',
      module: 'DIARIZATION',
      create: () =>
        createDiarization({
          segmentation: {
            modelSource: src('sherpa-onnx-pyannote-segmentation-3-0'),
          },
          embedding: { modelSource: src('nemo_en_titanet_small') },
        }),
      run: async (e, input, outs) => e.diarize(input, await outs.seg()),
      segmentOutput: async (e, populatedSeg, validIn) =>
        e.diarize(validIn, populatedSeg),
      native: async (native, iid, input, outs) =>
        native.diarizeOffline(iid, input, await outs.seg(), false, null, false),
    },
    {
      name: 'vad',
      module: 'VAD',
      create: () => createStreamingVad({ modelSource: src('silero_vad_v5') }),
      run: async (e, input, outs) =>
        e.process({ audioIn: input, segmentOut: await outs.seg() }),
      segmentOutput: async (e, populatedSeg, validIn) =>
        e.process({ audioIn: validIn, segmentOut: populatedSeg }),
    },
    {
      // The audio buffer of a TTS run is its OUTPUT: no empty-input case, the output must be
      // empty and in memory. (The reference audio of a voice-cloning run needs a Zipvoice or Pocket
      // model: see offline_run_tts_reference.)
      name: 'tts',
      module: 'TTS',
      empty: null,
      // A piper pack has no text frontend of its own: the app passes the bundled en-US lexicon
      // (read in place, as on every platform), so plain text is accepted the same on both.
      create: () =>
        createTts({
          modelSource: src('vits-piper-en_US-lessac-low'),
          modelType: 'vits',
          lexicon: bundledEnUsTtsLexicon(),
        }),
      run: async (e, input, outs) =>
        e.synthesize(await outs.textFilled('hello'), input as any),
      output: {
        code: 'TTS_AUDIO_OUT_ALREADY_POPULATED',
        run: async (e, populated, _validIn, outs) =>
          e.synthesize(await outs.textFilled('hello'), populated as any),
      },
    },
    {
      // Alignment without a model: the preflight runs for every mode before the engine.
      name: 'alignment',
      module: 'ALIGNMENT',
      create: () => createAlignment(),
      run: async (e, input, outs) =>
        e.alignTextToAudio(
          await outs.textFilled('hello world'),
          input as any,
          await outs.seg(),
          { mode: 'proportional' }
        ),
      segmentOutput: async (e, populatedSeg, validIn, outs) =>
        e.alignTextToAudio(
          await outs.textFilled('hello world'),
          validIn as any,
          populatedSeg,
          { mode: 'proportional' }
        ),
    },
  ];
}

/**
 * The input checks of the offline runs, made through the public wrappers: an empty buffer, a
 * buffer of another kind (an offline text buffer, so no wrapper takes it for a live overload)
 * and an unknown id give one code per condition, `<MODULE>_BUFFER_EMPTY` /
 * `_BUFFER_KIND_MISMATCH` / `_BUFFER_NOT_FOUND`, the same on Android and iOS; an audio output
 * that already holds samples gives the module's `_OUTPUT_NOT_EMPTY` code. Where the module's
 * TurboModule call is a plain run, a live audio buffer is tried there as well.
 */
async function offlineRunPreflightChecks(): Promise<CaseResult[]> {
  const native = TurboModuleRegistry.getEnforcing<any>('SherpaOnnx');
  const cases: CaseResult[] = [];
  for (const row of offlineRunRows()) {
    const cleanup: Array<() => Promise<unknown>> = [];
    let engine: any;
    try {
      engine = await row.create();
    } catch (e) {
      cases.push({
        name: `offline_run_${row.name}_setup`,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
      continue;
    }
    const iid: string = engine.instanceId;
    const outs: OfflineRunOuts = {
      audio: async () => {
        const b = await createEmptyOfflineAudioBuffer(16000);
        cleanup.push(() => releasePipelineAudioBuffer(b));
        return b.bufferId;
      },
      text: async () => {
        const b = await createEmptyOfflineTextBuffer();
        cleanup.push(() => releasePipelineTextBuffer(b));
        return b.bufferId;
      },
      seg: async () => {
        const b = await createEmptyOfflineSegmentBuffer();
        cleanup.push(() => releasePipelineSegmentBuffer(b));
        return b.bufferId;
      },
      textFilled: async (text) => {
        const b = await createOfflineTextBufferFromText(text);
        cleanup.push(() => releasePipelineTextBuffer(b));
        return b.bufferId;
      },
      audioFilled: async () => {
        const b = await createOfflineAudioBufferFromSamples(
          new Float32Array(16000).fill(0.01),
          16000
        );
        cleanup.push(() => releasePipelineAudioBuffer(b));
        return b.bufferId;
      },
      segFilled: async () => {
        // A finished live buffer snapshotted into an offline one: populated, whatever it holds.
        const live = await createEmptyLiveSegmentBuffer();
        cleanup.push(() => releasePipelineSegmentBuffer(live));
        await finalizeLiveSegmentBuffer(live);
        const b = await createOfflineSegmentBufferFromLive(live);
        cleanup.push(() => releasePipelineSegmentBuffer(b));
        return b.bufferId;
      },
    };
    const codeOfRun = async (run: () => Promise<unknown>) => {
      try {
        await run();
        return 'resolved';
      } catch (e) {
        return codeOf(e);
      }
    };
    try {
      const rows: Array<[string, () => Promise<unknown>, string]> = [];
      if (row.empty !== null) {
        const emptyBuf = await createEmptyOfflineAudioBuffer(16000);
        cleanup.push(() => releasePipelineAudioBuffer(emptyBuf));
        rows.push([
          'empty',
          () => row.run(engine, emptyBuf.bufferId, outs),
          row.empty ?? `${row.module}_BUFFER_EMPTY`,
        ]);
      }
      const wrongKind = await outs.text();
      rows.push([
        'wrong_kind',
        () => row.run(engine, wrongKind, outs),
        `${row.module}_BUFFER_KIND_MISMATCH`,
      ]);
      rows.push([
        'not_found',
        () => row.run(engine, 'off_00000000-0000-4000-8000-00000000c0de', outs),
        `${row.module}_BUFFER_NOT_FOUND`,
      ]);
      if (row.native != null) {
        const live = await createEmptyLiveAudioBuffer({
          sampleRate: 16000,
          ringMs: 1000,
        });
        cleanup.push(() => releasePipelineAudioBuffer(live));
        const nativeRun = row.native;
        rows.push([
          'wrong_kind_live_native',
          () => nativeRun(native, iid, live.bufferId, outs),
          `${row.module}_BUFFER_KIND_MISMATCH`,
        ]);
      }
      if (row.output != null) {
        const output = row.output;
        const populated = await outs.audioFilled();
        const validIn = await outs.audioFilled();
        rows.push([
          'output_not_empty',
          () => output.run(engine, populated, validIn, outs),
          output.code,
        ]);
      }
      if (row.segmentOutput != null) {
        const segmentOutput = row.segmentOutput;
        const populatedSeg = await outs.segFilled();
        const validIn = await outs.audioFilled();
        rows.push([
          'segment_output_populated',
          () => segmentOutput(engine, populatedSeg, validIn, outs),
          'SEGMENT_INVALID_STATE',
        ]);
      }
      if (row.name === 'tts') {
        // The text frontend the runs above rely on: the lexicon passed at init turns it on.
        cases.push({
          name: 'offline_run_tts_accepts_text',
          ok: engine.acceptsText === true,
          acceptsText: engine.acceptsText,
        });
      }
      for (const [what, run, want] of rows) {
        const got = await codeOfRun(run);
        cases.push({
          name: `offline_run_${row.name}_${what}`,
          ok: got === want,
          want,
          got,
        });
      }
    } catch (e) {
      cases.push({
        name: `offline_run_${row.name}_prepare`,
        ok: false,
        code: codeOf(e),
        message: e instanceof Error ? e.message : String(e),
      });
    } finally {
      for (const c of cleanup) await c().catch(() => undefined);
      await engine.destroy().catch(() => undefined);
    }
  }
  cases.push(
    skippedCase(
      'offline_run_tts_reference',
      'the reference audio of a run needs a Zipvoice or Pocket model; the voice-cloning checks cover it'
    )
  );
  return cases;
}

/** The names of the process's threads on Android (`/proc/self/task/<tid>/comm`), by tid. */
async function androidThreadNames(): Promise<Map<string, string>> {
  const names = new Map<string, string>();
  const tids = await readDir('/proc/self/task').catch(() => []);
  for (const entry of tids) {
    const comm = await readFile(`/proc/self/task/${entry.name}/comm`)
      .then((v) => v.trim())
      .catch(() => '');
    if (comm) names.set(entry.name, comm);
  }
  return names;
}

/**
 * Cancel of the native operations that a JS operationId stops (one native cancel registry on both
 * platforms): a decode, a save and a video audio extract, each cancelled right after it started
 * (the cancel overtakes the work that is still queued, so it always applies), and on Android that
 * no thread polls for the cancel while a decode runs.
 */
async function nativeCancelChecks(video: FileSource): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const source = fileSourceFromBundledPath(TEST_AUDIO_FILES.EN_1);
  const cancelled = async (
    name: string,
    want: string,
    start: (signal: AbortSignal) => Promise<unknown>
  ) => {
    const controller = new AbortController();
    const pending = start(controller.signal).then(
      () => 'resolved',
      (e: unknown) => codeOf(e)
    );
    controller.abort();
    const got = await pending;
    cases.push(
      got === 'resolved'
        ? skippedCase(name, 'the operation finished before the cancel')
        : { name, ok: got === want, want, got }
    );
  };
  await cancelled('cancel_decode', 'DECODE_CANCELLED', (signal) =>
    createOfflineAudioBufferFromFile(source, {
      targetSampleRateHz: 16000,
      signal,
    }).then((b) => releasePipelineAudioBuffer(b))
  );
  const clipBuf = await createOfflineAudioBufferFromFile(source, {
    targetSampleRateHz: 16000,
  });
  try {
    const path = `${baseDir()}/cancel_save.wav`;
    await cancelled('cancel_save', 'AUDIO_SAVE_CANCELLED', (signal) =>
      saveAudioAsFile(clipBuf, { kind: 'fs', path }, 'wav', { signal })
    );
    await unlink(path).catch(() => undefined);
  } finally {
    await releasePipelineAudioBuffer(clipBuf).catch(() => undefined);
  }
  const videoBuf = await createOfflineVideoBufferFromFile(video);
  try {
    await cancelled('cancel_video_extract', 'VIDEO_CANCELLED', (signal) =>
      createOfflineAudioBufferFromVideo(videoBuf, {
        targetSampleRateHz: 16000,
        signal,
      }).then((r) => releasePipelineAudioBuffer(r.audio))
    );
  } finally {
    await releasePipelineVideoBuffer(videoBuf).catch(() => undefined);
  }
  if (Platform.OS === 'android') {
    // The old poll bridge started one unnamed `Thread-<n>` per running decode; the pool workers
    // and every other thread of the process have names of their own.
    const before = await androidThreadNames();
    let finished = false;
    const run = createOfflineAudioBufferFromFile(source, {
      targetSampleRateHz: 16000,
    }).finally(() => {
      finished = true;
    });
    const during = new Map<string, string>();
    // Only a sample taken while the decode is still running says anything about its threads.
    let sampledWhileRunning = 0;
    for (let i = 0; i < 20 && !finished; i++) {
      const names = await androidThreadNames();
      if (finished) break;
      sampledWhileRunning++;
      for (const [tid, name] of names) during.set(tid, name);
      await sleep(5);
    }
    const buf = await run;
    await releasePipelineAudioBuffer(buf).catch(() => undefined);
    const pollers = [...during]
      .filter(([tid, name]) => !before.has(tid) && /^Thread-\d+$/.test(name))
      .map(([, name]) => name);
    cases.push(
      sampledWhileRunning === 0
        ? skippedCase(
            'cancel_no_poll_thread_while_decoding',
            'the decode finished before a thread sample'
          )
        : {
            name: 'cancel_no_poll_thread_while_decoding',
            ok: pollers.length === 0,
            want: 0,
            got: pollers.length,
            pollers,
            sampledWhileRunning,
          }
    );
  } else {
    cases.push(
      skippedCase('cancel_no_poll_thread_while_decoding', 'Android only')
    );
  }
  return cases;
}

// ── Public SDK subpaths ───────────────────────────────────────────────────────────────────────

async function hasBundledCheckFile(path: string): Promise<boolean> {
  return Platform.OS === 'android'
    ? existsAssets(path)
    : exists(`${MainBundlePath}/${path}`);
}

async function audioMixCheck(name: string): Promise<CaseResult> {
  const sampleRate = 16000;
  const numSamples = 1600;
  const durationUs = 100_000;
  const a = createOfflineAudioBufferFromSamples(
    new Float32Array(numSamples).fill(0.25),
    sampleRate
  );
  const cleanup: Array<() => Promise<unknown>> = [
    () => releasePipelineAudioBuffer(a),
  ];
  try {
    const b = createOfflineAudioBufferFromSamples(
      new Float32Array(numSamples).fill(-0.125),
      sampleRate
    );
    cleanup.push(() => releasePipelineAudioBuffer(b));
    const mixer = await createAudioMixer({
      sampleRate,
      channels: 1,
      durationUs,
      clips: [
        { id: 'a', source: { buffer: a }, startUs: 0 },
        { id: 'b', source: { buffer: b }, startUs: 0 },
      ],
    });
    cleanup.push(() => mixer.destroy());
    const mixed = await mixer.renderToBuffer();
    cleanup.push(() => releasePipelineAudioBuffer(mixed));
    const samples = getOfflineAudioBufferSamplesSlice(mixed, 0, numSamples);
    const [level] = await mixer.measureLevels([
      { fromUs: 0, toUs: durationUs },
    ]);
    return {
      name,
      ok:
        mixed.info.sampleRate === sampleRate &&
        mixed.info.numSamples === numSamples &&
        samples.length === numSamples &&
        Math.abs(samples[800]! - 0.125) < 1e-4 &&
        level !== undefined &&
        Math.abs(level.peak[0] - 0.125) < 1e-4,
      numSamples: mixed.info.numSamples,
      middleSample: samples[800],
      level,
    };
  } finally {
    for (const release of cleanup.reverse()) {
      await release().catch(() => undefined);
    }
  }
}

async function audioPeaksCheck(name: string): Promise<CaseResult> {
  const samples = new Float32Array(1600);
  samples.fill(-0.5, 0, 400);
  samples.fill(-0.25, 400, 800);
  samples.fill(0.125, 800, 1200);
  samples.fill(0.25, 1200);
  const buffer = createOfflineAudioBufferFromSamples(samples, 16000);
  try {
    const peaks = await computeAudioPeaks({ buffer }, { bucketUs: 50_000 });
    try {
      const values = Array.from(peaks.read());
      return {
        name,
        ok:
          peaks.bucketCount === 2 &&
          peaks.floatsPerBucket === 2 &&
          values.join(',') === '-0.5,-0.25,0.125,0.25',
        bucketCount: peaks.bucketCount,
        values,
      };
    } finally {
      await peaks.destroy().catch(() => undefined);
    }
  } finally {
    await releasePipelineAudioBuffer(buffer).catch(() => undefined);
  }
}

async function codecRoundTripCheck(name: string): Promise<CaseResult> {
  const asset = TEST_IMAGE_CODEC_FILES.png;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled image missing (${asset})`);
  }
  const path = `${baseDir()}/codec-round-trip.png`;
  const { policies: before } = await getCodecInfo();
  try {
    await configureCodecs({
      image: { decode: 'software', encode: 'software' },
    });
    const { policies } = await getCodecInfo();
    const input = await createOfflineImageBufferFromFiles(
      fileSourceFromBundledPath(asset)
    );
    try {
      const original = await ensureOfflineImageBufferFrame(input, 0);
      const output = await exportOfflineImageBufferFrame(
        input,
        0,
        { kind: 'fs', path },
        { format: 'png' }
      );
      const decoded = await createOfflineImageBufferFromFiles(output);
      try {
        const frame = await ensureOfflineImageBufferFrame(decoded, 0);
        return {
          name,
          ok:
            policies.imageDecode === 'software' &&
            policies.imageEncode === 'software' &&
            original.width === 64 &&
            original.height === 48 &&
            decoded.info.frameCount === 1 &&
            frame.width === original.width &&
            frame.height === original.height,
          policies,
          width: frame.width,
          height: frame.height,
        };
      } finally {
        await releasePipelineImageBuffer(decoded).catch(() => undefined);
      }
    } finally {
      await releasePipelineImageBuffer(input).catch(() => undefined);
    }
  } finally {
    await unlink(path).catch(() => undefined);
    await configureCodecs({
      image: { decode: before.imageDecode, encode: before.imageEncode },
    });
  }
}

async function documentCheck(name: string): Promise<CaseResult> {
  const asset = TEST_EDOC_FILES.HELLO_FB2;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled FB2 missing (${asset})`);
  }
  const source = fileSourceFromBundledPath(asset);
  const out = await createEmptyOfflineTextBuffer();
  try {
    const detected = await detectDocumentFormat(source);
    const result = await extractDocumentText(source, out);
    const text = await getOfflineTextBufferTextSlice(out, 0, 1024);
    return {
      name,
      ok:
        detected === 'fb2' &&
        result.format === 'fb2' &&
        result.sectionCount === 2 &&
        result.imageOnlySections.length === 0 &&
        text.includes('the traveler took off his cloak'),
      detected,
      sectionCount: result.sectionCount,
      text,
    };
  } catch (e) {
    if (codeOf(e) === 'DOCUMENT_ARCHIVE_DISABLED') {
      return skippedCase(name, 'libarchive is disabled in this build');
    }
    throw e;
  } finally {
    await releasePipelineTextBuffer(out).catch(() => undefined);
  }
}

async function downloadHelpersCheck(name: string): Promise<CaseResult> {
  const asset = TEST_EDOC_FILES.HELLO_FB2;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled FB2 missing (${asset})`);
  }
  const path = await resolveFileSource(
    fileSourceFromBundledPath(asset),
    'file'
  );
  const checksum = await verifyFileSha256(
    path,
    '0f8cc7be1f37614fbdfddb1f8998240db98a5c1a180c684b69f4e4f42b6e5313'
  );
  const mismatch = await verifyFileSha256(path, '0'.repeat(64));
  const url = getHuggingFaceFileUrl(
    'owner/repo',
    'refs/pr/1',
    'models/a b.onnx'
  );
  return {
    name,
    ok:
      checksum.success === true &&
      mismatch.success === false &&
      mismatch.error === 'DOWNLOAD_CHECKSUM_MISMATCH' &&
      url ===
        'https://huggingface.co/owner/repo/resolve/refs%2Fpr%2F1/models/a%20b.onnx',
    checksum,
    mismatch: mismatch.error,
    url,
  };
}

async function downloadJobsCheck(name: string): Promise<CaseResult> {
  const order: string[] = [];
  const failure = new Error('local job failed');
  const rejected = await runDownloadJobs([3, 1, 2], 2, async (index) => {
    order.push(`start ${index}`);
    if (index === 3) throw failure;
    await sleep(0);
    order.push(`finish ${index}`);
  }).then(
    () => false,
    (e: unknown) => {
      order.push('reject');
      return e === failure;
    }
  );
  return {
    name,
    ok: rejected && order.join(',') === 'start 3,start 1,finish 1,reject',
    rejected,
    order,
  };
}

async function extractionCheck(name: string): Promise<CaseResult> {
  // The iOS bundle already copies this fixture directory from Android.
  const asset = 'test_edocs/release-check.tar.bz2';
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled archive missing (${asset})`);
  }
  const archivePath = await resolveFileSource(
    fileSourceFromBundledPath(asset),
    'file'
  );
  const archives = await listBundledArchives(
    archivePath.slice(0, archivePath.lastIndexOf('/'))
  );
  const archive = archives.find((entry) => entry.archivePath === archivePath);
  if (!archive) return { name, ok: false, archivePath, archives };
  const target = `${baseDir()}/extract-bundled-archive`;
  if (await exists(target)) await unlink(target);
  try {
    const result = await extractArchive(archive, target, {
      showNotificationsEnabled: false,
    });
    const text = await readFile(`${target}/fixture.txt`, 'utf8');
    return {
      name,
      ok:
        result.success &&
        archive.format === 'tar.bz2' &&
        text === 'release check archive\n',
      result,
      text,
    };
  } catch (e) {
    if (String(e).includes('libarchive not available:')) {
      return skippedCase(name, 'libarchive is disabled in this build');
    }
    throw e;
  } finally {
    await unlink(target).catch(() => undefined);
  }
}

function memoryPressureCheck(name: string): CaseResult {
  const usage = {
    frameCacheBytesBefore: 8192,
    frameCacheBytesAfter: 1024,
    videoBuffers: 2,
    decodeSessionsDropped: 1,
    idleDecodersClosed: true,
    budgetUsedBytes: 1024,
    budgetLimitBytes: 16384,
  };
  const android = parseMemoryPressureEvent(
    JSON.stringify({
      platform: 'android',
      source: 'trimMemory',
      sdkInt: 34,
      platformLevel: 40,
      timestampMs: 42,
      native: usage,
    })
  );
  const ios = parseMemoryPressureEvent({
    platform: 'ios',
    source: 'memoryWarning',
    platformLevel: 'warning',
    timestampMs: 42,
    native: null,
  });
  return {
    name,
    ok:
      android?.level === 'critical' &&
      android.platformLevelName === 'BACKGROUND' &&
      android.timestampMs === 42 &&
      android.native?.frameCacheBytesFreed === 7168 &&
      android.native.budgetLimitBytes === 16384 &&
      android.dropped.join(',') ===
        'decodedFrames,decodeSessions,idleDecoders' &&
      ios?.level === 'critical' &&
      ios.platformLevelName === 'MEMORY_WARNING' &&
      ios.native === null &&
      ios.dropped.length === 0 &&
      parseMemoryPressureEvent('{}') === null,
    android,
    ios,
  };
}

function modelLanguagesCheck(name: string): CaseResult {
  const english = getWhisperLanguages().find((row) => row.id === 'en');
  const hints = iso6391HintsForOcrModelType('ppocr', 'ppocrv6-tiny');
  return {
    name,
    ok:
      english?.name === 'english' &&
      hints !== undefined &&
      ['zh', 'en', 'de'].every((lang) => hints.includes(lang)) &&
      !hints.includes('ja'),
    english,
    hints,
  };
}

async function pdfCheck(name: string): Promise<CaseResult> {
  if (!(await isPdfiumEnabled())) {
    return skippedCase(name, 'PDFium is disabled in this build');
  }
  const asset = TEST_PDF_FILES.DIGITAL_HELLO;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled PDF missing (${asset})`);
  }
  const out = await createEmptyOfflineTextBuffer();
  try {
    const result = await extractPdfTextLayer(
      fileSourceFromBundledPath(asset),
      out,
      { layout: 'paragraphs' }
    );
    const text = await getOfflineTextBufferTextSlice(
      out,
      0,
      result.utf16Length
    );
    return {
      name,
      ok:
        result.pageCount === 1 &&
        result.pagesWithText === 1 &&
        result.structure?.sections[0]?.href === 'page:1' &&
        text.includes('Hello World'),
      pageCount: result.pageCount,
      pagesWithText: result.pagesWithText,
      text,
    };
  } finally {
    await releasePipelineTextBuffer(out).catch(() => undefined);
  }
}

async function readerCheck(name: string): Promise<CaseResult> {
  const asset = TEST_EDOC_FILES.HELLO_FB2;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled FB2 missing (${asset})`);
  }
  const doc = await loadReaderDocument(fileSourceFromBundledPath(asset)).catch(
    (e: unknown) => {
      if (codeOf(e) === 'DOCUMENT_ARCHIVE_DISABLED') return null;
      throw e;
    }
  );
  if (!doc) return skippedCase(name, 'libarchive is disabled in this build');
  try {
    const toc = await getReaderToc(doc);
    const blocks = await getReaderBlocks(doc, 0, doc.blockCount, {
      includeText: true,
    });
    const headings = toc.map((entry) => entry.title);
    const text = blocks.map((block) => block.text).join('\n');
    return {
      name,
      ok:
        doc.format === 'fb2' &&
        doc.sections.length === 2 &&
        headings.includes('After the contest') &&
        blocks.length === doc.blockCount &&
        text.includes('the traveler took off his cloak'),
      sections: doc.sections.length,
      blockCount: doc.blockCount,
      headings,
    };
  } finally {
    await releaseReaderDocument(doc).catch(() => undefined);
  }
}

async function segmentCheck(name: string): Promise<CaseResult> {
  const buffer = await createEmptyLiveTextBuffer({
    segmentation: { mode: 'manual' },
  });
  try {
    await setPartial(buffer, 'Hello');
    await appendPartial(buffer, ' world.');
    const committed = await commitSegment(buffer);
    const count = await getSegmentCount(buffer);
    const [segment] = await getSegments(buffer, 0, 1);
    return {
      name,
      ok:
        count === 1 &&
        segment?.domain === 'text' &&
        segment.segmentId === committed.segmentId &&
        segment.reason === 'manual_commit' &&
        segment.startOffset === 0 &&
        segment.endOffset === 12 &&
        segment.text === 'Hello world.',
      count,
      segment,
    };
  } finally {
    await releasePipelineTextBuffer(buffer).catch(() => undefined);
  }
}

async function utilsCheck(name: string): Promise<CaseResult> {
  const source = bundledModelFileSource('/models\\silero_vad');
  const root = `${baseDir()}/utils-models`;
  if (await exists(root)) await unlink(root);
  try {
    await mkdir(`${root}/group/silero_vad`);
    const flat = await listModelsAtPath(root);
    const recursive = await listModelsAtPath(root, true);
    const vad = recursive.find((row) => row.folder === 'group/silero_vad');
    return {
      name,
      ok:
        source.kind === 'app' &&
        source.base ===
          (Platform.OS === 'android' ? 'apkAsset' : 'appBundle') &&
        source.path === 'models/silero_vad' &&
        flat.length === 1 &&
        flat[0]?.folder === 'group' &&
        recursive.length === 2 &&
        vad?.hint === 'vad',
      source,
      flat,
      recursive,
    };
  } finally {
    await unlink(root).catch(() => undefined);
  }
}

async function videoPreviewCheck(name: string): Promise<CaseResult> {
  const asset = TEST_VIDEO_FILES.PREVIEW_H264_AAC;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled video missing (${asset})`);
  }
  const video = await createOfflineVideoBufferFromFile(
    fileSourceFromBundledPath(asset)
  );
  try {
    const startAtUs = 1_500_000;
    const player = await createVideoPreviewPlayer(video, {
      startAtUs,
      audio: { source: 'none' },
    });
    try {
      const status = await player.getStatus();
      return {
        name,
        ok:
          status.bufferId === video.bufferId &&
          status.bufferKind === 'offlineVideoBuffer' &&
          player.initialStatus.positionUs === startAtUs &&
          status.positionUs === startAtUs &&
          status.durationUs !== null &&
          Math.abs(status.durationUs - 8_000_000) <= 100_000 &&
          status.videoSize?.width === 640 &&
          status.videoSize.height === 360 &&
          status.videoAttached === false &&
          status.audio.status === 'off',
        status,
      };
    } finally {
      await player.destroy().catch(() => undefined);
    }
  } finally {
    await releasePipelineVideoBuffer(video).catch(() => undefined);
  }
}

async function visualizationCheck(name: string): Promise<CaseResult> {
  const asset = TEST_CODEC_FILES.wav;
  if (!(await hasBundledCheckFile(asset))) {
    return skippedCase(name, `bundled WAV missing (${asset})`);
  }
  const profile = await computeAudioVisualizationProfile(
    { kind: 'file', source: fileSourceFromBundledPath(asset) },
    { barCount: 16, includeTimeline: true, frameDurationUs: 100_000 }
  );
  const { barCount, levels, frames, frameCount } = profile;
  const normalized = (level: number) =>
    Number.isFinite(level) && level >= 0 && level <= 1;
  return {
    name,
    ok:
      barCount === 16 &&
      levels.length === 16 &&
      levels.every(normalized) &&
      levels.some((level) => level > 0) &&
      frameCount > 1 &&
      frames?.length === frameCount * barCount &&
      frames.every(normalized),
    barCount,
    levels: Array.from(levels),
    frameCount,
    frameValues: frames?.length,
  };
}

const subpathChecks: ReadonlyArray<
  readonly [string, (name: string) => CaseResult | Promise<CaseResult>]
> = [
  ['audiomix_render_two_buffers', audioMixCheck],
  ['audiopeaks_read_two_buckets', audioPeaksCheck],
  ['codec_png_round_trip', codecRoundTripCheck],
  ['document_extract_fb2', documentCheck],
  ['download_local_sha256_and_hf_url', downloadHelpersCheck],
  ['download_jobs_drain_on_failure', downloadJobsCheck],
  ['extraction_bundled_tar_bz2', extractionCheck],
  ['memory_parse_pressure_stats', memoryPressureCheck],
  [
    'memory_native_pressure_delivery',
    (name) => skippedCase(name, 'requires an OS memory-pressure signal'),
  ],
  ['model_languages_known_lookups', modelLanguagesCheck],
  ['pdf_digital_text_layer', pdfCheck],
  ['reader_load_fb2', readerCheck],
  ['segment_commit_live_text', segmentCheck],
  ['utils_list_models_at_path', utilsCheck],
  ['videopreview_headless_status', videoPreviewCheck],
  [
    'videopreview_capture_frame',
    (name) => skippedCase(name, 'capture requires a mounted VideoPreviewView'),
  ],
  ['visualization_audio_spectrum', visualizationCheck],
];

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
  const runSubpathChecks = async () => {
    for (const [name, check] of subpathChecks) {
      await step(name, async () => {
        cases.push(await check(name));
      });
    }
  };
  // Optional request fields: `only: 'providers'` runs just the execution provider checks,
  // `only: 'detect_smoke'` (with `params`) just the native detect of each category's model,
  // `only: 'stt_defaults'` just the streaming STT / KWS default and chunkSize rows,
  // `only: 'live_start'` just the start contract of the cursor starters and the live-output rows,
  // `only: 'pocket_eos'` (with `params`) just the Pocket end-of-speech measurement,
  // `only: 'archive'` just the archive extractor rows (tar files the check writes itself),
  // `only: 'subpaths'` just the public SDK subpath rows,
  // `only: 'pcm'` runs just the PCM player steps, `pcmPauseRepeat: n`
  // repeats the pause check n times (a flake hunt).
  let only = '';
  let pcmPauseRepeat = 1;
  let params: unknown;
  try {
    const req = JSON.parse(await readFile(`${dir}/request.json`, 'utf8'));
    if (typeof req?.only === 'string') only = req.only;
    params = req?.params;
    if (Number.isInteger(req?.pcmPauseRepeat) && req.pcmPauseRepeat > 0) {
      pcmPauseRepeat = req.pcmPauseRepeat;
    }
  } catch {
    // an empty or unreadable request runs everything once
  }
  try {
    if (only === 'subpaths') {
      await runSubpathChecks();
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'providers') {
      // Just the execution provider rules (no audio is played, no video decoded).
      await step('providers', async () => {
        cases.push(...(await providerChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'pocket_eos') {
      // Measurement only, never part of the full run: `params` selects the cases.
      await step('pocket_eos', async () => {
        cases.push(...(await pocketEosChecks(pocketEosParams(params))));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'archive') {
      // The shared archive extractor on tar files the check writes itself (no download).
      await step('archive', async () => {
        cases.push(...(await archiveChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'qnn_pack') {
      // The QNN System API reads the SoC of a downloaded pack: `params.packDir` is the pack's
      // folder (a small QNN pack of the Qnn download category), `params.expectSoc` optionally
      // the SoC the pack was built for. Needs the QNN runtime's libQnnSystem.so in the app
      // (build with -PexampleQnnRuntime=system); without it the row says so and is skipped.
      await step('qnn_pack', async () => {
        cases.push(...(await qnnPackInfoChecks(params)));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'detect_smoke') {
      // The native detect of every category with a model on the device: see detectSmokeChecks.
      await step('detect_smoke', async () => {
        cases.push(...(await detectSmokeChecks(params)));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'stt_defaults') {
      // The streaming STT / KWS defaults and the chunkSize guards (onlineSttDefaultsChecks), and
      // the STT model option parse (sttModelOptionsChecks).
      await step('stt_defaults', async () => {
        cases.push(...(await onlineSttDefaultsChecks()));
      });
      await step('stt_model_options', async () => {
        cases.push(...(await sttModelOptionsChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'stt_init') {
      // The shared STT init: defaults, every option, invalid values, both re-init rules.
      await step('stt_init', async () => {
        cases.push(...(await sttInitChecks(params)));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'tts_init') {
      // The shared TTS init and generation options: defaults, every option, invalid values, both re-init rules.
      await step('tts_init', async () => {
        cases.push(...(await ttsInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'punctuation_init') {
      // The shared punctuation init (offline + streaming): defaults, every option, invalid values, quantization and both re-init rules.
      await step('punctuation_init', async () => {
        cases.push(...(await punctuationInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'enhancement_init') {
      // The shared enhancement init (offline + streaming): defaults, every option, invalid values, quantization and both re-init rules.
      await step('enhancement_init', async () => {
        cases.push(...(await enhancementInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'separation_init') {
      // The shared separation init: defaults, every option, invalid values, quantization and both re-init rules.
      await step('separation_init', async () => {
        cases.push(...(await separationInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'diarization_init') {
      // The shared diarization init (offline and streaming engine): defaults, every option, invalid values, quantization and both re-init rules.
      await step('diarization_init', async () => {
        cases.push(...(await diarizationInitChecks()));
      });
      await step('diarization_streaming_init', async () => {
        cases.push(...(await streamingDiarizationInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'audio_tagging_init') {
      // The shared audio tagging init: defaults, every option, invalid values, quantization, the topK echo and both re-init rules.
      await step('audio_tagging_init', async () => {
        cases.push(...(await audioTaggingInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'kws_init') {
      // The shared keyword spotting init: defaults, every option, invalid values, quantization, re-init rules and the stopped worker.
      await step('kws_init', async () => {
        cases.push(...(await kwsInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'language_id_init') {
      // The shared language identification init: defaults, every option, invalid values, quantization and both re-init rules.
      await step('language_id_init', async () => {
        cases.push(...(await languageIdInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'ocr_init') {
      // The shared OCR init: defaults, every option, invalid values, quantization, both re-init rules, destroy / re-init during a recognize and the early-cancel parity.
      await step('ocr_init', async () => {
        cases.push(...(await ocrInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'alignment_init') {
      // The shared alignment init: no-model engine, defaults, every option, invalid values (numThreads 0 included), quantization, re-init rules, destroy / re-init during a long accurate run and the forced-CTC lease.
      await step('alignment_init', async () => {
        cases.push(...(await alignmentInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'speaker_embedding_init') {
      // The shared speaker embedding init: defaults, every option, invalid values, quantization, re-init and manager rules.
      await step('language_id_init', async () => {
        cases.push(...(await languageIdInitChecks()));
      });
      await step('speaker_embedding_init', async () => {
        cases.push(...(await speakerEmbeddingInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'vad_init') {
      // The shared VAD init: defaults, every option, invalid values and the failed re-init.
      await step('vad_init', async () => {
        cases.push(...(await vadInitChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'qnn_engine') {
      // The QNN engine wiring with a downloaded QNN pack (`params.packDir`, optionally
      // `expectSoc`, `repeat`, `streamingPackDir`): see qnnEngineChecks.
      await step('qnn_engine', async () => {
        cases.push(...(await qnnEngineChecks(params)));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'offline_run') {
      // The input checks of the offline runs and the native cancel of decode / save / video.
      await step('offline_run_preflight', async () => {
        cases.push(...(await offlineRunPreflightChecks()));
      });
      await step('native_cancel', async () => {
        cases.push(...(await nativeCancelChecks(clip)));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'live_start') {
      // Just the start contract of the cursor starters.
      await step('live_start_contract', async () => {
        cases.push(...(await cursorStarterContractChecks()));
      });
      await step('live_output_gone', async () => {
        cases.push(...(await liveOutputGoneChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      for (const c of cases) {
        console.log(
          `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
        );
      }
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    if (only === 'pcm') {
      for (let i = 0; i < pcmPauseRepeat; i++) {
        await step('pcm_pause', async () => {
          const rows = await pcmPauseChecks();
          cases.push(
            ...(pcmPauseRepeat > 1
              ? rows.map((r) => ({ ...r, name: `${r.name}#${i + 1}` }))
              : rows)
          );
        });
      }
      await step('pcm_restart', async () => {
        cases.push(...(await pcmRestartChecks()));
      });
      await step('pcm_live_release', async () => {
        cases.push(...(await pcmLiveReleaseChecks()));
      });
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
      return;
    }
    await step('retention', async () => {
      cases.push(...(await retentionChecks(clip)));
    });
    await step('tap_options', async () => {
      cases.push(...(await tapOptionChecks(clip)));
    });
    await step('priming', async () => {
      cases.push(...(await primingChecks(clip)));
    });
    await step('live_priming', async () => {
      cases.push(...(await livePrimingChecks(clip)));
    });
    await step('held_audio', async () => {
      cases.push(
        ...(await heldAudioChecks(
          clip,
          fileSourceFromBundledPath(TEST_VIDEO_FILES.TAIL_10FPS_H264_AAC)
        ))
      );
    });
    await step('audio_retention', async () => {
      cases.push(...(await audioRetentionChecks()));
    });
    await step('pcm_pause', async () => {
      cases.push(...(await pcmPauseChecks()));
    });
    await step('pcm_restart', async () => {
      cases.push(...(await pcmRestartChecks()));
    });
    await step('pcm_live_release', async () => {
      cases.push(...(await pcmLiveReleaseChecks()));
    });
    await step('text_progress', async () => {
      cases.push(await textProgressCheck());
    });
    await step('licenses', async () => {
      cases.push(...(await licenseFieldChecks()));
    });
    await step('error_codes', async () => {
      cases.push(...(await errorCodeChecks()));
    });
    await step('live_start_contract', async () => {
      cases.push(...(await cursorStarterContractChecks()));
    });
    await step('live_output_gone', async () => {
      cases.push(...(await liveOutputGoneChecks()));
    });
    await step('stt_stream_tail', async () => {
      cases.push(...(await streamingSttTailChecks()));
    });
    await step('stt_defaults', async () => {
      cases.push(...(await onlineSttDefaultsChecks()));
    });
    await step('stt_model_options', async () => {
      cases.push(...(await sttModelOptionsChecks()));
    });
    await step('stt_init', async () => {
      cases.push(...(await sttInitChecks(params)));
    });
    await step('tts_init', async () => {
      cases.push(...(await ttsInitChecks()));
    });
    await step('vad_init', async () => {
      cases.push(...(await vadInitChecks()));
    });
    await step('punctuation_init', async () => {
      cases.push(...(await punctuationInitChecks()));
    });
    await step('enhancement_init', async () => {
      cases.push(...(await enhancementInitChecks()));
    });
    await step('separation_init', async () => {
      cases.push(...(await separationInitChecks()));
    });
    await step('speaker_embedding_init', async () => {
      cases.push(...(await speakerEmbeddingInitChecks()));
    });
    await step('language_id_init', async () => {
      cases.push(...(await languageIdInitChecks()));
    });
    await step('audio_tagging_init', async () => {
      cases.push(...(await audioTaggingInitChecks()));
    });
    await step('diarization_init', async () => {
      cases.push(...(await diarizationInitChecks()));
    });
    await step('diarization_streaming_init', async () => {
      cases.push(...(await streamingDiarizationInitChecks()));
    });
    await step('kws_init', async () => {
      cases.push(...(await kwsInitChecks()));
    });
    await step('ocr_init', async () => {
      cases.push(...(await ocrInitChecks()));
    });
    await step('alignment_init', async () => {
      cases.push(...(await alignmentInitChecks()));
    });
    await step('pipeline_control_after_complete', async () => {
      cases.push(...(await pipelineControlAfterCompleteChecks()));
    });
    await step('providers', async () => {
      cases.push(...(await providerChecks()));
    });
    await step('archive', async () => {
      cases.push(...(await archiveChecks()));
    });
    await step('offline_run_preflight', async () => {
      cases.push(...(await offlineRunPreflightChecks()));
    });
    await step('native_cancel', async () => {
      cases.push(...(await nativeCancelChecks(clip)));
    });
    await runSubpathChecks();
  } catch (e) {
    error = String(e);
  }
  await save();
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    () => undefined
  );
  for (const c of cases) {
    console.log(
      `[RELEASE-CHECKS] ${verdictOf(c)} ${c.name} ${JSON.stringify(c)}`
    );
  }
  console.log(`[RELEASE-CHECKS] finished ${totalsOf(cases)}`);
}
