import { TurboModuleRegistry } from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import type { OfflineImageBufferRef } from '../imagebuffer/types';
import type {
  PipelineVideoBufferIdSource,
  PipelineVideoBufferKind,
} from '../videobuffer/types';
import { resolvePipelineVideoBufferId } from '../videobuffer/ids';
import { buildFraming, canvasColorOf } from '../videobuffer/framing';
import { createAudioMixer } from '../audiomix';
import type { AudioMixer } from '../audiomix/types';
import { encodeComposition } from './composition';
import { prepareExportComposition } from '../videobuffer/exportComposition';
import { prepareColor } from '../videobuffer/color';
import type { PreparedComposition } from '../videobuffer/layers';
import { videoTextsToJson } from '../videobuffer/texts';
import {
  addTypedListener,
  emitLocalPreviewEvent,
  parseSeekResult,
} from './events';
import { getOfflineImageBufferInfo } from '../imagebuffer';
import type {
  VideoPreviewComposition,
  VideoPreviewEventOf,
  VideoPreviewEventType,
  VideoPreviewFrameCapture,
  VideoPreviewPlayer,
  VideoPreviewPlayerOptions,
  VideoPreviewRendererStats,
  VideoPreviewStatus,
} from './types';
import { VideoPreviewError, VideoPreviewErrorCode } from './types';
import {
  asVideoPreviewPlayerId,
  nativeErrorToPreview,
  validateCreateOptions,
  validateSeekUs,
  validateVolume,
} from './validate';

const NativeSherpaOnnx = TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

let requestSeq = 0;
function nextRequestId(): string {
  requestSeq += 1;
  return `vprev_req_${requestSeq}`;
}

function parseSnapshot(raw: Record<string, unknown>): VideoPreviewStatus {
  return {
    playerId: asVideoPreviewPlayerId(String(raw.playerId ?? '')),
    bufferId: String(raw.bufferId ?? ''),
    bufferKind: (raw.bufferKind as PipelineVideoBufferKind) ?? 'offline',
    state: (raw.state as VideoPreviewStatus['state']) ?? 'idle',
    positionUs: Number(raw.positionUs ?? 0),
    durationUs: raw.durationUs == null ? null : Number(raw.durationUs),
    seekableRange: {
      startUs: Number(
        (raw.seekableRange as { startUs?: number } | undefined)?.startUs ?? 0
      ),
      endUs: Number(
        (raw.seekableRange as { endUs?: number } | undefined)?.endUs ?? 0
      ),
    },
    liveEdgeUs: raw.liveEdgeUs == null ? null : Number(raw.liveEdgeUs),
    atLiveEdge: Boolean(raw.atLiveEdge),
    playbackRate: 1,
    videoAttached: Boolean(raw.videoAttached),
    audio: (raw.audio as VideoPreviewStatus['audio']) ?? { status: 'off' },
    videoSize: sizeOrNull(raw.videoSize),
    stats: {
      framesRendered: Number(
        (raw.stats as { framesRendered?: number } | undefined)
          ?.framesRendered ?? 0
      ),
      framesDropped: Number(
        (raw.stats as { framesDropped?: number } | undefined)?.framesDropped ??
          0
      ),
      audioUnderruns: Number(
        (raw.stats as { audioUnderruns?: number } | undefined)
          ?.audioUnderruns ?? 0
      ),
      avOffsetMs: Number(
        (raw.stats as { avOffsetMs?: number } | undefined)?.avOffsetMs ?? 0
      ),
      renderer: parseRendererStats(
        (raw.stats as { renderer?: unknown } | undefined)?.renderer
      ),
      sync: parseSyncStats((raw.stats as { sync?: unknown } | undefined)?.sync),
    },
    composition: parseCompositionInfo(raw.composition),
  };
}

