#import "SpeakerEmbeddingBridgeUtils.h"

namespace sherpaonnx {
namespace speaker_embedding {
namespace bridge {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
}

}  // namespace bridge
}  // namespace speaker_embedding
}  // namespace sherpaonnx
