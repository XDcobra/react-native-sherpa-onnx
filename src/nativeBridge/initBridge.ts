import type { FileSource } from '../fileio/types';
import { resolveFileSource } from '../detect/resolveModelInput';
import { type ProviderRequest } from '../provider';
import { encodeProviderRequest } from '../providerBridge';
import { assertInitBridgeShape, type InitShape } from './initShapes';

/** The scalar options every engine init carries. */
export type SharedInitOptions = {
  numThreads?: number;
  provider?: ProviderRequest;
  debug?: boolean;
};

/** What the auto / custom init envelope reads from the public options of a feature. */
export type AutoCustomInitOptions = SharedInitOptions & {
  initMode?: 'auto' | 'custom';
  modelSource?: FileSource;
  modelType?: string;
  customConfig?: unknown;
  quantization?: string;
};

/** The `initMode: 'custom'` variant of a module's options (a concrete `modelType` and a `customConfig`). */
type CustomInitOf<TOptions extends AutoCustomInitOptions> = Extract<
  TOptions,
  { initMode: 'custom' }
>;

/** What the init envelope puts on the bridge options of every feature. */
type InitEnvelope = {
  initMode?: string;
  modelDir?: string;
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** @internal `numThreads`, `provider` (encoded) and `debug` of the options that were given. */
export function sharedInitBridgeFields(options: SharedInitOptions): {
  numThreads?: number;
  provider?: string;
  debug?: boolean;
} {
  return {
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
  };
}

/**
 * @internal the init bridge options of an engine with the auto / custom init modes: `custom`
 * resolves the `customConfig` paths, `auto` resolves the model directory of `modelSource` (the
 * native init detects the model in it); both carry the shared scalars and the feature's own
 * scalar fields (`featureFields`), and the result is checked against the feature's shape table
 * (`INVALID_ARGUMENT` code of the module).
 */
export async function buildAutoCustomInitBridgeOptions<
  TOptions extends AutoCustomInitOptions,
  TBridge extends InitEnvelope
>(
  options: TOptions,
  config: {
    /** The module's resolver, typed against the module's own `modelType` / `customConfig`. */
    resolveCustomPaths: (
      modelType: CustomInitOf<TOptions>['modelType'],
      customConfig: CustomInitOf<TOptions>['customConfig']
    ) => Promise<Object>;
    /** Feature-only scalar fields (`topK`, ...) that were given. */
    featureFields?: Partial<TBridge>;
    shape: InitShape;
    errorCode: string;
    label: string;
  }
): Promise<TBridge> {
  const scalarFields = {
    ...sharedInitBridgeFields(options),
    ...config.featureFields,
  };
  let bridge: InitEnvelope;
  if (options.initMode === 'custom') {
    const modelPaths = await config.resolveCustomPaths(
      options.modelType as CustomInitOf<TOptions>['modelType'],
      options.customConfig as CustomInitOf<TOptions>['customConfig']
    );
    bridge = {
      initMode: 'custom',
      modelType: options.modelType as string,
      modelPaths,
      ...scalarFields,
    };
  } else {
    const modelDir = await resolveFileSource(
      options.modelSource as FileSource,
      'dir'
    );
    bridge = {
      initMode: 'auto',
      modelDir,
      modelType: options.modelType ?? 'auto',
      ...(options.quantization !== undefined
        ? { quantization: options.quantization }
        : {}),
      ...scalarFields,
    };
  }
  return assertInitBridgeShape(
    bridge as TBridge,
    config.shape,
    config.errorCode,
    config.label
  );
}
