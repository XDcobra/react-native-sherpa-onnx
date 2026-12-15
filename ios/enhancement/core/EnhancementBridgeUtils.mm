#import <Foundation/Foundation.h>

#include "EnhancementBridgeUtils.h"

namespace sherpaonnx {
namespace enhancement {
namespace bridge {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
}

}  // namespace bridge
}  // namespace enhancement
}  // namespace sherpaonnx