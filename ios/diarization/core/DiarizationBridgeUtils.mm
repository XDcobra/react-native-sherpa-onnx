#import "DiarizationBridgeUtils.h"

namespace sherpaonnx {
namespace diarization {
namespace bridge {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
}

}  // namespace bridge
}  // namespace diarization
}  // namespace sherpaonnx
