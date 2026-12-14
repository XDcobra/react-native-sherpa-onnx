import { readFile } from '@dr.pogodin/react-native-fs';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../audiobuffer/streamingPipelineControl';
import type { StreamingPipelineHandle } from '../audiobuffer/streamingPipelineTypes';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import {
  readLiveTextSegment,
  resolvePipelineTextBufferId,
  subscribeLiveTextBufferEvents,
} from '../textbuffer';
import type {
  LiveTextBufferSegmentEvent,
  LiveTextSegment,
} from '../textbuffer/types';
import { resolveKwsCustomConfigPaths, KwsErrorCode } from './customConfig';
import { detectKwsModel } from './detectKwsModel';
import { buildKwsInitBridgeOptions } from './kwsNativeBridge';
import type { KwsDetectedPaths } from './kwsNativeBridge';
import type {
  KeywordDetection,
  KwsEngine,
  KwsInitializeOptions,
  KwsPipelineOptions,
} from './types';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

/**
 * Read optional init keywordsPath for createStream override.
 * Do not pass this path into KeywordSpotterConfig.keywordsFile — upstream
 * InitKeywords aborts the process on encode failure. createStream rejects
 * instead (see docs/KNOWN_ISSUES.md).
 */
async function loadKeywordsPathOverride(
  keywordsPath: string | undefined,
  packKeywordsPath: string | undefined
): Promise<string | undefined> {
  const path = keywordsPath?.trim();
  if (!path) {
    return undefined;
  }
  const pack = packKeywordsPath?.trim();
  if (pack && path === pack) {
    return undefined;
  }
  try {
    const body = (await readFile(path, 'utf8')).trim();
    if (!body) {
      throw sdkError(
        KwsErrorCode.INVALID_ARGUMENT,
        `keywordsPath is empty: ${path}`
      );
    }
    if (typeof __DEV__ !== 'undefined' && __DEV__) {
      console.log('[SherpaOnnx:kws] keywordsPath deferred to createStream', {
        keywordsPath: path,
        chars: body.length,
      });
    }
    return body;
  } catch (e) {
    const msg = e instanceof Error ? e.message : String(e);
    throw sdkInitError(
      'KWS_INIT_FAILED',
      `Failed to read keywordsPath (${path}): ${msg}`,
      { attempts: [] }
    );
  }
}

let keywordSpottingInstanceCounter = 0;

function logKwsPipelineStart(args: {
  pipelineId: string;
  chunkSize: number | undefined;
  audioInLiveBufferId: string;
  textOutLiveBufferId: string;
}): void {
  if (typeof __DEV__ === 'undefined' || !__DEV__) {
    return;
  }
  console.log('[SherpaOnnx:kws] spot started', {
    pipelineId: args.pipelineId,
    chunkSize:
      args.chunkSize === undefined ? '(native default)' : args.chunkSize,
    audioInLiveBufferId: args.audioInLiveBufferId,
    textOutLiveBufferId: args.textOutLiveBufferId,
  });
}

function mapSegmentToKeywordDetection(
  event: LiveTextBufferSegmentEvent,
  segment: LiveTextSegment
): (KeywordDetection & { segmentIndex: number }) | null {
  const meta = (segment.meta ?? {}) as Record<string, unknown>;
  // KWS workers stamp public meta.source = 'kws_stream' (and keyword) for filtering.
  if (meta.source !== 'kws_stream') {
    return null;
  }
  const keyword = (segment.text ?? '').trim();
  if (!keyword) {
    return null;
  }
  const startUsRaw = meta.startUs;
  const startUs =
    typeof startUsRaw === 'number' && Number.isFinite(startUsRaw)
      ? startUsRaw
      : undefined;
  return {
    keyword,
    tokens: Array.isArray(segment.tokens) ? segment.tokens : [],
    timestampsUs: Array.isArray(segment.timestampsUs)
      ? segment.timestampsUs
      : [],
    ...(startUs !== undefined ? { startUs } : {}),
    segmentIndex: event.segmentIndex,
  };
}

async function resolveInitPaths(
  options: KwsInitializeOptions
): Promise<KwsDetectedPaths> {
  if (options.initMode === 'custom') {
    return resolveKwsCustomConfigPaths(options.modelType, options.customConfig);
  }

  if (!options.modelSource) {
    throw sdkError(
      KwsErrorCode.INVALID_ARGUMENT,
      'Keyword spotting initialization requires a modelSource option (or initMode: "custom")'
    );
  }

  const modelDir = await resolveFileSourceForModelInit(options.modelSource);
  const detected = await detectKwsModel(
    { kind: 'fs', path: modelDir },
    { quantization: options.quantization }
  );
  if (!detected.success) {
    throw sdkInitError(
      'KWS_INIT_FAILED',
      `Keyword spotting model detection failed for ${modelDir}: ${
        detected.error ?? 'Unknown error'
      }`,
      { attempts: [] }
    );
  }
  if (!detected.isStreaming) {
    throw sdkInitError(
      'KWS_INIT_FAILED',
      `Keyword spotting requires a streaming (online) KWS pack for ${modelDir}`,
      { attempts: [] }
    );
  }
  if (!detected.paths) {
    throw sdkInitError(
      'KWS_INIT_FAILED',
      `Keyword spotting model detection returned no paths for ${modelDir}`,
      { attempts: [] }
    );
  }
  return detected.paths;
}

