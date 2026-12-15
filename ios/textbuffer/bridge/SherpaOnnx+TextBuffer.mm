/**
 * SherpaOnnx+TextBuffer.mm
 *
 * Unified pipeline text buffer registry for iOS.
 * Mirrors the Kotlin TextPipelineRegistry with two buffer kinds:
 * - OfflineTextEntry: immutable text (STT result, imported text)
 * - LiveTextEntry: streaming text with partial updates, recording/finished state machine
 *
 * Implements all TurboModule methods for text buffer lifecycle, getters, and release.
 */

#import "../../SherpaOnnx.h"
#include "CodedSplit.h"
#include "LiveTextEventsJsValue.h"
#include "SoReject.h"
#include "TextRegistry.h"
#include "TxtJetsamCaps.h"
#include "TxtString.h"
#include "TxtMetaBridge.h"
#import <React/RCTLog.h>
#import "SoValueObjC.h"
#include "SoObjC.h"
#include <mutex>
#include <unordered_map>
#include <vector>
#include <string>
#include <atomic>
#include <deque>
#include <algorithm>
#include <stdexcept>
#include <chrono>

// ==================== Error Codes ====================
static NSString *const kTxtErrBufferNotFound   = @"TEXT_BUFFER_NOT_FOUND";
static NSString *const kTxtErrInvalidArgument  = @"TEXT_INVALID_ARGUMENT";
static NSString *const kTxtErrAlreadyPopulated = @"TEXT_ALREADY_POPULATED";
static NSString *const kTxtErrSliceInvalid     = @"TEXT_SLICE_INVALID";
static NSString *const kTxtErrSliceTooLarge    = @"TEXT_SLICE_TOO_LARGE";
static NSString *const kTxtErrInternalError    = @"TEXT_INTERNAL_ERROR";

static const int kTxtMaxSliceCount = 16384;

/**
 * Rejects with the TEXT_* code of a shared text registry failure ("TEXT_<X>: message", split once
 * in the shared C++); an uncoded one is TEXT_INTERNAL_ERROR. Same codes as the Android bridge.
 */
static void txtRejectError(RCTPromiseRejectBlock reject, const std::string &error,
                           const char *fallbackMessage) {
    SoRejectCoded(so_coded_error_of(error, {"TEXT_"}, "TEXT_INTERNAL_ERROR", fallbackMessage), reject);
}

// Called from the catch-all of a bridge operation. Preserve coded registry exceptions.
static void txtRejectNativeException(RCTPromiseRejectBlock reject, NSString *fallback) {
    try {
        throw;
    } catch (const std::exception &e) {
        txtRejectError(reject, e.what() ? e.what() : "", "Unknown text buffer error");
    } catch (...) {
        reject(kTxtErrInternalError, fallback, nil);
    }
}

/** Adds the listener that sends pipelineLiveTextSegmentAppended for each committed segment. */
static void txtBindSegmentEvents(SherpaOnnx *module, const std::shared_ptr<TxtLiveEntry> &entry);

// ==================== RN helpers (SoT lives in TextRegistry / Txt*) ====================

static NSDictionary *txtSpatialSpanToDict(const TxtSpatialSpan &span) {
    NSMutableArray *quad = [NSMutableArray arrayWithCapacity:8];
    for (int i = 0; i < 8; i++) {
        [quad addObject:@(span.quad[i])];
    }
    NSMutableDictionary *map = [@{
        @"utf16Start": @(span.utf16Start),
        @"utf16End": @(span.utf16End),
        @"level": NSStringFromUtf8(span.level),
        @"sourceImageBufferId":
            NSStringFromUtf8(span.sourceImageBufferId),
        @"frameIndex": @(span.frameIndex),
        @"quad": quad,
        @"origin": NSStringFromUtf8(span.origin),
    } mutableCopy];
    if (span.hasConfidence) map[@"confidence"] = @(span.confidence);
    if (span.hasPageNumber) map[@"pageNumber"] = @(span.pageNumber);
    if (span.hasPtsUs) map[@"ptsUs"] = @((double)span.ptsUs);
    if (span.hasPageWidth) map[@"pageWidth"] = @(span.pageWidth);
    if (span.hasPageHeight) map[@"pageHeight"] = @(span.pageHeight);
    if (span.hasSectionIndex) map[@"sectionIndex"] = @(span.sectionIndex);
    if (!span.href.empty()) {
        map[@"href"] = NSStringFromUtf8(span.href);
    }
    return map;
}