function parseSyncStats(raw: unknown): VideoPreviewStatus['stats']['sync'] {
  if (raw == null || typeof raw !== 'object') {
    return null;
  }
  const r = raw as Record<string, unknown>;
  if (r.frames == null) {
    return null;
  }
  return {
    offsetMs: Number(r.offsetMs ?? 0),
    windowMaxAbsMs: Number(r.windowMaxAbsMs ?? 0),
    meanMs: Number(r.meanMs ?? 0),
    maxAbsMs: Number(r.maxAbsMs ?? 0),
    driftMsPerMin: Number(r.driftMsPerMin ?? 0),
    frames: Number(r.frames ?? 0),
    frameMs: Number(r.frameMs ?? 0),
  };
}

function parseCompositionInfo(raw: unknown): VideoPreviewStatus['composition'] {
  if (raw == null || typeof raw !== 'object') {
    return null;
  }
  const r = raw as Record<string, unknown>;
  const audio = String(r.audio ?? 'track');
  return {
    durationUs: Number(r.durationUs ?? 0),
    frames: Number(r.frames ?? 0),
    fps: Number(r.fps ?? 0),
    pieces: Number(r.pieces ?? 0),
    overlays: Number(r.overlays ?? 0),
    audio: audio === 'none' || audio === 'mix' ? audio : 'track',
  };
}

/**
 * The sound of a composition on the native side: a mix plan gets a mixer the
 * player owns (destroyed with it), a mixer you made is attached as it is.
 */
interface CompositionMixState {
  owned: AudioMixer | null;
  attached: AudioMixer | null;
  /** The clip's buffer, and the VideoBuffers opened for the composition's files. */
  bufferId: string;
  sources: PreparedComposition | null;
  defaults: import('./composition').CompositionFramingDefaults;
}

function numOrNull(v: unknown): number | null {
  return v == null || !Number.isFinite(Number(v)) ? null : Number(v);
}

function sizeOrNull(v: unknown): { width: number; height: number } | null {
  if (v == null || typeof v !== 'object') {
    return null;
  }
  const s = v as { width?: unknown; height?: unknown };
  const width = Number(s.width ?? 0);
  const height = Number(s.height ?? 0);
  return width > 0 && height > 0 ? { width, height } : null;
}

function parseRendererStats(raw: unknown): VideoPreviewRendererStats | null {
  if (raw == null || typeof raw !== 'object') {
    return null;
  }
  const r = raw as Record<string, unknown>;
  const decoders = Array.isArray(r.decoders)
    ? (r.decoders as Array<Record<string, unknown>>).map((d) => ({
        provider: String(d.provider ?? ''),
        path: String(d.path ?? ''),
        ...(typeof d.source === 'number' ? { source: d.source } : {}),
        ...(typeof d.tier === 'string' ? { tier: d.tier } : {}),
      }))
    : [];
  const requested = String(r.requested ?? 'auto');
  return {
    kind: r.kind === 'compositor' ? 'compositor' : 'platform',
    requested:
      requested === 'compositor' || requested === 'platform'
        ? requested
        : 'auto',
    fps: Number(r.fps ?? 0),
    framesPresented: Number(r.framesPresented ?? 0),
    framesDropped: Number(r.framesDropped ?? 0),
    prerollSkipped: Number(r.prerollSkipped ?? 0),
    gpuMsPerFrame: numOrNull(r.gpuMsPerFrame),
    renderMsPerFrame: numOrNull(r.renderMsPerFrame),
    bindMsPerFrame: numOrNull(r.bindMsPerFrame),
    gpu: r.gpu == null || r.gpu === '' ? null : String(r.gpu),
    decoders,
    canvas: sizeOrNull(r.canvas),
    view: sizeOrNull(r.view),
    fellBack: Boolean(r.fellBack),
    dynamicRange:
      r.dynamicRange === 'hlg' || r.dynamicRange === 'pq'
        ? r.dynamicRange
        : 'sdr',
    dynamicRangeReason: String(r.dynamicRangeReason ?? ''),
  };
}

