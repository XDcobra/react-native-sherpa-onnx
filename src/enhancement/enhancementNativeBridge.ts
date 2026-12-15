import { ENHANCEMENT_INIT_SHAPE } from '../nativeBridge/initShapes';
import { buildAutoCustomInitBridgeOptions } from '../nativeBridge/initBridge';
import type { EnhancementInitializeOptions } from './types';
import type { EnhancementInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveEnhancementCustomConfigPaths } from './customConfig';

export type { EnhancementInitBridgeOptions };

export async function buildEnhancementInitBridgeOptions(
  options: EnhancementInitializeOptions
): Promise<EnhancementInitBridgeOptions> {
  return buildAutoCustomInitBridgeOptions<
    EnhancementInitializeOptions,
    EnhancementInitBridgeOptions
  >(options, {
    resolveCustomPaths: resolveEnhancementCustomConfigPaths,
    shape: ENHANCEMENT_INIT_SHAPE,
    errorCode: 'ENHANCEMENT_INVALID_ARGUMENT',
    label: 'enhancement init',
  });
}