static NSDictionary *txtOfflineToDict(const TxtOfflineEntry &entry) {
    return @{
        @"bufferId": NSStringFromUtf8(entry.bufferId),
        @"kind": @"offlineTextBuffer",
        @"state": @"immutable",
        @"utf16Length": @(entry.utf16Length()),
        @"tokenCount": @(entry.tokenCount()),
        @"timestampCount": @(entry.timestampCount()),
        @"durationCount": @(entry.durationCount()),
        @"spatialSpanCount": @(entry.spatialSpanCount()),
        @"hasLang": @(entry.hasLang()),
        @"hasEmotion": @(entry.hasEmotion()),
        @"hasEvent": @(entry.hasEvent()),
        @"hasSpatialSpans": @(entry.hasSpatialSpans()),
    };
}

static NSDictionary *txtLiveToDict(TxtLiveEntry &entry) {
    std::string stateValue;
    int64_t totalChars = 0;
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lock(entry.stateMutex);
        stateValue = entry.state == TxtLiveEntry::RECORDING ? "recording" : "finished";
        totalChars = entry.totalCharsWritten;
        enabled = entry.spoolEnabled();
    }
    std::string spoolModeRaw;
    bool ready = false;
    int64_t bytes = 0;
    std::string path;
    {
        std::lock_guard<std::mutex> lock(entry.spoolMutex);
        spoolModeRaw = TxtLiveEntry::spoolingModeRaw(entry.spoolingMode);
        ready = entry.spoolReady;
        bytes = entry.spoolBytes;
        path = entry.spoolPath;
    }
    NSMutableDictionary *dict = [@{
        @"bufferId": NSStringFromUtf8(entry.bufferId),
        @"kind": @"liveTextBuffer",
        @"state": NSStringFromUtf8(stateValue),
        @"totalCharsWritten": @(totalChars),
        @"revision": @(entry.revision.load()),
        @"segmentCount": @(entry.segmentCount()),
        @"spoolMode": NSStringFromUtf8(spoolModeRaw),
        @"spoolEnabled": @(enabled),
        @"spoolReady": @(ready),
        @"spoolBytes": @(bytes),
    } mutableCopy];
    if (!path.empty()) {
        dict[@"spoolPath"] = NSStringFromUtf8(path);
    }
    return dict;
}

static __weak SherpaOnnx *g_txt_partial_event_module = nil;

extern "C" void txt_set_partial_event_module(SherpaOnnx *module) {
    g_txt_partial_event_module = module;
}

// The interval gate (partialEventMinIntervalMs) is applied before this call, in
// txt_dispatch_pipeline_live_text_partial.
static void txt_ios_partial_emit(
    const std::string &bufferId,
    const char *source,
    int utf16Length,
    int64_t revisionValue
) {
    // A throttled callback can arrive on the shared timer thread.
    @autoreleasepool {
        SherpaOnnx *bridge = g_txt_partial_event_module;
        if (bridge == nil) return;
        @try {
            const std::string idForDelivery = bufferId;
            NSDictionary *body = SoValueToNSDictionary(sherpaonnx::events::BuildLiveTextPartialValue(
                bufferId, source ? source : "unknown", utf16Length, revisionValue));
            dispatch_async(dispatch_get_main_queue(), ^{
                // Writers can enqueue out of order. Check at delivery on this serial queue.
                if (bridge != g_txt_partial_event_module ||
                    !txt_claim_partial_delivery(idForDelivery, revisionValue)) return;
                [bridge sendEventWithName:@"pipelineLiveTextPartial" body:body];
            });
        } @catch (NSException *exception) {
            RCTLogError(@"Failed to send live text partial event: %@", exception.reason);
        } @catch (...) {
            RCTLogError(@"Failed to send live text partial event");
        }
    }
}

__attribute__((constructor))
static void txt_register_partial_emit() {
    txt_set_partial_emit_fn(&txt_ios_partial_emit);
}

