import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { createLivePipelineHandle } from '../livePipeline/pipelineHandle';
import { readFile } from '@dr.pogodin/react-native-fs';
import { removeFileTree } from '../download/removeFileTree';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer/ids';
import type { StreamingPipelineHandle } from '../audiobuffer/streamingPipelineTypes';
import { resolveFileSource } from '../detect/resolveModelInput';
import { resolveOptionalFileSourcePath } from '../nativeBridge/fileSourceBridgeHelpers';
import {
  readLiveTextSegment,
  subscribeLiveTextBufferEvents,
} from '../textbuffer';
import { resolvePipelineTextBufferId } from '../textbuffer/ids';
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
import { modelDirectionMismatch } from '../detect/modelDirectionMismatch';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../providerBridge';

/**
 * Read the optional init `keywordsPath` (already resolved to a file path) for the createStream
 * override. A `contentUri` / `securityScoped` source was copied to a temp file for the read: that
 * copy is deleted afterwards, also when the read fails.
 * Do not pass this path into KeywordSpotterConfig.keywordsFile — upstream
 * InitKeywords aborts the process on encode failure. createStream rejects
 * instead (see docs/KNOWN_ISSUES.md).
 */
async function readKeywordsFile(
  path: string,
  isTempCopy: boolean
): Promise<string> {
  let body: string;
  try {
    body = (await readFile(path, 'utf8')).trim();
  } catch (e) {
    const msg = e instanceof Error ? e.message : String(e);
    throw sdkInitError(
      'KWS_INIT_FAILED',
      `Failed to read keywordsPath (${path}): ${msg}`,
      { attempts: [] }
    );
  } finally {
    if (isTempCopy) {
      await removeFileTree(path).catch(() => undefined);
    }
  }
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
}

const nextKeywordSpottingInstanceId =
  createInstanceIdFactory('keyword_spotting');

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

  const modelDir = await resolveFileSource(options.modelSource, 'dir');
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
    throw modelDirectionMismatch(
      KwsErrorCode.INVALID_ARGUMENT,
      'createKws',
      'streaming'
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
 * @throws {Error} `KWS_INVALID_ARGUMENT` — the detected model is incompatible with streaming, custom model paths are invalid, or `keywordsPath` is invalid or empty.
 * @throws {Error} `FILEIO_NOT_FOUND` / `FILEIO_*` — `keywordsPath` does not resolve to an existing file
 *   (checked before the model is detected).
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

  // keywordsPath is checked and read before the native model detect: invalid options reject
  // before any model file is read.
  const keywordsFile = await resolveOptionalFileSourcePath(
    options.keywordsPath,
    { errorCode: KwsErrorCode.INVALID_ARGUMENT, key: 'keywordsPath' }
  );
  const keywordsSourceKind = options.keywordsPath?.kind;
  const keywordsBody = keywordsFile?.trim()
    ? await readKeywordsFile(
        keywordsFile.trim(),
        keywordsSourceKind === 'contentUri' ||
          keywordsSourceKind === 'securityScoped'
      )
    : undefined;

  const detectedPaths = await resolveInitPaths(options);
  const bridgeOptions = buildKwsInitBridgeOptions(detectedPaths, options);
  // The pack's own keywords file is already applied by init.
  const keywordsPathOverride =
    keywordsFile?.trim() === detectedPaths.keywords?.trim()
      ? undefined
      : keywordsBody;
  const instanceId = nextKeywordSpottingInstanceId();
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

  const lifecycle = createEngineLifecycle({
    destroyedCode: KwsErrorCode.DESTROYED,
    instanceId,
    label: 'Keyword spotting engine',
  });
  const guard = lifecycle.guard;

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

      return lifecycle.startPipeline(
        {
          code: KwsErrorCode.PIPELINE_ALREADY_RUNNING,
          label: 'Keyword spotting',
        },
        async () => {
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
                      const mapped = mapSegmentToKeywordDetection(
                        event,
                        segment
                      );
                      if (mapped) {
                        onKeyword(mapped);
                      }
                    })
                    .catch(() => undefined);
                },
              }
            );
          }

          return createLivePipelineHandle({
            instanceId,
            pipelineId: started.pipelineId,
            removeListeners: unsubscribeKeyword ? [unsubscribeKeyword] : [],
          });
        }
      );
    },

    async destroy(): Promise<void> {
      if (typeof __DEV__ !== 'undefined' && __DEV__) {
        console.log('[SherpaOnnx:kws] destroy begin', {
          instanceId,
          activePipelineId: lifecycle.activePipelineId,
        });
      }
      await lifecycle.destroyOnce(() => SherpaOnnx.destroyKws(instanceId));
      if (typeof __DEV__ !== 'undefined' && __DEV__) {
        console.log('[SherpaOnnx:kws] destroy done', { instanceId });
      }
    },
  };

  return engine;
}
