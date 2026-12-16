import SherpaOnnx from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';

/** The prepare and probe outcomes a QNN simulation can force. */
export const DEBUG_QNN_SIMULATION_RUNTIME = [
  'ok',
  'library_missing',
  'system_library_missing',
  'adsp_path_failed',
  'symbol_missing',
  'no_provider',
  'backend_create_failed',
  'device_create_failed',
] as const;

export type DebugQnnSimulationRuntime =
  (typeof DEBUG_QNN_SIMULATION_RUNTIME)[number];

/**
 * What a QNN test simulation replaces. An absent field keeps the device's real value. Test-only:
 * it replaces the native device facts every consumer reads (`getQnnDeviceInfo`, the provider
 * pre-check of a create call that compares a QNN pack's SoC with the device's) and the answers of
 * QNN runtime preparation and probing, as if the device were that Snapdragon, so those paths run
 * on any phone. A create with a QNN pack of the simulated SoC passes the pre-check and really
 * loads the QNN runtime libraries the app ships.
 */
export type DebugQnnSimulation = {
  /** `ro.soc.model` (`Build.SOC_MODEL`), e.g. `'SM8650'`. */
  soc?: string;
  /** `ro.soc.manufacturer` (`Build.SOC_MANUFACTURER`), e.g. `'QTI'`. */
  manufacturer?: string;
  /** Android API level (below 31 the SoC fields are hidden, as on a real device). */
  api?: number;
  /** Success or a failure at its corresponding runtime stage, without loading any library. */
  runtime?: DebugQnnSimulationRuntime;
};

/** Spec string for the native side (`soc=SM8650;manufacturer=QTI;api=34;runtime=ok`). @internal */
export function buildDebugQnnSimulationSpec(
  simulation: DebugQnnSimulation
): string {
  const parts: string[] = [];
  const bad = (what: string) =>
    sdkError('DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT', what);
  if (simulation.soc !== undefined) {
    if (!/^[A-Za-z0-9_-]{1,32}$/.test(simulation.soc)) throw bad('invalid soc');
    parts.push(`soc=${simulation.soc}`);
  }
  if (simulation.manufacturer !== undefined) {
    if (!/^[A-Za-z0-9_ .-]{1,32}$/.test(simulation.manufacturer)) {
      throw bad('invalid manufacturer');
    }
    parts.push(`manufacturer=${simulation.manufacturer}`);
  }
  if (simulation.api !== undefined) {
    if (!Number.isInteger(simulation.api) || simulation.api < 1) {
      throw bad('invalid api');
    }
    parts.push(`api=${simulation.api}`);
  }
  if (simulation.runtime !== undefined) {
    if (!DEBUG_QNN_SIMULATION_RUNTIME.includes(simulation.runtime)) {
      throw bad(
        `unknown runtime ${JSON.stringify(
          simulation.runtime
        )}; expected one of ${DEBUG_QNN_SIMULATION_RUNTIME.join(', ')}`
      );
    }
    parts.push(`runtime=${simulation.runtime}`);
  }
  return parts.join(';');
}

/**
 * Switch the debug-only QNN simulation on (`DebugQnnSimulation`) or off (`null`). Resolves
 * whether it is available: only in a debuggable Android app; elsewhere (release builds, iOS) it
 * is a no-op that resolves `false`.
 *
 * @throws {Error} `DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT` - a bad field.
 */
export function setDebugQnnSimulation(
  simulation: DebugQnnSimulation | null
): Promise<boolean> {
  try {
    const spec =
      simulation === null ? null : buildDebugQnnSimulationSpec(simulation);
    return SherpaOnnx.setDebugQnnSimulation(spec);
  } catch (e) {
    return Promise.reject(e);
  }
}

/** The simulation spec in effect (`''` when off). */
export function getDebugQnnSimulation(): Promise<string> {
  return SherpaOnnx.getDebugQnnSimulation();
}