static void txt_emit_live_text_segment_event(
    SherpaOnnx *module,
    NSString *liveBufferId,
    const TextSegment &segment,
    int totalSegments
) {
    if (module == nil) return;

    @try {
        NSDictionary *body = SoValueToNSDictionary(sherpaonnx::events::BuildLiveTextSegmentAppendedValue(
            Utf8FromNSString(liveBufferId), segment.source,
            segment.segmentIndex, txt_utf16_length(segment.text), totalSegments));

        dispatch_async(dispatch_get_main_queue(), ^{
            [module sendEventWithName:@"pipelineLiveTextSegmentAppended" body:body];
        });
    } @catch (NSException *exception) {
        RCTLogError(@"Failed to send live text segment event: %@", exception.reason);
    } @catch (...) {
        RCTLogError(@"Failed to send live text segment event");
    }
}

// ==================== TurboModule Methods ====================

static void txtBindSegmentEvents(SherpaOnnx *module, const std::shared_ptr<TxtLiveEntry> &entry) {
    __weak SherpaOnnx *weakSelf = module;
    std::weak_ptr<TxtLiveEntry> weakEntry = entry;
    NSString *liveBufferId = NSStringFromUtf8(entry->bufferId);
    entry->addCommitListener([weakSelf, weakEntry, liveBufferId](const TextSegment &segment) {
        SherpaOnnx *strongSelf = weakSelf;
        if (strongSelf == nil) return;
        int totalSegments = segment.segmentIndex + 1;
        if (auto strongEntry = weakEntry.lock()) {
            totalSegments = strongEntry->segmentCount();
        }
        txt_emit_live_text_segment_event(strongSelf, liveBufferId, segment, totalSegments);
    });
}

@implementation SherpaOnnx (TextBuffer)

- (void)createEmptyOfflineTextBuffer:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtOfflineEntry> entry;
        if (txt_create_empty_offline(&bufferId, &err)) entry = txt_get_offline_entry(bufferId);
        if (!entry) {
            txtRejectError(reject, err, "Failed to create offline text buffer");
            return;
        }
        resolve(txtOfflineToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)createOfflineTextBufferFromLive:(NSString *)liveBufferId
                                   mode:(NSString *)mode
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string liveId = Utf8FromNSString(liveBufferId);
        std::string modeStr = mode ? Utf8FromNSString(mode) : "fullIfSpooled";
        // Shared create (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_INVALID_ARGUMENT for an
        // unknown mode, TEXT_SPOOL_* for a spool that cannot be read.
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtOfflineEntry> entry;
        if (txt_create_offline_from_live(liveId, modeStr, &bufferId, &err)) {
            entry = txt_get_offline_entry(bufferId);
        }
        if (!entry) {
            txtRejectError(reject, err, "Failed to create offline text buffer from live");
            return;
        }
        resolve(txtOfflineToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown createOfflineTextBufferFromLive error");
    }
}

