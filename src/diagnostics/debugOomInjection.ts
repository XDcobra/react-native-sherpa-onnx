import SherpaOnnx from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';

/** Native modules whose guarded calls can be told to fail with an out-of-memory error. */
export const DEBUG_OOM_INJECTION_MODULES = [
  'stt',
  'tts',
  'enhancement',
  'separation',
  'audio_tagging',
  'language_id',
  'punctuation',
  'speaker_embedding',
  'alignment',
  'diarization',
  'vad',
  'kws',
  'ocr',
  'all',
] as const;

export type DebugOomInjectionModule =
  (typeof DEBUG_OOM_INJECTION_MODULES)[number];

/** Which native call of the module fails: `init` (model load), `run` (processing) or both. */
export type DebugOomInjectionPhase = 'run' | 'init' | 'both';

export type DebugOomInjectionTarget = {
  module: DebugOomInjectionModule;
  /** Default `'run'`. */
  phase?: DebugOomInjectionPhase;
};

const PHASES: readonly string[] = ['run', 'init', 'both'];

/**
 * Turn targets into the native spec string (`stt:init,vad:run`). Validates every
 * entry. @internal
 *
 * @throws {Error} `DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT` — unknown module or phase.
 */
export function buildDebugOomInjectionSpec(
  targets: DebugOomInjectionTarget | readonly DebugOomInjectionTarget[]
): string {
  const list = Array.isArray(targets)
    ? (targets as readonly DebugOomInjectionTarget[])
    : [targets as DebugOomInjectionTarget];
  const entries: string[] = [];
  for (const target of list) {
    const module = (target as { module?: unknown } | null)?.module;
    if (
      typeof module !== 'string' ||
      !(DEBUG_OOM_INJECTION_MODULES as readonly string[]).includes(module)
    ) {
      throw sdkError(
        'DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT',
        `unknown module ${JSON.stringify(
          module
        )}; expected one of ${DEBUG_OOM_INJECTION_MODULES.join(', ')}`
      );
    }
    const phase = target.phase ?? 'run';
    if (!PHASES.includes(phase)) {
      throw sdkError(
        'DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT',
        `unknown phase ${JSON.stringify(phase)}; expected run, init or both`
      );
    }
    if (phase === 'both') {
      entries.push(`${module}:run`, `${module}:init`);
    } else {
      entries.push(`${module}:${phase}`);
    }
  }
  return entries.join(',');
}

/**
 * Switch the debug-only OOM fault injection on or off at runtime. A guarded native
 * call of a listed module then throws `std::bad_alloc`, so the module's normal
 * out-of-memory handling and error code run without a real allocation failure.
 *
 * Debug builds only: in a release build this is a no-op that resolves `false`.
 * While an override is set it replaces the system property
 * (`debug.sherpaonnx.inject_oom`) / environment variable (`SHERPA_ONNX_INJECT_OOM`);
 * `null` clears it and the property / variable apply again. An empty array switches
 * injection off even when the property / variable is set.
 *
 * @example
 * await setDebugOomInjection({ module: 'stt', phase: 'init' });
 * await setDebugOomInjection(null);
 *
 * @returns `true` when injection is compiled into this build, `false` in release builds.
 * @throws {Error} `DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT` — unknown module or phase.
 * @throws {Error} `DIAGNOSTICS_OOM_INJECTION_FAILED` — native call failed.
 */
export async function setDebugOomInjection(
  targets: DebugOomInjectionTarget | readonly DebugOomInjectionTarget[] | null
): Promise<boolean> {
  const spec = targets === null ? null : buildDebugOomInjectionSpec(targets);
  return SherpaOnnx.setDebugOomInjection(spec);
}

/**
 * The injection spec in effect (override, else system property / environment
 * variable), for display. `null` when off or in a release build.
 *
 * @example
 * const spec = await getDebugOomInjection(); // 'stt:init' or null
 *
 * @throws {Error} `DIAGNOSTICS_OOM_INJECTION_FAILED` — native call failed.
 */
export async function getDebugOomInjection(): Promise<string | null> {
  const spec = await SherpaOnnx.getDebugOomInjection();
  return spec ? spec : null;
}