function wrapPlayer(
  snapshot: VideoPreviewStatus,
  options: VideoPreviewPlayerOptions | undefined,
  mixState: CompositionMixState
): VideoPreviewPlayer {
  let destroyed = false;
  const id = snapshot.playerId;
  let lastState = snapshot.state;
  let loopEnabled = options?.loop === true;
  let lastLoopReplayMs = 0;

  const snapshotFromCommand = async (
    raw: unknown
  ): Promise<VideoPreviewStatus> => {
    if (raw && typeof raw === 'object' && 'state' in (raw as object)) {
      return parseSnapshot(raw as Record<string, unknown>);
    }
    return parseSnapshot(
      (await NativeSherpaOnnx.getVideoPreviewPlayerStatus(id)) as Record<
        string,
        unknown
      >
    );
  };

  const publishSnapshot = async (
    _reason: string,
    raw?: unknown
  ): Promise<void> => {
    const s = await snapshotFromCommand(raw);
    const previousState = lastState;
    lastState = s.state;
    emitLocalPreviewEvent(id, {
      type: 'stateChanged',
      state: s.state,
      previousState,
      positionUs: s.positionUs,
    });
    emitLocalPreviewEvent(id, {
      type: 'progress',
      positionUs: s.positionUs,
      seekableRange: s.seekableRange,
      liveEdgeUs: s.liveEdgeUs,
      nativeTimestampMs: Date.now(),
    });
  };

  const guard = async <T>(fn: () => Promise<T>): Promise<T> => {
    if (destroyed) {
      throw new VideoPreviewError(
        VideoPreviewErrorCode.VIDEO_PREVIEW_DESTROYED,
        'player destroyed'
      );
    }
    try {
      return await fn();
    } catch (e) {
      const err = nativeErrorToPreview(e);
      // A seek still running when the app destroyed the player rejects with
      // VIDEO_PREVIEW_DESTROYED; that is the app's own destroy, not an error.
      const ownDestroy =
        destroyed && err.code === VideoPreviewErrorCode.VIDEO_PREVIEW_DESTROYED;
      if (!ownDestroy) {
        options?.onError?.(err);
      }
      throw err;
    }
  };

  const player: VideoPreviewPlayer = {
    playerId: id,
    bufferId: snapshot.bufferId,
    initialStatus: snapshot,
    play: () =>
      guard(async () => {
        const r = await NativeSherpaOnnx.videoPreviewPlay(id, nextRequestId());
        await publishSnapshot('play', r as unknown);
        return r;
      }),
    pause: () =>
      guard(async () => {
        const r = await NativeSherpaOnnx.videoPreviewPause(id, nextRequestId());
        await publishSnapshot('pause', r as unknown);
        return r;
      }),
    seekTo: (positionUs, opts) => {
      validateSeekUs(positionUs);
      return guard(async () => {
        const r = parseSeekResult(
          await NativeSherpaOnnx.videoPreviewSeek(
            id,
            positionUs,
            opts?.mode ?? 'exact',
            false,
            nextRequestId()
          )
        );
        await publishSnapshot('seekTo');
        return r;
      });
    },
    seekBy: (deltaUs, opts) => {
      validateSeekUs(deltaUs);
      return guard(async () => {
        const r = parseSeekResult(
          await NativeSherpaOnnx.videoPreviewSeek(
            id,
            deltaUs,
            opts?.mode ?? 'exact',
            true,
            nextRequestId()
          )
        );
        await publishSnapshot('seekBy');
        return r;
      });
    },
    seekToLiveEdge: () =>
      guard(async () => {
        const r = parseSeekResult(
          await NativeSherpaOnnx.videoPreviewSeekToLiveEdge(id, nextRequestId())
        );
        await publishSnapshot('seekToLiveEdge');
        return r;
      }),
    stepFrame: (direction) => {
      if (direction !== 1 && direction !== -1) {
        return Promise.reject(
          new VideoPreviewError(
            VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
            'direction must be 1 or -1'
          )
        );
      }
      return guard(async () => {
        const r = parseSeekResult(
          await NativeSherpaOnnx.videoPreviewStepFrame(
            id,
            direction,
            nextRequestId()
          )
        );
        await publishSnapshot('stepFrame');
        return r;
      });
    },
    setVolume: (volume) => {
      validateVolume(volume);
      return guard(() => NativeSherpaOnnx.videoPreviewSetVolume(id, volume));
    },
    setMuted: (muted) =>
      guard(() => NativeSherpaOnnx.videoPreviewSetMuted(id, muted)),
    setLoop: (loop) =>
      guard(async () => {
        loopEnabled = loop;
        await NativeSherpaOnnx.videoPreviewSetLoop(id, loop);
        if (loop && lastState === 'ended') {
          lastLoopReplayMs = Date.now();
          await NativeSherpaOnnx.videoPreviewPlay(id, nextRequestId());
          await publishSnapshot('loop_replay_from_setLoop');
        }
      }),
    getStatus: () =>
      guard(async () =>
        parseSnapshot(
          (await NativeSherpaOnnx.getVideoPreviewPlayerStatus(id)) as Record<
            string,
            unknown
          >
        )
      ),
    updateComposition: (composition) =>
      guard(async () => {
        const raw = await applyComposition(id, composition, mixState);
        const s = parseSnapshot(raw);
        await publishSnapshot('updateComposition', raw);
        return s;
      }),
    captureFrame: (opts) =>
      guard(async (): Promise<VideoPreviewFrameCapture> => {
        if (options?.renderer === 'platform') {
          throw new VideoPreviewError(
            VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE,
            "captureFrame needs the compositor renderer: create the player with renderer: 'compositor'"
          );
        }
        const raw = (await NativeSherpaOnnx.videoPreviewCaptureFrame(id, {
          compareTo: opts?.compareTo?.bufferId,
        })) as Record<string, unknown>;
        if (raw.errorCode) {
          throw nativeErrorToPreview({
            code: String(raw.errorCode),
            message: String(raw.message ?? raw.errorCode),
          });
        }
        const info = await getOfflineImageBufferInfo(
          String(raw.imageBufferId) as never
        );
        const out: VideoPreviewFrameCapture = {
          image: {
            info,
            bufferId: info.bufferId as OfflineImageBufferRef['bufferId'],
          },
          width: Number(raw.width ?? 0),
          height: Number(raw.height ?? 0),
          sourcePtsUs: Number(raw.sourcePtsUs ?? 0),
          sourceFrameIndex: Number(raw.sourceFrameIndex ?? -1),
          outputPtsUs: Number(raw.outputPtsUs ?? 0),
        };
        if (raw.psnrDb != null) {
          out.difference = {
            psnrDb: Number(raw.psnrDb),
            maxError: Number(raw.maxError ?? 0),
            meanError: Number(raw.meanError ?? 0),
          };
        }
        return out;
      }),
    addListener: <T extends VideoPreviewEventType>(
      type: T,
      listener: (e: VideoPreviewEventOf<T>) => void
    ) => {
      const off = addTypedListener(id, type, listener);
      if (type === 'audioUnavailable' && options?.onAudioUnavailable) {
        const extra = addTypedListener(id, 'audioUnavailable', (e) => {
          options.onAudioUnavailable?.(e);
        });
        return () => {
          off();
          extra();
        };
      }
      return off;
    },
    destroy: async () => {
      if (destroyed) {
        return;
      }
      destroyed = true;
      offEnded();
      await NativeSherpaOnnx.destroyVideoPreviewPlayer(id);
      await mixState.owned?.destroy().catch(() => undefined);
      await mixState.sources?.release();
      mixState.sources = null;
    },
  };

  if (options?.onAudioUnavailable) {
    addTypedListener(id, 'audioUnavailable', options.onAudioUnavailable);
  }
  if (options?.onVideoSizeChanged) {
    const onVideoSizeChanged = options.onVideoSizeChanged;
    addTypedListener(id, 'videoSizeChanged', (e) => {
      if (e.width > 0 && e.height > 0) {
        onVideoSizeChanged({ width: e.width, height: e.height });
      }
    });
    const initial = player.initialStatus.videoSize;
    if (initial) {
      onVideoSizeChanged(initial);
    }
  }
  if (options?.onError) {
    addTypedListener(id, 'error', (e) => {
      options.onError?.(new VideoPreviewError(e.code, e.message));
    });
  }
  const offEnded = addTypedListener(id, 'ended', () => {
    lastState = 'ended';
    const now = Date.now();
    const tooSoon = now - lastLoopReplayMs < 400;
    if (!loopEnabled || destroyed || tooSoon) {
      return;
    }
    lastLoopReplayMs = now;
    player.play().catch(() => undefined);
  });
  return player;
}

