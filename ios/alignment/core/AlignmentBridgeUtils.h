#pragma once

#ifdef __OBJC__
@class NSString;
@class NSDictionary;
@class NSArray;
@class NSNumber;
#elif defined(__cplusplus)
class NSString;
class NSDictionary;
class NSNumber;
#else
typedef struct NSString NSString;
typedef struct NSDictionary NSDictionary;
#endif

#ifdef __cplusplus

#include <cstdint>
#include <string>
#include <vector>

namespace sherpaonnx {
namespace alignment {
namespace bridge {

std::vector<int32_t> ParseSegmentSampleCounts(NSDictionary *options);
int32_t ParseEstimatedSampleRate(NSDictionary *options, int32_t fallbackSampleRate);
std::string ParseSegmentationBufferId(NSDictionary *options);
std::string NormalizeMode(NSString *mode);
std::string NormalizeGranularity(NSString *granularity);

}  // namespace bridge
}  // namespace alignment
}  // namespace sherpaonnx

#endif
