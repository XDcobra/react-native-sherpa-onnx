import { Platform, TurboModuleRegistry } from 'react-native';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  exists,
  moveFile,
  readFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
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
  createOfflineAudioBufferFromLive,
  finalizeLiveAudioBuffer,
  getLiveAudioBufferSamplesSlice,
  getOfflineAudioBufferSamplesSlice,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { releasePipelineImageBuffer } from 'react-native-sherpa-onnx/imagebuffer';
import {
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';
import {
  getAvailableProviders,
  getCoreMlSupport,
} from 'react-native-sherpa-onnx/provider';
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { getBundledModelFileSource } from './modelConfig';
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
 * audio priming, the audio a live buffer holds, the live video events, the live
 * audio retention cap, the text pipeline progress and the native codes for a
 * missing instance. A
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
 * Execution providers: the probes and the init fallback.
 * - getAvailableProviders asks ONNX Runtime (cpu always; CoreML on iOS).
 * - iOS getCoreMlSupport: the provider is compiled; canInit compiled a Core ML
 *   model; hasAccelerator is false on the simulator.
 * - An engine created with an accelerated provider reports the provider that
 *   runs; a CoreML config file that cannot be read falls back to cpu at init.
 */
async function providerChecks(): Promise<CaseResult[]> {
  const cases: CaseResult[] = [];
  const available = await getAvailableProviders();
  cases.push({
    name: 'providers_available_from_ort',
    ok:
      // Android lists the ONNX Runtime Java names (CPU, XNNPACK, ...).
      (available.includes('CPUExecutionProvider') ||
        available.includes('CPU')) &&
      (Platform.OS !== 'ios' || available.includes('CoreMLExecutionProvider')),
    available,
  });
  if (Platform.OS === 'ios') {
    const support = await getCoreMlSupport();
    const simulator =
      (Platform.constants as { isSimulator?: boolean } | undefined)
        ?.isSimulator === true;
    cases.push({
      name: 'coreml_support_probe',
      ok:
        support.providerCompiled &&
        support.canInit &&
        (!simulator || support.hasAccelerator === false),
      ...support,
      simulator,
    });
  }
  const accelerated = Platform.OS === 'ios' ? 'coreml' : 'xnnpack';
  // Android: ONNX Runtime has no Core ML, so the init plans and reports cpu.
  const unavailable = Platform.OS === 'ios' ? [] : ['coreml'];
  const model = getBundledModelFileSource('silero_vad_v5');
  for (const provider of [
    accelerated,
    'coreml:/no/such/provider.config',
    ...unavailable,
  ]) {
    if (provider.startsWith('coreml:') && Platform.OS !== 'ios') continue;
    try {
      const vad = await createStreamingVad({ modelSource: model, provider });
      const ep = (vad as { executionProvider?: string }).executionProvider;
      await vad.destroy();
      cases.push({
        name: provider.includes(':')
          ? 'provider_unreadable_config_falls_back_to_cpu'
          : unavailable.includes(provider)
          ? 'provider_missing_in_ort_reports_cpu'
          : 'provider_engine_reports_execution_provider',
        ok:
          provider.includes(':') || unavailable.includes(provider)
            ? ep === 'cpu'
            : ep === 'cpu' || ep === provider,
        provider,
        executionProvider: ep,
      });
    } catch (e) {
      cases.push({
        name: `provider_init_${provider}`,
        ok: false,
        error: String(e),
      });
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
  // Optional request fields: `only: 'pcm'` runs just the PCM player steps, `pcmPauseRepeat: n`
  // repeats the pause check n times (a flake hunt).
  let only = '';
  let pcmPauseRepeat = 1;
  try {
    const req = JSON.parse(await readFile(`${dir}/request.json`, 'utf8'));
    if (typeof req?.only === 'string') only = req.only;
    if (Number.isInteger(req?.pcmPauseRepeat) && req.pcmPauseRepeat > 0) {
      pcmPauseRepeat = req.pcmPauseRepeat;
    }
  } catch {
    // an empty or unreadable request runs everything once
  }
  try {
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
      await save();
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => undefined
      );
      console.log(
        `[RELEASE-CHECKS] finished ${cases.filter((c) => c.ok).length}/${
          cases.length
        }`
      );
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
    await step('text_progress', async () => {
      cases.push(await textProgressCheck());
    });
    await step('licenses', async () => {
      cases.push(...(await licenseFieldChecks()));
    });
    await step('error_codes', async () => {
      cases.push(...(await errorCodeChecks()));
    });
    await step('providers', async () => {
      cases.push(...(await providerChecks()));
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
