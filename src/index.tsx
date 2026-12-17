// The package root exports `testSherpaInit` and shared pipeline error-code types.
// Import feature APIs from subpaths (e.g. `react-native-sherpa-onnx/fileio`,
// `react-native-sherpa-onnx/utils`, `react-native-sherpa-onnx/provider`).

import SherpaOnnx from './NativeSherpaOnnx';

export function testSherpaInit(): Promise<string> {
  return SherpaOnnx.testSherpaInit();
}

export type { PipelineErrorCode } from './errors/commonErrorCodes';
export type { OrchestrationErrorCode } from './pipeline/cancellation';
