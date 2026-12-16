#import <Foundation/Foundation.h>
#import "PunctuationBridgeUtils.h"
#include "SoObjC.h"

namespace sherpaonnx {
namespace punctuation {
namespace bridge {

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return Utf8FromNSString(modelType);
}

}  // namespace bridge
}  // namespace punctuation
}  // namespace sherpaonnx