/**
 * Create a keyword-spotting engine. Call `destroy()` when finished.
 * @throws {Error} `KWS_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} Native init failed (`Keyword spotting initialization failed` / `KWS_INIT_FAILED`).
 */
export async function createKws(
  options: KwsInitializeOptions
): Promise<KwsEngine> {
  if (options == null || typeof options !== 'object') {
    throw sdkError(
      KwsErrorCode.INVALID_ARGUMENT,
      'Keyword spotting initialization requires an options object'
    );
  }

  const detectedPaths = await resolveInitPaths(options);
  const bridgeOptions = buildKwsInitBridgeOptions(detectedPaths, options);
  const keywordsPathOverride = await loadKeywordsPathOverride(
    options.keywordsPath,
    detectedPaths.keywords
  );
  const instanceId = `keyword_spotting_${++keywordSpottingInstanceCounter}`;
  const result = await SherpaOnnx.initializeKws(instanceId, bridgeOptions);
  if (!result.success) {
    const error = result.error?.trim();
    throw sdkInitError(
      'KWS_INIT_FAILED',
      error
        ? `Keyword spotting initialization failed: ${error}`
        : `Keyword spotting initialization failed for ${instanceId}`,
      result
    );
  }

  let destroyed = false;
  let activePipelineId: string | null = null;

  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'KWS_DESTROYED',
        `Keyword spotting engine ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

  const engine: KwsEngine = {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(result),
    providerAttempts: providerAttemptsOf(result),

    async spot(
      audioIn,
      textOut,
      pipelineOptions?: KwsPipelineOptions
    ): Promise<StreamingPipelineHandle & { instanceId: string }> {
      guard();

      if (activePipelineId) {
        const status = await SherpaOnnx.getStreamingPipelineStatus(
          activePipelineId
        );
        if (status.isRunning) {
          throw sdkError(
            KwsErrorCode.PIPELINE_ALREADY_RUNNING,
            `Keyword spotting pipeline already running for engine ${instanceId}`
          );
        }
      }

      const audioInLiveBufferId = resolvePipelineAudioBufferId(audioIn);
      const textOutLiveBufferId = resolvePipelineTextBufferId(textOut);

      const sessionKeywords =
        pipelineOptions?.keywords?.trim() || keywordsPathOverride;
      const started = await SherpaOnnx.startKwsPipeline(
        instanceId,
        audioInLiveBufferId,
        textOutLiveBufferId,
        pipelineOptions?.chunkSize,
        sessionKeywords
      );
      logKwsPipelineStart({
        pipelineId: started.pipelineId,
        chunkSize: pipelineOptions?.chunkSize,
        audioInLiveBufferId,
        textOutLiveBufferId,
      });
      activePipelineId = started.pipelineId;

      let unsubscribeKeyword: (() => void) | null = null;
      if (pipelineOptions?.onKeyword) {
        const onKeyword = pipelineOptions.onKeyword;
        unsubscribeKeyword = subscribeLiveTextBufferEvents(
          textOutLiveBufferId,
          {
            onSegment: (event) => {
              readLiveTextSegment(event, {
                includeTokens: true,
                includeTimestamps: true,
                includeMeta: true,
              })
                .then((segment) => {
                  if (!segment) return;
                  const mapped = mapSegmentToKeywordDetection(event, segment);
                  if (mapped) {
                    onKeyword(mapped);
                  }
                })
                .catch(() => undefined);
            },
          }
        );
      }

      const completed = createStreamingPipelineCompletionPromise(
        started.pipelineId
      ).finally(() => {
        unsubscribeKeyword?.();
        unsubscribeKeyword = null;
        if (activePipelineId === started.pipelineId) {
          activePipelineId = null;
        }
      });

      const handle: StreamingPipelineHandle & { instanceId: string } = {
        instanceId,
        get pipelineId() {
          return started.pipelineId;
        },
        completed,
        async stop(): Promise<void> {
          await runStreamingPipelineStop(started.pipelineId, () =>
            SherpaOnnx.stopStreamingPipeline(started.pipelineId)
          );
          unsubscribeKeyword?.();
          unsubscribeKeyword = null;
          if (activePipelineId === started.pipelineId) {
            activePipelineId = null;
          }
        },
        async flush(): Promise<void> {
          if (typeof __DEV__ !== 'undefined' && __DEV__) {
            console.log('[SherpaOnnx:kws] flush', {
              pipelineId: started.pipelineId,
            });
          }
          await runStreamingPipelineFlush(started.pipelineId, () =>
            SherpaOnnx.flushStreamingPipeline(started.pipelineId)
          );
        },
        async reset(): Promise<void> {
          await runStreamingPipelineControl(started.pipelineId, () =>
            SherpaOnnx.resetStreamingPipeline(started.pipelineId)
          );
        },
        async getStatus() {
          return SherpaOnnx.getStreamingPipelineStatus(started.pipelineId);
        },
      };

      return handle;
    },

    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;

      if (typeof __DEV__ !== 'undefined' && __DEV__) {
        console.log('[SherpaOnnx:kws] destroy begin', {
          instanceId,
          activePipelineId,
        });
      }

      if (activePipelineId) {
        try {
          await SherpaOnnx.stopStreamingPipeline(activePipelineId);
        } catch {
          // Ignore teardown race if already removed.
        }
        activePipelineId = null;
      }

      await SherpaOnnx.destroyKws(instanceId);

      if (typeof __DEV__ !== 'undefined' && __DEV__) {
        console.log('[SherpaOnnx:kws] destroy done', { instanceId });
      }
    },
  };

  return engine;
}
