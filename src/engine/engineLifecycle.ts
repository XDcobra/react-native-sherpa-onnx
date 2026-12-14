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

  return {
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
      active = handle;
      const clear = () => {
        if (active === handle) active = null;
      };
      handle.completed.then(clear, clear);
      return handle;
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
}

/** @internal one style for instance ids: `${prefix}_${n}`, counting per prefix owner. */
export function createInstanceIdFactory(prefix: string): () => string {
  let counter = 0;
  return () => `${prefix}_${++counter}`;
}
