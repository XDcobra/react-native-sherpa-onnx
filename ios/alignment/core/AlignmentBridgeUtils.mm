#import <Foundation/Foundation.h>

#include "AlignmentBridgeUtils.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace sherpaonnx {
namespace alignment {
namespace bridge {

std::vector<int32_t> ParseSegmentSampleCounts(NSDictionary *options) {
  if (options == nil) {
    throw std::runtime_error("ALIGNMENT_CHUNKS_MISSING: Provide options.segmentSampleCounts for estimated mode.");
  }

  id raw = options[@"segmentSampleCounts"];
  if (raw == nil) {
    id chunks = options[@"chunks"];
    if ([chunks isKindOfClass:[NSDictionary class]]) {
      raw = ((NSDictionary *)chunks)[@"segmentSampleCounts"];
    }
  }

  if (![raw isKindOfClass:[NSArray class]]) {
    throw std::runtime_error("ALIGNMENT_CHUNKS_MISSING: Provide options.segmentSampleCounts for estimated mode.");
  }

  NSArray *arr = (NSArray *)raw;
  std::vector<int32_t> out;
  out.reserve(arr.count);
  for (id v in arr) {
    if (![v isKindOfClass:[NSNumber class]]) {
      out.push_back(0);
      continue;
    }
    double x = [(NSNumber *)v doubleValue];
    if (!std::isfinite(x)) {
      out.push_back(0);
      continue;
    }
    int32_t n = static_cast<int32_t>(x);
    out.push_back(std::max<int32_t>(0, n));
  }
  return out;
}

std::vector<float> ParseFloatSamples(NSArray *samples) {
  if (![samples isKindOfClass:[NSArray class]]) {
    throw std::runtime_error("ALIGNMENT_FORCED_CTC_FAILED: samples must be an array of numbers.");
  }

  NSArray *arr = (NSArray *)samples;
  std::vector<float> out;
  out.reserve(arr.count);
  for (id value in arr) {
    if (![value isKindOfClass:[NSNumber class]]) {
      out.push_back(0.0f);
      continue;
    }
    double x = [(NSNumber *)value doubleValue];
    out.push_back(std::isfinite(x) ? static_cast<float>(x) : 0.0f);
  }
  return out;
}

int32_t ParseEstimatedSampleRate(
    NSDictionary *options,
    int32_t fallbackSampleRate) {
  if (options != nil) {
    id direct = options[@"sampleRate"];
    if ([direct isKindOfClass:[NSNumber class]]) {
      double v = [(NSNumber *)direct doubleValue];
      if (std::isfinite(v) && v > 0) {
        return static_cast<int32_t>(v);
      }
    }

    id chunks = options[@"chunks"];
    if ([chunks isKindOfClass:[NSDictionary class]]) {
      id nested = ((NSDictionary *)chunks)[@"sampleRate"];
      if ([nested isKindOfClass:[NSNumber class]]) {
        double v = [(NSNumber *)nested doubleValue];
        if (std::isfinite(v) && v > 0) {
          return static_cast<int32_t>(v);
        }
      }
    }
  }

  return fallbackSampleRate;
}

std::string ParseAlignmentModelPath(NSDictionary *options) {
  NSString *path = [options[@"modelPath"] isKindOfClass:[NSString class]]
      ? options[@"modelPath"]
      : nil;
  NSString *trimmed = path != nil
      ? [path stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if (trimmed == nil || trimmed.length == 0) {
    throw std::runtime_error("ALIGNMENT_MODEL_MISSING: Provide options.modelPath for accurate alignment.");
  }
  return std::string([trimmed UTF8String]);
}

std::string ParseAlignmentVocabPath(NSDictionary *options) {
  NSString *path = [options[@"vocabPath"] isKindOfClass:[NSString class]]
      ? options[@"vocabPath"]
      : nil;
  NSString *trimmed = path != nil
      ? [path stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if (trimmed == nil || trimmed.length == 0) {
    return {};
  }
  return std::string([trimmed UTF8String]);
}

std::string ParseAlignmentProvider(NSDictionary *options) {
  NSString *value = [options[@"provider"] isKindOfClass:[NSString class]]
      ? options[@"provider"]
      : nil;
  NSString *trimmed = value != nil
      ? [value stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if (trimmed == nil || trimmed.length == 0) {
    return {};
  }
  return std::string([trimmed UTF8String]);
}

int32_t ParseAlignmentNumThreads(NSDictionary *options) {
  if (options == nil) {
    return 0;
  }
  id raw = options[@"numThreads"];
  if (raw == nil) {
    return 0;
  }
  if (![raw isKindOfClass:[NSNumber class]]) {
    throw std::runtime_error("ALIGNMENT_OPTIONS_INVALID: numThreads must be an integer >= 1.");
  }
  const double value = [raw doubleValue];
  const int32_t intValue = static_cast<int32_t>(value);
  if (!std::isfinite(value) || value != static_cast<double>(intValue) || intValue < 1) {
    throw std::runtime_error("ALIGNMENT_OPTIONS_INVALID: numThreads must be an integer >= 1.");
  }
  return intValue;
}

int32_t ParseOptionalNumThreads(NSNumber *numThreads) {
  if (numThreads == nil) {
    return 0;
  }
  const double value = [numThreads doubleValue];
  const int32_t intValue = static_cast<int32_t>(value);
  if (!std::isfinite(value) || value != static_cast<double>(intValue) || intValue < 1) {
    throw std::runtime_error("ALIGNMENT_OPTIONS_INVALID: numThreads must be an integer >= 1.");
  }
  return intValue;
}

PcmSliceDescriptor ParsePcmSliceDescriptor(NSDictionary *pcm) {
  if (pcm == nil) {
    throw std::runtime_error("ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm slice descriptor is required.");
  }

  NSString *audioBufferId = [pcm[@"audioBufferId"] isKindOfClass:[NSString class]]
      ? pcm[@"audioBufferId"]
      : nil;
  NSString *trimmedId = audioBufferId != nil
      ? [audioBufferId stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if (trimmedId.length == 0) {
    throw std::runtime_error("ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.audioBufferId is required.");
  }

  id startRaw = pcm[@"startSample"];
  id countRaw = pcm[@"sampleCount"];
  if (![startRaw isKindOfClass:[NSNumber class]] || ![countRaw isKindOfClass:[NSNumber class]]) {
    throw std::runtime_error("ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.startSample and pcm.sampleCount are required.");
  }

  const double startValue = [(NSNumber *)startRaw doubleValue];
  const double countValue = [(NSNumber *)countRaw doubleValue];
  if (!std::isfinite(startValue) || !std::isfinite(countValue)) {
    throw std::runtime_error("ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.startSample and pcm.sampleCount must be finite numbers.");
  }

  const int32_t startSample = static_cast<int32_t>(startValue);
  const int32_t sampleCount = static_cast<int32_t>(countValue);
  if (startValue != static_cast<double>(startSample) ||
      countValue != static_cast<double>(sampleCount)) {
    throw std::runtime_error("ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.startSample and pcm.sampleCount must be integers.");
  }

  if (startSample < 0 || sampleCount <= 0) {
    throw std::runtime_error("ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm slice must be within offline buffer bounds.");
  }

  return PcmSliceDescriptor{
      std::string([trimmedId UTF8String]),
      startSample,
      sampleCount,
  };
}

std::string ParseSegmentationBufferId(NSDictionary *options) {
  if (options == nil) {
    throw std::runtime_error("ALIGNMENT_FAILED: options.segmentationBufferId is required for mode=vad.");
  }
  NSString *value = [options[@"segmentationBufferId"] isKindOfClass:[NSString class]]
      ? options[@"segmentationBufferId"]
      : nil;
  NSString *trimmed = value != nil
      ? [value stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if (trimmed.length > 0) {
    return std::string([trimmed UTF8String]);
  }
  throw std::runtime_error("ALIGNMENT_FAILED: options.segmentationBufferId is required for mode=vad.");
}

std::string ParseSegmentationSource(NSDictionary *options) {
  if (options == nil) return "";
  NSString *value = [options[@"segmentationSource"] isKindOfClass:[NSString class]]
      ? options[@"segmentationSource"]
      : nil;
  NSString *trimmed = value != nil
      ? [[value lowercaseString] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  return std::string([trimmed UTF8String]);
}

int32_t ParseMinAnchors(NSDictionary *options, int32_t defaultValue) {
  if (options == nil) {
    return defaultValue;
  }
  id raw = options[@"minAnchors"];
  if (raw == nil) {
    return defaultValue;
  }
  if (![raw isKindOfClass:[NSNumber class]]) {
    throw std::runtime_error("ALIGNMENT_FAILED: options.minAnchors must be an integer between 1 and 10.");
  }
  double value = [(NSNumber *)raw doubleValue];
  int32_t intValue = static_cast<int32_t>(value);
  if (!std::isfinite(value) || value != static_cast<double>(intValue) || intValue < 1 || intValue > 10) {
    throw std::runtime_error("ALIGNMENT_FAILED: options.minAnchors must be an integer between 1 and 10.");
  }
  return intValue;
}

std::string NormalizeMode(NSString *mode) {
  NSString *m = [mode isKindOfClass:[NSString class]]
      ? [[mode lowercaseString] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if ([m isEqualToString:@"proportional"]) return "proportional";
  if ([m isEqualToString:@"estimated"]) return "estimated";
  if ([m isEqualToString:@"accurate"]) return "accurate";
  if ([m isEqualToString:@"vad"]) return "vad";
  throw std::runtime_error("Unsupported alignment mode");
}

std::string NormalizeGranularity(NSString *granularity) {
  NSString *g = [granularity isKindOfClass:[NSString class]]
      ? [[granularity lowercaseString] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
      : @"";
  if (g == nil || g.length == 0 || [g isEqualToString:@"sentence"]) return "sentence";
  if ([g isEqualToString:@"word"]) return "word";
  if ([g isEqualToString:@"character"]) return "character";
  throw std::runtime_error("Unsupported alignment granularity");
}

}  // namespace bridge
}  // namespace alignment
}  // namespace sherpaonnx
