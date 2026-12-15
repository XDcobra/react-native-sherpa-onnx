import { SEPARATION_INIT_SHAPE } from '../nativeBridge/initShapes';
import { buildAutoCustomInitBridgeOptions } from '../nativeBridge/initBridge';
import type { SeparationInitializeOptions } from './types';
import type { SeparationInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveSeparationCustomConfigPaths } from './customConfig';

export type { SeparationInitBridgeOptions };

export async function buildSeparationInitBridgeOptions(
  options: SeparationInitializeOptions
): Promise<SeparationInitBridgeOptions> {
  return buildAutoCustomInitBridgeOptions<
    SeparationInitializeOptions,
    SeparationInitBridgeOptions
  >(options, {
    resolveCustomPaths: resolveSeparationCustomConfigPaths,
    shape: SEPARATION_INIT_SHAPE,
    errorCode: 'SEPARATION_INVALID_ARGUMENT',
    label: 'separation init',
  });
}
