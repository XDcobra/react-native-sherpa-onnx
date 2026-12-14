// Package root: `testSherpaInit`, the shared pipeline error code table and the live-overload
// error class. Import feature APIs from subpaths (e.g. `react-native-sherpa-onnx/fileio`,
// `react-native-sherpa-onnx/utils`, `react-native-sherpa-onnx/provider`).

import SherpaOnnx from './NativeSherpaOnnx';
export { LiveOfflinePipelineError } from './livePipeline';

export { PipelineErrorCode } from './errors/commonErrorCodes';

export function testSherpaInit(): Promise<string> {
  return SherpaOnnx.testSherpaInit();
}