/**
 * Hands a composition to the native player. A mix plan goes to the mixer the
 * player owns (made on the first plan, updated in place afterwards: the sound
 * never flushes); a mixer you made is attached when it is a new one.
 */
async function applyComposition(
  playerId: string,
  composition: VideoPreviewComposition,
  mixState: CompositionMixState
): Promise<Record<string, unknown>> {
  const wire = encodeComposition(composition, mixState.defaults);
  // The composition's video files open as VideoBuffers for as long as it
  // plays. A bad look or layer is a bad argument of this call.
  let sources: PreparedComposition;
  try {
    sources = await prepareExportComposition(
      mixState.bufferId,
      wire.normalizedSegments,
      wire.layers,
      prepareColor(
        { colorOverride: composition.colorOverride, lut: composition.lut },
        wire.normalizedSegments,
        wire.layers
      )
    );
  } catch (e) {
    throw nativeErrorToPreview(e);
  }
  const mix = wire.resolved.mix;
  let toAttach: AudioMixer | null = null;
  // A mixer made for this composition is the player's only once the native
  // player took the composition; an owned mixer gets the new plan only then
  // (a refused composition keeps the sound it had).
  let created: AudioMixer | null = null;
  let raw: Record<string, unknown>;
  try {
    if (wire.resolved.kind === 'mix' && mix != null) {
      if ('updatePlan' in mix) {
        toAttach = mix;
      } else if (mixState.owned) {
        toAttach = mixState.owned;
      } else {
        created = await createAudioMixer(mix);
        toAttach = created;
      }
    }
    raw = (await NativeSherpaOnnx.videoPreviewSetComposition(playerId, {
      segments: wire.segments,
      overlays: wire.overlays,
      audio: wire.audio,
      framing: wire.framing,
      canvasColor: wire.canvasColor,
      composition: sources.wire,
    })) as Record<string, unknown>;
    if (raw.errorCode) {
      throw nativeErrorToPreview({
        code: String(raw.errorCode),
        message: String(raw.message ?? raw.errorCode),
      });
    }
    if (mix != null && !('updatePlan' in mix) && !created && mixState.owned) {
      await mixState.owned.updatePlan(mix);
    }
  } catch (e) {
    await sources.release();
    await created?.destroy().catch(() => undefined);
    throw e;
  }
  if (created) mixState.owned = created;
  // The player plays the new composition: the files of the one before go.
  const before = mixState.sources;
  mixState.sources = sources;
  await before?.release();
  if (toAttach && mixState.attached?.mixerId !== toAttach.mixerId) {
    await toAttach.attachToPreview({
      playerId,
    } as unknown as VideoPreviewPlayer);
    mixState.attached = toAttach;
  } else if (!toAttach && mixState.attached) {
    mixState.attached = null;
  }
  if (wire.resolved.kind !== 'mix' && mixState.owned) {
    const owned = mixState.owned;
    mixState.owned = null;
    await owned.destroy().catch(() => undefined);
  }
  return raw;
}

