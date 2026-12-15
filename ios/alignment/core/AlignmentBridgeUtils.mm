#import <Foundation/Foundation.h>

#include "AlignmentBridgeUtils.h"
#include "alignment/alignment-options.h"
#include "SoError.h"
#include "SoObjC.h"

#include <cmath>
#include <limits>

namespace sherpaonnx {
namespace alignment {
namespace bridge {

namespace {

double ReadNumber(id value) {
  if (![value isKindOfClass:[NSNumber class]] ||
      CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return [(NSNumber *)value doubleValue];
}

std::string TrimmedUtf8(id value) {
  if (![value isKindOfClass:[NSString class]]) return {};
  return Utf8FromNSString([value
      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]);
}

}  // namespace

std::vector<int32_t> ParseSegmentSampleCounts(NSDictionary *options) {
  id raw = options != nil ? options[@"segmentSampleCounts"] : nil;
  if (![raw isKindOfClass:[NSArray class]]) {
    id chunks = options[@"chunks"];
    if ([chunks isKindOfClass:[NSDictionary class]]) {
      raw = ((NSDictionary *)chunks)[@"segmentSampleCounts"];
    }
  }

  if (![raw isKindOfClass:[NSArray class]]) {
    throw SoCodedError("ALIGNMENT_CHUNKS_MISSING", kMissingSegmentSampleCounts);
  }

  NSArray *arr = (NSArray *)raw;
  std::vector<int32_t> out;
  out.reserve(arr.count);
  for (id value in arr) {
    out.push_back(SanitizeSampleCount(ReadNumber(value)));
  }
  return out;
}

int32_t ParseEstimatedSampleRate(
    NSDictionary *options,
    int32_t fallbackSampleRate) {
  if (options != nil) {
    const double direct = ReadNumber(options[@"sampleRate"]);
    if (std::isfinite(direct) && direct > 0) return SanitizeSampleCount(direct);

    id chunks = options[@"chunks"];
    if ([chunks isKindOfClass:[NSDictionary class]]) {
      const double nested = ReadNumber(((NSDictionary *)chunks)[@"sampleRate"]);
      if (std::isfinite(nested) && nested > 0) return SanitizeSampleCount(nested);
    }
  }

  return fallbackSampleRate;
}

std::string ParseSegmentationBufferId(NSDictionary *options) {
  if (options != nil) {
    auto value = TrimmedUtf8(options[@"segmentationBufferId"]);
    if (!value.empty()) return value;
  }
  throw SoCodedError("ALIGNMENT_FAILED", "options.segmentationBufferId is required for mode=vad.");
}

std::string NormalizeMode(NSString *mode) {
  return NormalizeAlignmentMode(TrimmedUtf8(mode));
}

std::string NormalizeGranularity(NSString *granularity) {
  return NormalizeAlignmentGranularity(TrimmedUtf8(granularity));
}

}  // namespace bridge
}  // namespace alignment
}  // namespace sherpaonnx
