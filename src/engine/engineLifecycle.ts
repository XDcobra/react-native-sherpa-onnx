import { nativeErrorCode } from '../nativeBridge/nativeErrors';
import SherpaOnnx from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';

/** The live pipeline an engine runs: the shared pipeline handle. */
export type TrackedPipeline = {
  readonly pipelineId: string;
  readonly completed: Promise<unknown>;
  stop(): Promise<void>;
};

export type EngineLifecycle = {
  readonly instanceId: string;
  /** True from the first `destroyOnce()` call on. */
  readonly destroyed: boolean;
  /** Throws `destroyedCode` once the engine is destroyed. */
  guard(): void;
  /** The pipeline the engine started last and that has not settled, `null` when none. */
  readonly activePipeline: TrackedPipeline | null;
  readonly activePipelineId: string | null;
  /**
   * Keeps `handle` as the engine's active pipeline until it settles (or a newer one replaces
   * it), so `destroyOnce()` can stop it. Returns `handle`.
   */
  trackPipeline<T extends TrackedPipeline>(handle: T): T;
  /**
   * Starts a live pipeline with the busy check: rejects with `code`
   * (`<MODULE>_PIPELINE_ALREADY_RUNNING`) while this engine's last pipeline still runs or
   * another start is in flight, without a native call for the second start. The slot is taken
   * synchronously, before the status of the last pipeline is awaited; `start` runs when the
   * engine is free, its handle is tracked, and the slot is given back when `start` settles.
   * A status call that rejects with a `*_PIPELINE_NOT_FOUND` code counts as not running.
   */
  startPipeline<T extends TrackedPipeline>(
    options: {
      /** The module's `<MODULE>_PIPELINE_ALREADY_RUNNING` catalog code. */
      code: string;
      /** What the message calls the pipeline, for example `STT`. */
      label: string;
      /** Status of the pipeline. Default: the shared `getStreamingPipelineStatus`. */
      getStatus?: (pipelineId: string) => Promise<{ isRunning: boolean }>;
    },
    start: () => Promise<T>
  ): Promise<T>;
  /**
   * Destroys the engine once. New calls throw from now on; the active pipeline is stopped first
   * (a stop that fails because the pipeline is already gone is ignored), then `destroyNative`
   * runs. Concurrent callers share one run. When `destroyNative` rejects the next call runs it
   * again, so a failed free can be retried.
   */
  destroyOnce(destroyNative: () => Promise<void>): Promise<void>;
};

/**
 * @internal the lifecycle every engine shares: the destroyed guard, the single in-flight
 * destroy and the stop of the live pipeline the engine owns.
 */
export function createEngineLifecycle(options: {
  /** The module's `<MODULE>_DESTROYED` catalog code. */
  destroyedCode: string;
  instanceId: string;
  /** What the message calls the engine, for example `Streaming STT engine`. */
  label?: string;
}): EngineLifecycle {
  const { destroyedCode, instanceId } = options;
  const label = options.label ?? 'Engine';
  let destroyed = false;
  let destroyPromise: Promise<void> | undefined;
  let active: TrackedPipeline | null = null;
  let starting = false;

  const alreadyRunning = (code: string, what: string) =>
    sdkError(code, `${what} pipeline already running for engine ${instanceId}`);

  const lifecycle: EngineLifecycle = {
    instanceId,
    get destroyed() {
      return destroyed;
    },
    guard() {
      if (destroyed) {
        throw sdkError(
          destroyedCode,
          `${label} ${instanceId} has been destroyed; cannot call methods on it.`
        );
      }
    },
    get activePipeline() {
      return active;
    },
    get activePipelineId() {
      return active?.pipelineId ?? null;
    },
    trackPipeline(handle) {
      if (destroyed) {
        // The engine was destroyed while this pipeline started: nothing would stop it later.
        handle.stop().catch(() => undefined);
        return handle;
      }
      active = handle;
      const clear = () => {
        if (active === handle) active = null;
      };
      handle.completed.then(clear, clear);
      return handle;
    },
    async startPipeline(startOptions, start) {
      if (starting) throw alreadyRunning(startOptions.code, startOptions.label);
      starting = true;
      try {
        const last = active;
        if (last) {
          let running = true;
          try {
            const getStatus =
              startOptions.getStatus ??
              ((id: string) => SherpaOnnx.getStreamingPipelineStatus(id));
            running = (await getStatus(last.pipelineId)).isRunning;
          } catch (error) {
            const code = nativeErrorCode(error);
            if (code === undefined || !code.endsWith('PIPELINE_NOT_FOUND')) {
              throw error;
            }
            running = false;
          }
          if (running)
            throw alreadyRunning(startOptions.code, startOptions.label);
          if (active === last) active = null;
        }
        return lifecycle.trackPipeline(await start());
      } finally {
        starting = false;
      }
    },
    destroyOnce(destroyNative) {
      if (destroyPromise === undefined) {
        destroyed = true;
        destroyPromise = (async () => {
          const pipeline = active;
          active = null;
          if (pipeline) {
            try {
              await pipeline.stop();
            } catch {
              // Teardown race: the pipeline is already gone.
            }
          }
          try {
            await destroyNative();
          } catch (error) {
            // A failed free can be retried: the next destroy asks the native side again.
            destroyPromise = undefined;
            throw error;
          }
        })();
      }
      return destroyPromise;
    },
  };
  return lifecycle;
}

// Instance ids are unique per JS context: a counter starts again at 1 after a reload, and the
// token keeps a native engine that outlived the old context from ever sharing an id with a new one.
const contextToken = `${Date.now().toString(36)}${Math.random()
  .toString(36)
  .slice(2, 8)}`;

/** @internal one style for instance ids: `${prefix}_${contextToken}_${n}`, counting per prefix owner. */
export function createInstanceIdFactory(prefix: string): () => string {
  let counter = 0;
  return () => `${prefix}_${contextToken}_${++counter}`;
}