- (void)createOfflineTextBufferFromText:(NSString *)text
                                options:(NSDictionary *)options
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
    @try {
        if (text == nil) {
            reject(kTxtErrInvalidArgument, @"text is required", nil);
            return;
        }
        std::string lang;
        std::string emotion;
        std::string event;
        if (options != nil) {
            if ([options[@"lang"] isKindOfClass:[NSString class]]) {
                lang = Utf8FromNSString(options[@"lang"]);
            }
            if ([options[@"emotion"] isKindOfClass:[NSString class]]) {
                emotion = Utf8FromNSString(options[@"emotion"]);
            }
            if ([options[@"event"] isKindOfClass:[NSString class]]) {
                event = Utf8FromNSString(options[@"event"]);
            }
        }
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtOfflineEntry> entry;
        if (txt_create_offline_from_text(Utf8FromNSString(text), lang, emotion, event, &bufferId, &err)) {
            entry = txt_get_offline_entry(bufferId);
        }
        if (!entry) {
            txtRejectError(reject, err, "Failed to create offline text buffer");
            return;
        }
        resolve(txtOfflineToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)populateOfflineTextBufferIfEmpty:(NSString *)bufferId
                                    text:(NSString *)text
                                 options:(NSDictionary *)options
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject
{
    @try {
        if (bufferId == nil || [bufferId length] == 0) {
            reject(kTxtErrInvalidArgument, @"bufferId is required", nil);
            return;
        }

        const std::string bid = Utf8FromNSString(bufferId);
        const std::string t = Utf8FromNSString(text);
        std::string lang;
        std::string emotion;
        std::string event;
        std::vector<std::string> tokens;
        std::vector<int64_t> timestamps;
        std::vector<int64_t> durations;
        if (options != nil) {
            if ([options[@"tokens"] isKindOfClass:[NSArray class]]) {
                for (id token in (NSArray *)options[@"tokens"]) {
                    tokens.push_back([token isKindOfClass:[NSString class]]
                                         ? Utf8FromNSString((NSString *)token)
                                         : std::string());
                }
            }
            // Token times in µs.
            if ([options[@"timestampsUs"] isKindOfClass:[NSArray class]]) {
                for (id value in (NSArray *)options[@"timestampsUs"]) {
                    timestamps.push_back([value isKindOfClass:[NSNumber class]] ? (int64_t)llround([value doubleValue]) : 0);
                }
            }
            if ([options[@"durationsUs"] isKindOfClass:[NSArray class]]) {
                for (id value in (NSArray *)options[@"durationsUs"]) {
                    durations.push_back([value isKindOfClass:[NSNumber class]] ? (int64_t)llround([value doubleValue]) : 0);
                }
            }
            if ([options[@"lang"] isKindOfClass:[NSString class]]) {
                lang = Utf8FromNSString(options[@"lang"]);
            }
            if ([options[@"emotion"] isKindOfClass:[NSString class]]) {
                emotion = Utf8FromNSString(options[@"emotion"]);
            }
            if ([options[@"event"] isKindOfClass:[NSString class]]) {
                event = Utf8FromNSString(options[@"event"]);
            }
        }

        std::string error;
        if (!txt_populate_offline_if_empty(
              bid,
              t,
              tokens,
              timestamps,
              durations,
              lang,
              emotion,
              event,
              &error
            )) {
            // The populate fails only for a missing or an already populated buffer.
            NSString *message = error.empty() ? @"Failed to populate offline text buffer" : NSStringFromUtf8(error);
            reject(txt_get_offline_entry(bid) ? kTxtErrAlreadyPopulated : kTxtErrBufferNotFound, message, nil);
            return;
        }

        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)createLiveTextBuffer:(JS::NativeSherpaOnnx::SpecCreateLiveTextBufferOptions &)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
    @try {
        int windowMaxChars = 65536;
        int maxSegments = 4096;
        bool emitPartialEvents = false;
        int64_t partialEventMinIntervalMs = 0;
        std::string spoolingModeRaw;
        int64_t spoolingThresholdBytes = 0;
        std::string spoolingPath;
        bool spoolingTemporary = true;

        if (auto windowMaxCharsOpt = options.windowMaxChars()) {
            windowMaxChars = static_cast<int>(windowMaxCharsOpt.value());
        }
        if (auto maxSegmentsOpt = options.maxSegments()) {
            maxSegments = static_cast<int>(maxSegmentsOpt.value());
        }
        // Adaptive Jetsam clamp (TextBuffer only; ForceTight = harness).
        // Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-I3).
        (void)txt_ios_apply_jetsam_caps(&windowMaxChars, &maxSegments);
        if (auto emitPartialEventsOpt = options.emitPartialEvents()) {
            emitPartialEvents = emitPartialEventsOpt.value();
        }
        if (auto partialEventMinIntervalMsOpt = options.partialEventMinIntervalMs()) {
            partialEventMinIntervalMs = static_cast<int64_t>(partialEventMinIntervalMsOpt.value());
        }
        // Checked by the shared create (TEXT_INVALID_ARGUMENT for an unknown mode, as on Android).
        if (NSString *rawMode = options.spoolingMode()) {
            spoolingModeRaw = Utf8FromNSString(rawMode);
        }
        if (auto spoolingThresholdBytesOpt = options.spoolingThresholdBytes()) {
            spoolingThresholdBytes = static_cast<int64_t>(spoolingThresholdBytesOpt.value());
        }
        if (NSString *path = options.spoolingPath()) {
            if (path.length > 0) {
                spoolingPath = Utf8FromNSString(path);
            }
        }
        if (auto spoolingTemporaryOpt = options.spoolingTemporary()) {
            spoolingTemporary = spoolingTemporaryOpt.value();
        } else {
            spoolingTemporary = spoolingPath.empty();
        }

        // The shared create ignores the path when spooling is off.
        if (spoolingPath.empty()) {
            NSString *tmpDir = NSTemporaryDirectory();
            if (tmpDir == nil || tmpDir.length == 0) tmpDir = @"/tmp";
            NSString *fileName = [NSString stringWithFormat:@"txt_spool_%@.bin", [[NSUUID UUID] UUIDString]];
            NSString *joined = [tmpDir stringByAppendingPathComponent:fileName];
            spoolingPath = Utf8FromNSString(joined);
        }

        // Shared create (same as Android): window, spool mode, path and threshold in one call;
        // a spool that is on opens its writer now (TEXT_SPOOL_* on failure).
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtLiveEntry> entry;
        if (txt_create_live(windowMaxChars, maxSegments, emitPartialEvents, partialEventMinIntervalMs,
                            spoolingModeRaw, spoolingPath, spoolingTemporary,
                            spoolingThresholdBytes, &bufferId, &err)) {
            entry = txt_get_live_entry(bufferId);
        }
        if (!entry) {
            txtRejectError(reject, err, "Failed to create live text buffer");
            return;
        }
        txtBindSegmentEvents(self, entry);
        resolve(txtLiveToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown createLiveTextBuffer error");
    }
}

- (void)createLiveTextBufferFromOffline:(NSString *)offlineBufferId
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string offId = Utf8FromNSString(offlineBufferId);
        NSString *tmpDir = NSTemporaryDirectory();
        if (tmpDir == nil || tmpDir.length == 0) tmpDir = @"/tmp";
        NSString *fileName = [NSString stringWithFormat:@"txt_spool_%@.bin", [[NSUUID UUID] UUIDString]];
        NSString *joined = [tmpDir stringByAppendingPathComponent:fileName];
        std::string spoolPath = Utf8FromNSString(joined);

        std::string bufferId;
        std::string errCode;
        std::string errMsg;
        if (!txt_create_live_from_offline(offId, 65536, 4096, false, 0, "on", spoolPath, true,
                                          &bufferId, &errCode, &errMsg)) {
            // Carry the native code (TEXT_BUFFER_NOT_FOUND, TEXT_SPOOL_UNAVAILABLE, ...) through.
            NSString *code = errCode.empty() ? kTxtErrInternalError : NSStringFromUtf8(errCode);
            NSString *msg = errMsg.empty()
                ? [NSString stringWithFormat:@"Failed to create live text buffer from %@", offlineBufferId]
                : (NSStringFromUtf8(errMsg));
            reject(code, msg, nil);
            return;
        }

        auto entry = txt_get_live_entry(bufferId);
        if (!entry) {
            reject(kTxtErrInternalError, @"Live text buffer missing after createLiveFromOffline", nil);
            return;
        }
        txtBindSegmentEvents(self, entry);
        resolve(txtLiveToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown createLiveTextBufferFromOffline error");
    }
}

- (void)finalizeLiveTextBuffer:(NSString *)liveBufferId
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
    @try {
        // Shared finalize (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED.
        std::string err;
        if (!txt_finalize_live(Utf8FromNSString(liveBufferId), &err)) {
            txtRejectError(reject, err, "Failed to finalize live text buffer");
            return;
        }
        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown finalizeLiveTextBuffer error");
    }
}

