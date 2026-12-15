#ifndef FileIOResolver_h
#define FileIOResolver_h

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

// FILEIO_* error codes matching the JS side
extern NSString * const kFIOErrInvalidArgument;
extern NSString * const kFIOErrUnsupportedLocationKind;
extern NSString * const kFIOErrUnsupportedOnPlatform;
extern NSString * const kFIOErrPermissionDenied;
extern NSString * const kFIOErrNotFound;
extern NSString * const kFIOErrAlreadyExists;
extern NSString * const kFIOErrReadError;
extern NSString * const kFIOErrWriteError;
extern NSString * const kFIOErrResolveError;
extern NSString * const kFIOErrCancelled;
extern NSString * const kFIOErrPathTraversalBlocked;

/**
 * Resolved read handle for a FileSource.
 */
@interface FileIOReadHandle : NSObject
@property (nonatomic, assign) BOOL isFilePath;
@property (nonatomic, strong, nullable) NSString *filePath;
@property (nonatomic, strong, nullable) NSInputStream *stream;
@property (nonatomic, assign) int64_t length; // -1 if unknown
@property (nonatomic, strong, nullable) NSURL *securityScopedURL; // non-nil if we started access
- (void)cleanup;
@end

/**
 * Resolved write handle for a FileDestination.
 */
@interface FileIOWriteHandle : NSObject
@property (nonatomic, assign) BOOL isFilePath;
@property (nonatomic, strong, nullable) NSString *filePath;
@property (nonatomic, strong, nullable) NSOutputStream *stream;
@property (nonatomic, strong, nullable) NSString *resultPath; // canonical output path/URI
@property (nonatomic, strong, nullable) NSURL *securityScopedURL; // non-nil if we started access
- (void)cleanup;
/**
 * Call immediately before opening `filePath` for a write that truncates it in place (never
 * earlier: a request that fails validation must leave the file alone). An audio buffer may map
 * the file at this path (a spool it adopted): it is unlinked first, so the write gets a new
 * file and the buffer keeps the old one. Returns NO (kFIOErrWriteError) when the mapped file
 * cannot be unlinked. Writes that replace the path atomically do not need it. Content that is
 * not a local file (stream handles) is not touched.
 */
- (BOOL)prepareForOverwriteWithError:(NSString * _Nullable * _Nullable)errorCode
                             message:(NSString * _Nullable * _Nullable)errorMessage;
@end

/**
 * Central resolver for FileSource / FileDestination on iOS.
 */
@interface FileIOResolver : NSObject

+ (nullable FileIOReadHandle *)resolveSource:(NSDictionary *)source
                                       error:(NSString * _Nullable * _Nullable)errorCode
                                     message:(NSString * _Nullable * _Nullable)errorMessage;

+ (nullable FileIOWriteHandle *)resolveDestination:(NSDictionary *)destination
                                         overwrite:(BOOL)overwrite
                            createParentDirectories:(BOOL)createParentDirs
                                              error:(NSString * _Nullable * _Nullable)errorCode
                                            message:(NSString * _Nullable * _Nullable)errorMessage;

/** Resolve a source to a local file path. Copies stream sources to temp. */
+ (nullable NSString *)resolveSourceToFilePath:(NSDictionary *)source
                                         error:(NSString * _Nullable * _Nullable)errorCode
                                       message:(NSString * _Nullable * _Nullable)errorMessage;

/**
 * document/ and pdf/: require a seekable filesystem path (no stream copy).
 * Does not cleanup [handle]; caller still owns it.
 */
+ (nullable NSString *)seekableFilePathFromHandle:(nullable FileIOReadHandle *)handle
                                   openFailedCode:(nullable NSString *)openFailedCode
                                           logTag:(nullable NSString *)logTag
                                            error:(NSString * _Nullable * _Nullable)errorCode
                                          message:(NSString * _Nullable * _Nullable)errorMessage;

/**
 * Path FFmpeg / libavformat can open. File-path handles are returned as-is
 * (iOS `appBundle` is a real file). Stream handles are copied into
 * `Caches/fileio_nofd/<sha256>` with a cache hit on reuse.
 * The caller owns the read handle and the pin on any returned nofd cache path.
 */
+ (nullable NSString *)demuxableFilePathFromHandle:(nullable FileIOReadHandle *)handle
                                            source:(nullable NSDictionary *)source
                                            error:(NSString * _Nullable * _Nullable)errorCode
                                          message:(NSString * _Nullable * _Nullable)errorMessage;

+ (BOOL)isNofdCachePath:(NSString *)path;
+ (void)unpinNofdPath:(NSString *)path;
+ (void)unpinNofdPaths:(NSArray<NSString *> *)paths;
+ (void)retainNofdPinForBuffer:(NSString *)bufferId path:(NSString *)path;
+ (void)releaseNofdPinForBuffer:(NSString *)bufferId;
+ (void)configureNoFdCacheMaxBytes:(nullable NSNumber *)maxBytes
                          maxAgeMs:(nullable NSNumber *)maxAgeMs
                             error:(NSString * _Nullable * _Nullable)errorCode
                           message:(NSString * _Nullable * _Nullable)errorMessage;

@end

NS_ASSUME_NONNULL_END

#endif /* FileIOResolver_h */
