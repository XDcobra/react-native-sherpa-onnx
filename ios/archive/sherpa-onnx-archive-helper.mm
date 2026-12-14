/**
 * sherpa-onnx-archive-helper.mm
 *
 * Thin Objective-C wrapper around the shared C++ extractor (android/src/main/cpp/archive): the same
 * hardened implementation Android uses (path and symlink checks, SECURE_* flags, resume, cancel and
 * SHA-256). This file only converts arguments and the result to the JS-facing dictionaries.
 */

#import "sherpa-onnx-archive-helper.h"

#import <Foundation/Foundation.h>

#include <string>

#include "SoObjC.h"
#include "sherpa-onnx-archive-extractor.h"
#include "sherpa-onnx-archive-remove-tree.h"

@implementation SherpaOnnxArchiveHelper

+ (void)beginOperation:(NSString *)operationId {
  ArchiveHelper::BeginOperation(Utf8FromNSString(operationId));
}

+ (nullable NSError *)removeFileTree:(NSString *)path {
  const RemoveTreeResult result = RemoveTreeNoFollow(Utf8FromNSString(path));
  if (result.ok) return nil;
  return [NSError errorWithDomain:@"SherpaOnnx"
                             code:6
                         userInfo:@{
                           NSLocalizedDescriptionKey: NSStringFromUtf8(result.message),
                           @"code": NSStringFromUtf8(result.code),
                         }];
}

+ (void)cancelOperation:(NSString *)operationId {
  const std::string opId = Utf8FromNSString(operationId);
  if (!opId.empty()) {
    ArchiveHelper::CancelOperation(opId);
  }
}

- (NSDictionary *)probe:(NSString *)sourcePath
          expectedBytes:(NSNumber *)expectedBytes
{
  const long long expected =
      (expectedBytes != nil && expectedBytes.longLongValue > 0) ? expectedBytes.longLongValue : -1;
  const ArchiveProbeResult probe = ArchiveHelper::Probe(Utf8FromNSString(sourcePath), expected);
  NSMutableDictionary *out = [NSMutableDictionary dictionaryWithDictionary:@{
    @"ok": @(probe.ok),
    @"fileSize": @(probe.file_size),
    @"format": NSStringFromUtf8(probe.format),
  }];
  if (!probe.ok) {
    out[@"code"] = NSStringFromUtf8(probe.error_code);
    out[@"message"] = NSStringFromUtf8(probe.error);
  }
  return out;
}

- (NSDictionary *)extract:(NSString *)sourcePath
                targetPath:(NSString *)targetPath
                     force:(BOOL)force
               skipEntries:(int)skipEntries
               operationId:(NSString *)operationId
        skipIntegrityProbe:(BOOL)skipIntegrityProbe
                  progress:(SherpaOnnxArchiveProgressBlock)progress
{
  ArchiveHelper::ProgressCallback onProgress;
  if (progress != nil) {
    onProgress = [progress](long long bytes, long long total, double percent, int entryIndex) {
      progress(bytes, total, percent, entryIndex);
    };
  }

  const ExtractionResult result = ArchiveHelper::Extract(
      Utf8FromNSString(sourcePath), Utf8FromNSString(targetPath), force == YES, skipEntries,
      onProgress, Utf8FromNSString(operationId), skipIntegrityProbe == YES);

  NSMutableDictionary *out = [NSMutableDictionary dictionaryWithDictionary:@{
    @"success": @(result.success),
    @"paused": @(result.paused),
    @"lastEntryIndex": @(result.last_entry_index),
    @"lastEntryPath": NSStringFromUtf8(result.last_entry_path),
    @"bytesExtracted": @(result.bytes_extracted),
  }];
  if (result.success) {
    out[@"path"] = targetPath;
    out[@"sha256"] = NSStringFromUtf8(result.sha256);
  } else if (!result.paused) {
    out[@"reason"] = NSStringFromUtf8(result.error);
  }
  return out;
}

- (NSString *)computeFileSha256:(NSString *)filePath
                           error:(NSError * _Nullable * _Nullable)error
{
  std::string failure;
  std::string digest;
  if (!ArchiveHelper::ComputeFileSha256(Utf8FromNSString(filePath), &failure, &digest)) {
    if (error) {
      *error = [NSError errorWithDomain:@"SherpaOnnx" code:5
                               userInfo:@{NSLocalizedDescriptionKey: NSStringFromUtf8(failure)}];
    }
    return nil;
  }
  return NSStringFromUtf8(digest);
}

@end
