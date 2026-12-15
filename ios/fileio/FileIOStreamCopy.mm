#import "FileIOStreamCopy.h"
#import "FileIOResolver.h"

#include <sys/stat.h>
#include <unistd.h>

#include "SoCancel.h"
#include "SoObjC.h"

@implementation FileIOStreamCopy

+ (BOOL)isCancelled:(NSString *)operationId {
  return sherpaonnx::cancel::IsCancelled(Utf8FromNSString(operationId));
}

+ (int64_t)copyFromPath:(NSString *)inputPath
                  toPath:(NSString *)outputPath
             operationId:(NSString * _Nullable)operationId
               onProgress:(void (^ _Nullable)(int64_t, int64_t, int))progressBlock
                    error:(NSString * _Nullable * _Nullable)errorCode
                  message:(NSString * _Nullable * _Nullable)errorMessage
{
  NSFileManager *fm = [NSFileManager defaultManager];
  NSDictionary *attrs = [fm attributesOfItemAtPath:inputPath error:nil];
  int64_t totalBytes = [attrs[NSFileSize] longLongValue];

  NSInputStream *input = [NSInputStream inputStreamWithFileAtPath:inputPath];
  if (!input) {
    if (errorCode) *errorCode = kFIOErrReadError;
    if (errorMessage) *errorMessage = @"Cannot open input file";
    return -1;
  }
  [input open];
  @try {
    if (input.streamStatus == NSStreamStatusError) {
      if (errorCode) *errorCode = kFIOErrReadError;
      if (errorMessage) *errorMessage = input.streamError.localizedDescription ?: @"Cannot open input file";
      return -1;
    }
    return [self copyFromStream:input totalBytes:totalBytes toPath:outputPath
                    operationId:operationId onProgress:progressBlock
                          error:errorCode message:errorMessage];
  } @finally {
    [input close];
  }
}

+ (int64_t)copyFromStream:(NSInputStream *)inputStream
                totalBytes:(int64_t)totalBytes
                    toPath:(NSString *)outputPath
               operationId:(NSString * _Nullable)operationId
                onProgress:(void (^ _Nullable)(int64_t, int64_t, int))progressBlock
                     error:(NSString * _Nullable * _Nullable)errorCode
                   message:(NSString * _Nullable * _Nullable)errorMessage
{
  NSOutputStream *output = [NSOutputStream outputStreamToFileAtPath:outputPath append:NO];
  [output open];
  if (output.streamStatus != NSStreamStatusOpen) {
    if (errorCode) *errorCode = kFIOErrWriteError;
    if (errorMessage) *errorMessage = output.streamError.localizedDescription ?: @"Cannot open output file";
    [output close];
    return -1;
  }

  // Only a successful open created or truncated a file. Do not remove a
  // replacement if another writer has renamed a different file over it.
  const char *path = outputPath.fileSystemRepresentation;
  struct stat opened;
  BOOL ownsFile = path && stat(path, &opened) == 0 && S_ISREG(opened.st_mode);
  int64_t result = -1;
  @try {
    result = [self doCopy:inputStream toOutput:output totalBytes:totalBytes
              operationId:operationId onProgress:progressBlock
                    error:errorCode message:errorMessage];
  } @catch (NSException *exception) {
    if (errorCode) *errorCode = kFIOErrWriteError;
    if (errorMessage) *errorMessage = exception.reason ?: @"Copy failed";
  } @catch (...) {
    if (errorCode) *errorCode = kFIOErrWriteError;
    if (errorMessage) *errorMessage = @"Copy failed";
  }
  [output close];
  if (result < 0 && ownsFile) {
    struct stat current;
    if (stat(path, &current) == 0 && current.st_dev == opened.st_dev && current.st_ino == opened.st_ino) {
      unlink(path);
    }
  }
  return result;
}

+ (int64_t)doCopy:(NSInputStream *)input
         toOutput:(NSOutputStream *)output
       totalBytes:(int64_t)totalBytes
      operationId:(NSString * _Nullable)operationId
       onProgress:(void (^ _Nullable)(int64_t, int64_t, int))progressBlock
            error:(NSString * _Nullable * _Nullable)errorCode
          message:(NSString * _Nullable * _Nullable)errorMessage
{
  static const NSUInteger kBufferSize = 65536;
  uint8_t buffer[kBufferSize];
  int64_t totalTransferred = 0;

  while (YES) {
    if (operationId && [self isCancelled:operationId]) {
      if (errorCode) *errorCode = kFIOErrCancelled;
      if (errorMessage) *errorMessage = @"Operation cancelled";
      return -1;
    }

    NSInteger bytesRead = [input read:buffer maxLength:kBufferSize];
    if (bytesRead < 0) {
      if (errorCode) *errorCode = kFIOErrReadError;
      if (errorMessage) *errorMessage = @"Error reading from source";
      return -1;
    }
    if (bytesRead == 0) break;

    NSInteger totalWritten = 0;
    while (totalWritten < bytesRead) {
      NSInteger written = [output write:buffer + totalWritten maxLength:bytesRead - totalWritten];
      if (written <= 0) {
        if (errorCode) *errorCode = kFIOErrWriteError;
        if (errorMessage) *errorMessage = @"Error writing to destination";
        return -1;
      }
      totalWritten += written;
    }
    totalTransferred += bytesRead;

    if (progressBlock) {
      int percent = (totalBytes > 0) ? (int)((totalTransferred * 100) / totalBytes) : 0;
      if (percent > 100) percent = 100;
      progressBlock(totalTransferred, totalBytes, percent);
    }
  }

  return totalTransferred;
}

@end