/**
 * Create a video preview player for a pipeline video buffer.
 * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — missing or malformed buffer id, or invalid options.
 * @throws {VideoPreviewError} `VIDEO_BUFFER_NOT_FOUND` — buffer is not in the registry (released or unknown).
 * @throws {VideoPreviewError} `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` — `audio.required` is true but the track is absent or not playable.
 * @throws {VideoPreviewError} `VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED` — audio renderer could not open an output.
 * @throws {VideoPreviewError} Other `VideoBufferErrorCode` codes (`VIDEO_CODEC_UNSUPPORTED`, `VIDEO_BUFFER_INVALID_STATE`, `VIDEO_DECODER_BUDGET_EXCEEDED`, ...) as they are.
 * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — native create failed with a code the preview does not know (the original is in `cause`).
 */
export async function createVideoPreviewPlayer(
  source: PipelineVideoBufferIdSource,
  options?: VideoPreviewPlayerOptions
): Promise<VideoPreviewPlayer> {
  let bufferId: string;
  try {
    bufferId = resolvePipelineVideoBufferId(source);
  } catch (e) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      e instanceof Error ? e.message : 'bufferId required',
      e
    );
  }
  validateCreateOptions(options);
  let framing: number[] | undefined;
  try {
    framing = buildFraming(
      { canvas: options?.canvas, fit: options?.fit, crop: options?.crop },
      undefined
    );
  } catch (e) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      e instanceof Error ? e.message : 'invalid canvas',
      e
    );
  }
  if (framing && options?.renderer === 'platform') {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      "canvas, fit and crop need the compositor: renderer must not be 'platform'"
    );
  }
  try {
    const raw = (await NativeSherpaOnnx.createVideoPreviewPlayer(bufferId, {
      audio: options?.audio ?? { source: 'track', required: false },
      startAtUs: options?.startAtUs,
      live: options?.live,
      volume: options?.volume ?? 1,
      muted: options?.muted ?? false,
      loop: options?.loop ?? false,
      pauseOnBackground: options?.pauseOnBackground ?? true,
      progressIntervalMs: options?.progressIntervalMs ?? 250,
      decodePolicy: options?.decodePolicy,
      renderer: options?.renderer ?? 'auto',
      dynamicRange: options?.dynamicRange ?? 'sdr',
      framing,
      canvasColor: canvasColorOf(options?.canvas),
      textsJson: videoTextsToJson(options?.texts),
    })) as Record<string, unknown>;
    if (raw.errorCode) {
      throw nativeErrorToPreview({
        code: String(raw.errorCode),
        message: String(raw.message ?? raw.errorCode),
      });
    }
    const mixState: CompositionMixState = {
      owned: null,
      attached: null,
      bufferId,
      sources: null,
      defaults: {
        canvas: options?.canvas,
        fit: options?.fit,
        crop: options?.crop,
      },
    };
    let initial = raw;
    if (options?.composition) {
      try {
        initial = await applyComposition(
          String(raw.playerId),
          options.composition,
          mixState
        );
      } catch (e) {
        await NativeSherpaOnnx.destroyVideoPreviewPlayer(
          String(raw.playerId)
        ).catch(() => undefined);
        await mixState.owned?.destroy().catch(() => undefined);
        await mixState.sources?.release();
        throw e;
      }
    }
    const player = wrapPlayer(parseSnapshot(initial), options, mixState);
    if (
      player.initialStatus.audio.status === 'unavailable' &&
      options?.onAudioUnavailable
    ) {
      const a = player.initialStatus.audio;
      options.onAudioUnavailable({
        type: 'audioUnavailable',
        reason: a.reason,
        code: a.code,
        message: a.code,
        codec: a.codec,
        atUs: player.initialStatus.positionUs,
        videoContinues: true,
      });
    }
    return player;
  } catch (e) {
    throw nativeErrorToPreview(e);
  }
}
