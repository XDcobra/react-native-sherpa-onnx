import {
  appendSamplesToLiveAudioBuffer,
  createEmptyLiveAudioBuffer,
  createOfflineAudioBufferFromFile,
  finalizeLiveAudioBuffer,
  getOfflineAudioBufferSamplesSlice,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import { fileSourceFromBundledPath } from './fileSourceFromUri';

const SAMPLE_RATE = 16000;
const GAP_SECONDS = 4;
/** Clip speech counts as started when a 50 ms window exceeds this RMS. */
const ONSET_RMS = 0.02;

export interface TimelineCheckRow {
  index: number;
  text: string;
  startTimeUs: number | null;
  firstTokenUs: number | null;
  expectedOnsetUs: number;
  deltaMs: number | null;
}

export interface TimelineCheckResult {
  rows: TimelineCheckRow[];
  monotonic: boolean;
  maxAbsDeltaMs: number;
  durationMs: number;
}

interface TranscribeEngine {
  transcribe(
    liveAudioId: string,
    liveTextId: string,
    options: { chunkSize: number }
  ): Promise<{ completed: Promise<unknown>; stop(): Promise<void> }>;
}

function speechOnsetSeconds(samples: Float32Array): number {
  const win = SAMPLE_RATE / 20;
  for (let i = 0; i + win <= samples.length; i += win) {
    let sum = 0;
    for (let j = 0; j < win; j++) {
      const v = samples[i + j] ?? 0;
      sum += v * v;
    }
    if (Math.sqrt(sum / win) >= ONSET_RMS) return i / SAMPLE_RATE;
  }
  return 0;
}

async function loadClip(path: string): Promise<Float32Array> {
  const buf = await createOfflineAudioBufferFromFile(
    fileSourceFromBundledPath(path),
    { targetSampleRateHz: SAMPLE_RATE, forceMono: true }
  );
  try {
    const info = await getPipelineAudioBufferInfo(buf.bufferId);
    const frames = Math.round(
      ((info?.durationUs ?? 0) / 1_000_000) * SAMPLE_RATE
    );
    return getOfflineAudioBufferSamplesSlice(buf.bufferId, 0, frames);
  } finally {
    await releasePipelineAudioBuffer(buf.bufferId).catch(() => {});
  }
}

/**
 * Builds a known timeline (silence, clip, silence, clip, ...), streams it
 * through a streaming STT pipeline and compares the first token of every
 * committed segment (`startTimeUs + timestampsUs[0]`) with the clip's speech
 * onset in that timeline. No audio is played.
 */
export async function runLiveSegmentTimelineCheck(
  engine: TranscribeEngine,
  clipPaths: string[]
): Promise<TimelineCheckResult> {
  const clips = [] as Float32Array[];
  for (const p of clipPaths) clips.push(await loadClip(p));

  const gap = new Float32Array(GAP_SECONDS * SAMPLE_RATE);
  const parts: Float32Array[] = [gap];
  const onsetsUs: number[] = [];
  let cursor = gap.length;
  for (const clip of clips) {
    onsetsUs.push(
      Math.round((cursor / SAMPLE_RATE + speechOnsetSeconds(clip)) * 1e6)
    );
    parts.push(clip, gap);
    cursor += clip.length + gap.length;
  }
  const total = new Float32Array(cursor);
  let at = 0;
  for (const part of parts) {
    total.set(part, at);
    at += part.length;
  }

  const live = await createEmptyLiveAudioBuffer({
    sampleRate: SAMPLE_RATE,
    channelCount: 1,
    ringMs: Math.ceil((cursor / SAMPLE_RATE) * 1000) + 30_000,
    retention: 'auto',
    streamEvents: { framesAppended: { enabled: false, minIntervalMs: 0 } },
  });
  const text = await createEmptyLiveTextBuffer({
    streamEvents: { partial: { enabled: false, minIntervalMs: 0 } },
  });
  const startedAt = Date.now();
  try {
    const pipeline = await engine.transcribe(live.bufferId, text.bufferId, {
      chunkSize: 3200,
    });
    const chunk = SAMPLE_RATE; // 1 s per append
    for (let i = 0; i < total.length; i += chunk) {
      appendSamplesToLiveAudioBuffer(
        live.bufferId,
        total.subarray(i, Math.min(i + chunk, total.length)),
        SAMPLE_RATE
      );
    }
    await finalizeLiveAudioBuffer(live.bufferId);
    await pipeline.completed;

    const count = await getLiveTextBufferSegmentCount(text.bufferId);
    const segments =
      count > 0
        ? await getLiveTextBufferSegments(text.bufferId, 0, count, {
            includeTokens: true,
            includeTimestamps: true,
          })
        : [];
    const rows: TimelineCheckRow[] = segments.map((seg, index) => {
      const startTimeUs = seg.startTimeUs ?? null;
      const firstRel = seg.timestampsUs?.[0];
      const firstTokenUs =
        startTimeUs != null && firstRel != null ? startTimeUs + firstRel : null;
      const expectedOnsetUs = onsetsUs[index] ?? -1;
      return {
        index,
        text: seg.text.trim(),
        startTimeUs,
        firstTokenUs,
        expectedOnsetUs,
        deltaMs:
          firstTokenUs != null && expectedOnsetUs >= 0
            ? Math.round((firstTokenUs - expectedOnsetUs) / 1000)
            : null,
      };
    });
    let monotonic = true;
    for (let i = 1; i < rows.length; i++) {
      const prev = rows[i - 1]?.startTimeUs;
      const cur = rows[i]?.startTimeUs;
      if (prev == null || cur == null || cur <= prev) monotonic = false;
    }
    return {
      rows,
      monotonic,
      maxAbsDeltaMs: rows.reduce(
        (m, r) => Math.max(m, Math.abs(r.deltaMs ?? 0)),
        0
      ),
      durationMs: Date.now() - startedAt,
    };
  } finally {
    await releasePipelineTextBuffer(text.bufferId).catch(() => {});
    await releasePipelineAudioBuffer(live.bufferId).catch(() => {});
  }
}