- (void)getPipelineTextBufferInfo:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);

        if (auto offline = txt_get_offline_entry(bid)) {
            resolve(txtOfflineToDict(*offline));
            return;
        }
        if (auto live = txt_get_live_entry(bid)) {
            resolve(txtLiveToDict(*live));
            return;
        }
        reject(kTxtErrBufferNotFound,
               [NSString stringWithFormat:@"Text buffer not found: %@", bufferId], nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)releasePipelineTextBuffer:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        // Shared release (same as Android); an unknown id is not an error.
        txt_release_buffer(bid);
        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown releasePipelineTextBuffer error");
    }
}

// ==================== Offline Getters ====================

- (void)getOfflineTextBufferTextSlice:(NSString *)bufferId
                            utf16Start:(double)utf16Start
                              maxUtf16:(double)maxUtf16
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        int s = (int)utf16Start;
        int m = (int)maxUtf16;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid,
                   [NSString stringWithFormat:@"Invalid slice args: start=%d, max=%d", s, m], nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge,
                   [NSString stringWithFormat:@"maxUtf16 %d exceeds max %d", m, kTxtMaxSliceCount], nil);
            return;
        }

        std::string slice;
        std::string err;
        if (!txt_copy_offline_text_utf16_slice(bid, s, m, &slice, &err)) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve(TxtStringFromUtf8(slice));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferTokensSlice:(NSString *)bufferId
                                  start:(double)start
                               maxCount:(double)maxCount
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &tokens = it->second->tokens;
        int total = (int)tokens.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:NSStringFromUtf8(tokens[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferTimestampsSlice:(NSString *)bufferId
                                      start:(double)start
                                   maxCount:(double)maxCount
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &timestamps = it->second->timestamps;
        int total = (int)timestamps.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:@((double)timestamps[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferDurationsSlice:(NSString *)bufferId
                                     start:(double)start
                                  maxCount:(double)maxCount
                                   resolve:(RCTPromiseResolveBlock)resolve
                                    reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &durations = it->second->durations;
        int total = (int)durations.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:@((double)durations[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferSpatialSpansSlice:(NSString *)bufferId
                                        start:(double)start
                                     maxCount:(double)maxCount
                                      resolve:(RCTPromiseResolveBlock)resolve
                                       reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &spans = it->second->spatialSpans;
        int total = (int)spans.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:txtSpatialSpanToDict(spans[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferLang:(NSString *)bufferId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve(NSStringFromUtf8(it->second->lang));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferEmotion:(NSString *)bufferId
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve(NSStringFromUtf8(it->second->emotion));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)getOfflineTextBufferEvent:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = Utf8FromNSString(bufferId);
        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve(NSStringFromUtf8(it->second->event));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

// ==================== Live Getters ====================

- (void)getLiveTextBufferPartialSlice:(NSString *)liveBufferId
                            utf16Start:(double)utf16Start
                              maxUtf16:(double)maxUtf16
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string lid = Utf8FromNSString(liveBufferId);
        int s = (int)utf16Start;
        int m = (int)maxUtf16;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }

        std::string slice;
        std::string err;
        if (!txt_copy_live_snapshot_utf16_slice(lid, s, m, &slice, &err)) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Live text buffer not found: %@", liveBufferId], nil);
            return;
        }
        resolve(TxtStringFromUtf8(slice));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

- (void)setLiveTextBufferPartial:(NSString *)liveBufferId
                            text:(NSString *)text
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    @try {
        // Shared op (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*.
        std::string err;
        if (!txt_write_partial(Utf8FromNSString(liveBufferId), Utf8FromNSString(text), &err)) {
            txtRejectError(reject, err, "writePartial failed");
            return;
        }
        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown setLiveTextBufferPartial error");
    }
}

- (void)appendLiveTextBufferPartial:(NSString *)liveBufferId
                               text:(NSString *)text
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
    @try {
        // Shared op (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*.
        std::string err;
        if (!txt_append_text(Utf8FromNSString(liveBufferId), Utf8FromNSString(text), &err)) {
            txtRejectError(reject, err, "appendText failed");
            return;
        }
        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown appendLiveTextBufferPartial error");
    }
}

- (void)appendLiveTextSegment:(NSString *)liveBufferId
                          text:(NSString *)text
                        tokens:(NSArray *)tokens
                  timestampsUs:(NSArray *)timestampsUs
                          meta:(NSDictionary *)meta
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string lid = Utf8FromNSString(liveBufferId);
        std::string textStr = Utf8FromNSString(text);

        std::vector<std::string> tokenVec;
        if (tokens != nil) {
            tokenVec.reserve(tokens.count);
            for (id obj in tokens) {
                if ([obj isKindOfClass:[NSString class]]) {
                    tokenVec.emplace_back(Utf8FromNSString((NSString *)obj));
                }
            }
        }

        std::vector<int64_t> timestampVec;
        if (timestampsUs != nil) {
            timestampVec.reserve(timestampsUs.count);
            for (id obj in timestampsUs) {
                if ([obj isKindOfClass:[NSNumber class]]) {
                    timestampVec.emplace_back((int64_t)llround([(NSNumber *)obj doubleValue]));
                }
            }
        }

        // Shared op (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*.
        std::string err;
        const int segmentIndex = txt_commit_segment(lid, textStr, tokenVec, timestampVec, "append",
                                                    txtMetaJsonFromDict(meta), -1, &err);
        if (segmentIndex < 0) {
            txtRejectError(reject, err, "appendLiveTextSegment failed");
            return;
        }
        resolve(@{ @"segmentIndex": @(segmentIndex) });
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown appendLiveTextSegment error");
    }
}

- (void)getLiveTextBufferSegments:(NSString *)liveBufferId
                        startIndex:(double)startIndex
                          maxCount:(double)maxCount
                           options:(JS::NativeSherpaOnnx::SpecGetLiveTextBufferSegmentsOptions &)options
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string lid = Utf8FromNSString(liveBufferId);
        int s = (int)startIndex;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge,
                   [NSString stringWithFormat:@"maxCount %d exceeds max %d", m, kTxtMaxSliceCount], nil);
            return;
        }

        auto entry = txt_get_live_entry(lid);
        if (!entry) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Live text buffer not found: %@", liveBufferId], nil);
            return;
        }

        auto includeTokensOpt = options.includeTokens();
        BOOL includeTokens = includeTokensOpt.has_value() ? includeTokensOpt.value() : NO;
        auto includeTimestampsOpt = options.includeTimestamps();
        BOOL includeTimestamps = includeTimestampsOpt.has_value() ? includeTimestampsOpt.value() : NO;
        auto includeMetaOpt = options.includeMeta();
        BOOL includeMeta = includeMetaOpt.has_value() ? includeMetaOpt.value() : NO;

        auto segments = entry->getSegments(s, m);
        NSMutableArray *segmentArray = [NSMutableArray arrayWithCapacity:segments.size()];
        for (const auto &seg : segments) {
            NSMutableDictionary *segmentMap = [@{
                @"text": TxtStringFromUtf8(seg.text),
                @"source": NSStringFromUtf8(seg.source),
                @"segmentIndex": @(seg.segmentIndex),
            } mutableCopy];

            if (includeTokens) {
                NSMutableArray *tokenArr = [NSMutableArray arrayWithCapacity:seg.tokens.size()];
                for (const auto &tok : seg.tokens) {
                    [tokenArr addObject:NSStringFromUtf8(tok)];
                }
                segmentMap[@"tokens"] = tokenArr;
            }

            if (includeTimestamps) {
                NSMutableArray *tsArr = [NSMutableArray arrayWithCapacity:seg.timestamps.size()];
                for (int64_t ts : seg.timestamps) {
                    [tsArr addObject:@((double)ts)];
                }
                segmentMap[@"timestampsUs"] = tsArr;
                if (seg.startTimeUs >= 0) {
                    segmentMap[@"startTimeUs"] = @((double)seg.startTimeUs);
                }
            }

            if (includeMeta && !seg.metaJson.empty()) {
                NSDictionary *metaDict = txtMetaDictFromJson(seg.metaJson);
                if (metaDict != nil) {
                    segmentMap[@"meta"] = metaDict;
                }
            }

            [segmentArray addObject:segmentMap];
        }

        resolve(@{ @"segments": segmentArray });
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unknown getLiveTextBufferSegments error");
    }
}

- (void)getLiveTextBufferSegmentCount:(NSString *)liveBufferId
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
    @try {
        auto entry = txt_get_live_entry(Utf8FromNSString(liveBufferId));
        if (!entry) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Live text buffer not found: %@", liveBufferId], nil);
            return;
        }
        resolve(@(entry->segmentCount()));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    } @catch (...) {
        txtRejectNativeException(reject, @"Unexpected native text buffer error");
    }
}

@end
