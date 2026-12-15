#import <Foundation/Foundation.h>
#import "PunctuationBridgeUtils.h"

namespace sherpaonnx {
namespace punctuation {
namespace bridge {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
}

}  // namespace bridge
}  // namespace punctuation
}  // namespace sherpaonnx
