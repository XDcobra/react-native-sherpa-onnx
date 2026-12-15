#import "LanguageIdBridgeUtils.h"

namespace sherpaonnx {
namespace language_id {
namespace bridge {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
}

}  // namespace bridge
}  // namespace language_id
}  // namespace sherpaonnx
