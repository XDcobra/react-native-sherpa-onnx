/**
 * SherpaOnnx+TTSBatch.mm — Buffer-to-buffer offline TTS synthesis.
 */

#import "../../SherpaOnnx.h"
#import <React/RCTLog.h>

#include "engine/TtsEngineStore.h"
#include "options/TtsGenerationOptionsHelpers.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "AudioRegistry.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "TextRegistry.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

/** Cancel flags of running synthesizeTts calls, keyed by operationId. */
class TtsSynthesisCancellation {
public:
    static TtsSynthesisCancellation &Instance() {
        static TtsSynthesisCancellation inst;
        return inst;
    }

    std::shared_ptr<std::atomic<bool>> Begin(const std::string &operationId) {
        if (operationId.empty()) return nullptr;
        auto flag = std::make_shared<std::atomic<bool>>(false);
        std::lock_guard<std::mutex> lock(mutex_);
        flags_[operationId] = flag;
        return flag;
    }

    void Cancel(const std::string &operationId) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = flags_.find(operationId);
        if (it != flags_.end() && it->second) it->second->store(true);
    }

    void End(const std::string &operationId, const std::shared_ptr<std::atomic<bool>> &flag) {
        if (operationId.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = flags_.find(operationId);
        if (it != flags_.end() && it->second == flag) flags_.erase(it);
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> flags_;
};

std::string TtsOperationIdFromOptions(NSDictionary *options) {
    id raw = options != nil ? options[@"operationId"] : nil;
    if (![raw isKindOfClass:[NSString class]]) return "";
    NSString *trimmed = [(NSString *)raw stringByTrimmingCharactersInSet:
                         [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    return trimmed.length > 0 ? std::string([trimmed UTF8String]) : "";
}

}  // namespace

@implementation SherpaOnnx (TTSBatch)

static NSString *const kOfflineOomCode = @"TTS_OUT_OF_MEMORY";
static NSString *const kTtsCancelledCode = @"TTS_CANCELLED";
static NSString *const kOfflineTtsOomMessage =
    @"Not enough memory for offline text-to-speech. Please use a streaming mode for large inputs. "
    @"Alternatively, use the segmentation engine to process smaller segments with offline models "
    @"(see docs/segmentation-engine.md).";

/** Rejects with the reason the shared wrapper gave for a result without audio. */
static void RejectTtsGenerateError(RCTPromiseRejectBlock reject,
                                   const sherpaonnx::TtsWrapper::AudioResult &audio,
                                   const std::string &executionProvider) {
    if (audio.errorCode == sherpaonnx::kTtsErrorOom) {
        NSLog(@"synthesizeTts native OOM: %s", audio.errorMessage.c_str());
        reject(kOfflineOomCode, kOfflineTtsOomMessage, nil);
        return;
    }
    NSString *message = audio.errorMessage.empty()
        ? nil
        : [NSString stringWithUTF8String:audio.errorMessage.c_str()];
    SherpaRejectRun(reject, @"TTS_GENERATE_FAILED", audio.errorCode,
                    message ?: @"TTS generated empty audio", executionProvider);
}

/**
 * Batch synthesis runs here, not on the module's method queue, so other SDK calls
 * (buffers, unload, player) are not blocked while a model generates. Serial: one
 * batch synthesis at a time, as before.
 */
static dispatch_queue_t TtsSynthesisQueue() {
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
            DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
        queue = dispatch_queue_create("com.sherpaonnx.tts.synthesis", attr);
    });
    return queue;
}

- (void)so_synthesizeTts:(NSString *)instanceId
         textInBufferId:(NSString *)textInBufferId
        audioOutBufferId:(NSString *)audioOutBufferId
                 options:(NSDictionary *)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    // Registered here, on the module queue, so a later cancelTtsSynthesis call always finds it.
    std::string operationId = TtsOperationIdFromOptions(options);
    std::shared_ptr<std::atomic<bool>> cancelFlag =
        TtsSynthesisCancellation::Instance().Begin(operationId);
    dispatch_async(TtsSynthesisQueue(), ^{
        [self so_synthesizeTtsNow:instanceId
                   textInBufferId:textInBufferId
                  audioOutBufferId:audioOutBufferId
                           options:options
                       cancelFlag:cancelFlag
                           resolve:resolve
                            reject:reject];
        TtsSynthesisCancellation::Instance().End(operationId, cancelFlag);
    });
}

/**
 * Stops the synthesizeTts call started with this operationId: the model stops at its
 * next chunk (the progress callback returns 0) and that call rejects with TTS_CANCELLED
 * instead of keeping partial audio. Unknown ids are ignored.
 */
- (void)cancelTtsSynthesis:(NSString *)operationId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
    NSString *trimmed = [operationId ?: @"" stringByTrimmingCharactersInSet:
                         [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (trimmed.length > 0) {
        TtsSynthesisCancellation::Instance().Cancel(std::string([trimmed UTF8String]));
    }
    resolve(nil);
}

- (void)so_synthesizeTtsNow:(NSString *)instanceId
             textInBufferId:(NSString *)textInBufferId
            audioOutBufferId:(NSString *)audioOutBufferId
                     options:(NSDictionary *)options
                  cancelFlag:(std::shared_ptr<std::atomic<bool>>)cancelFlag
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    auto isCancelled = [cancelFlag]() { return cancelFlag != nullptr && cancelFlag->load(); };
    if (isCancelled()) {
        reject(kTtsCancelledCode, @"TTS synthesis was cancelled", nil);
        return;
    }
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"TTS_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }
    if (textInBufferId == nil || [textInBufferId length] == 0) {
        reject(@"TTS_TEXT_BUFFER_NOT_FOUND", @"textInBufferId is required", nil);
        return;
    }
    if (audioOutBufferId == nil || [audioOutBufferId length] == 0) {
        reject(@"TTS_AUDIO_OUT_NOT_FOUND", @"audioOutBufferId is required", nil);
        return;
    }

    std::string instanceIdStr = [instanceId UTF8String];
    std::string textInIdStr = [textInBufferId UTF8String];
    std::string audioOutIdStr = [audioOutBufferId UTF8String];

    // 1. Resolve TTS engine. Keep our own references so unload cannot free the
    // wrapper mid-run, and hold only this instance's engine lock while generating.
    std::shared_ptr<sherpaonnx::TtsWrapper> wrapperRef;
    std::shared_ptr<std::mutex> engineMutex;
    {
        std::lock_guard<std::mutex> ttsLock(g_tts_mutex);
        auto ttsIt = g_tts_instances.find(instanceIdStr);
        if (ttsIt != g_tts_instances.end() && ttsIt->second) {
            wrapperRef = ttsIt->second->wrapper;
            engineMutex = ttsIt->second->engineMutex;
        }
    }
    if (wrapperRef == nullptr || engineMutex == nullptr) {
        reject(@"TTS_NOT_INITIALIZED", @"TTS not initialized. Call initializeTts() first.", nil);
        return;
    }
    std::lock_guard<std::mutex> engineLock(*engineMutex);
    if (!wrapperRef->isInitialized()) {
        reject(@"TTS_NOT_INITIALIZED", @"TTS not initialized. Call initializeTts() first.", nil);
        return;
    }
    sherpaonnx::TtsWrapper *wrapper = wrapperRef.get();

    // 2. Resolve input text buffer
    if (textInIdStr.find("txt_off_") != 0) {
        reject(@"TTS_TEXT_BUFFER_KIND_MISMATCH",
               [NSString stringWithFormat:@"Expected offline text buffer (txt_off_*), got: %@", textInBufferId], nil);
        return;
    }
    std::string text;
    {
        TxtOfflineTextView textView;
        std::string viewCode;
        std::string viewMsg;
        if (!txt_acquire_offline_text_view(textInIdStr, /*allowEmpty=*/true, &textView, &viewCode,
                                           &viewMsg)) {
            NSString *msg = [NSString stringWithUTF8String:viewMsg.c_str()] ?: @"Text buffer read failed";
            reject(@"TTS_TEXT_BUFFER_NOT_FOUND", msg, nil);
            return;
        }
        if (textView.bytes == 0 || textView.data == nullptr) {
            if (!NSDictionaryHasPhonemeInput(options)) {
                reject(@"TTS_TEXT_BUFFER_EMPTY",
                       [NSString stringWithFormat:@"Text buffer is empty or not populated: %@", textInBufferId],
                       nil);
                return;
            }
            text.clear();
        } else {
            text.assign(textView.data, textView.bytes);
        }
    }

    // 3. Resolve output audio buffer
    if (audioOutIdStr.find("off_") != 0) {
        reject(@"TTS_AUDIO_OUT_KIND_MISMATCH",
               [NSString stringWithFormat:@"Expected offline audio buffer (off_*), got: %@", audioOutBufferId], nil);
        return;
    }
    int audioOutSampleRate = 0;
    int audioOutNumSamples = 0;
    std::string paErrCode;
    std::string paErrMsg;
    if (!pa_get_offline_metadata(audioOutIdStr, &audioOutSampleRate, &audioOutNumSamples, &paErrCode, &paErrMsg)) {
        reject(@"TTS_AUDIO_OUT_NOT_FOUND",
               [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioOutBufferId], nil);
        return;
    }
    if (audioOutNumSamples != 0) {
        reject(@"TTS_AUDIO_OUT_ALREADY_POPULATED",
               [NSString stringWithFormat:@"Audio output buffer is already populated: %@", audioOutBufferId], nil);
        return;
    }

    // 4. Sample rate strict check
    int32_t modelSampleRate = wrapper->getSampleRate();
    if (modelSampleRate > 0 && audioOutSampleRate != modelSampleRate) {
        reject(@"TTS_OUTPUT_SAMPLE_RATE_MISMATCH",
               [NSString stringWithFormat:@"audioOut.sampleRate (%d) != model sampleRate (%d). Allocate with getTtsSampleRate() or tts.getSampleRate().",
                audioOutSampleRate, modelSampleRate], nil);
        return;
    }

    @try {
        // 5. Parse generation options
        double sid = 0;
        double speed = 1.0;
        if (options != nil) {
            if (options[@"sid"] != nil) sid = [options[@"sid"] doubleValue];
            if (options[@"speed"] != nil) speed = [options[@"speed"] doubleValue];
        }

        using Kind = sherpaonnx::TtsModelKind;
        Kind kind = wrapper->getModelKind();

        if (NSDictionaryHasNumSteps(options)) {
            if (!TtsModelKindSupportsNumSteps(kind)) {
                reject(@"TTS_NUM_STEPS_UNSUPPORTED",
                       [NSString stringWithFormat:
                        @"numSteps is not supported for model type \"%@\". Supported: supertonic, zipvoice, pocket.",
                        TtsModelKindToNSString(kind)],
                       nil);
                return;
            }
            if (TtsModelKindRequiresVoiceCloneForNumSteps(kind) &&
                !NSDictionaryHasVoiceCloneBuffer(options)) {
                reject(@"TTS_NUM_STEPS_REQUIRES_VOICE_CLONE",
                       [NSString stringWithFormat:
                        @"numSteps for \"%@\" requires voiceClone.referenceAudio (referenceAudioBufferId).",
                        TtsModelKindToNSString(kind)],
                       nil);
                return;
            }
        }

        // 6. Handle voice cloning with OfflineAudioBuffer reference
        std::optional<sherpaonnx::VoiceCloneOptions> cloneOpt;
        if (NSDictionaryHasVoiceCloneBuffer(options)) {
            if (kind != Kind::kZipvoice && kind != Kind::kPocket) {
                reject(@"TTS_GENERATE_FAILED", @"Reference audio is only supported for Zipvoice and Pocket TTS.", nil);
                return;
            }
            NSString *refBufferIdNS = options[@"referenceAudioBufferId"];
            if (refBufferIdNS == nil || ![refBufferIdNS isKindOfClass:[NSString class]] || [refBufferIdNS length] == 0) {
                reject(@"TTS_REFERENCE_AUDIO_BUFFER_NOT_FOUND",
                       @"referenceAudioBufferId is required for voice cloning", nil);
                return;
            }
            std::string refBufferId = [refBufferIdNS UTF8String];
            if (refBufferId.find("off_") != 0) {
                reject(@"TTS_REFERENCE_AUDIO_BUFFER_KIND_MISMATCH",
                       [NSString stringWithFormat:@"Expected offline audio buffer for reference, got: %@", refBufferIdNS], nil);
                return;
            }
            PaOfflineSampleView refView;
            std::string refErrCode;
            std::string refErrMsg;
            if (!pa_acquire_offline_sample_view(refBufferId, -1, -1, &refView, &refErrCode, &refErrMsg)) {
                // Missing: TTS_REFERENCE_AUDIO_BUFFER_NOT_FOUND; a file changed in place keeps
                // its audio code.
                SoRejectIfFailed(so_offline_audio_view_error("TTS_REFERENCE_AUDIO_BUFFER_NOT_FOUND",
                                                             refBufferId, refErrCode, refErrMsg),
                                 reject);
                return;
            }
            if (refView.count == 0 || refView.data == nullptr) {
                reject(@"TTS_REFERENCE_AUDIO_BUFFER_NOT_FOUND",
                       [NSString stringWithFormat:@"Reference audio buffer is empty: %@", refBufferIdNS], nil);
                return;
            }
            const int32_t refSampleRate = refView.sampleRate;
            if (kind == Kind::kZipvoice) {
                NSString *rt = options[@"referenceText"];
                NSString *trimmed = rt != nil ? [rt stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] : @"";
                if ([trimmed length] == 0) {
                    reject(@"TTS_GENERATE_FAILED", @"Zipvoice voice cloning requires non-empty referenceText.", nil);
                    return;
                }
            }
            cloneOpt = VoiceCloneOptionsFromBuffer(
                options, refView.data, static_cast<int32_t>(refView.count), refSampleRate,
                kDefaultVoiceCloneNumSteps, refView.entry);
        } else if (kind == Kind::kPocket) {
            reject(@"TTS_GENERATE_FAILED", @"Pocket TTS requires reference audio for voice cloning. Pass voiceClone in options.", nil);
            return;
        } else {
            cloneOpt = GenerationExtraFromOptions(options);
        }

        NSString *operationId = nil;
        if (options != nil) {
            id opRaw = options[@"operationId"];
            if ([opRaw isKindOfClass:[NSString class]]) {
                NSString *trimmed = [(NSString *)opRaw stringByTrimmingCharactersInSet:
                                     [NSCharacterSet whitespaceAndNewlineCharacterSet]];
                if ([trimmed length] > 0) {
                    operationId = trimmed;
                }
            }
        }

        sherpaonnx::TtsWrapper::AudioResult result;
        result.sampleRate = 0;
        if (operationId != nil) {
            std::vector<float> collected;
            collected.reserve(16000);
            __weak SherpaOnnx *weakSelf = self;
            NSString *opIdCopy = [operationId copy];
            auto streamCb = [&collected, weakSelf, opIdCopy, isCancelled](
                                const float *chunk, int32_t n, float progress) -> int32_t {
                if (chunk != nullptr && n > 0) {
                    collected.insert(collected.end(), chunk, chunk + n);
                }
                float clamped = progress;
                if (clamped < 0.f) clamped = 0.f;
                if (clamped > 1.f) clamped = 1.f;
                dispatch_async(dispatch_get_main_queue(), ^{
                    SherpaOnnx *emitter = weakSelf;
                    if (!emitter) {
                        return;
                    }
                    [emitter sendEventWithName:@"ttsGenerateProgress"
                                          body:@{
                                              @"operationId": opIdCopy,
                                              @"progress": @(clamped),
                                          }];
                });
                // 0 tells the model to stop after this chunk.
                return isCancelled() ? 0 : 1;
            };
            // The chunks drive progress; the result is the model's complete audio, which
            // keeps the pauses between sentences and silence scaling the chunks lack.
            sherpaonnx::TtsWrapper::AudioResult finalAudio;
            finalAudio.sampleRate = 0;
            bool ok = false;
            if (cloneOpt.has_value()) {
                ok = wrapper->generateStream(
                    text,
                    static_cast<int32_t>(sid),
                    static_cast<float>(speed),
                    streamCb,
                    cloneOpt,
                    &finalAudio);
            } else {
                ok = wrapper->generateStream(
                    text,
                    static_cast<int32_t>(sid),
                    static_cast<float>(speed),
                    streamCb,
                    &finalAudio);
            }
            if (ok && !finalAudio.samples.empty() && finalAudio.sampleRate > 0) {
                result = std::move(finalAudio);
            } else {
                if (isCancelled()) {
                    reject(kTtsCancelledCode, @"TTS synthesis was cancelled", nil);
                    return;
                }
                if (!ok || collected.empty()) {
                    RejectTtsGenerateError(reject, finalAudio, wrapper->executionProvider());
                    return;
                }
                result.samples = std::move(collected);
                result.sampleRate = wrapper->getSampleRate();
            }
        } else {
            result = wrapper->generate(
                text,
                static_cast<int32_t>(sid),
                static_cast<float>(speed),
                cloneOpt
            );
        }

        // A cancelled run may still return the chunks made before it stopped: drop them.
        if (isCancelled()) {
            reject(kTtsCancelledCode, @"TTS synthesis was cancelled", nil);
            return;
        }
        if (result.samples.empty() || result.sampleRate == 0) {
            RejectTtsGenerateError(reject, result, wrapper->executionProvider());
            return;
        }

        // 7. Adopt samples into the output buffer (move)
        {
            std::string adoptErrCode;
            std::string adoptErrMsg;
            if (!pa_adopt_offline_samples_if_empty(audioOutIdStr, std::move(result.samples), &adoptErrCode, &adoptErrMsg)) {
                reject(@"TTS_AUDIO_OUT_ALREADY_POPULATED",
                       [NSString stringWithFormat:@"Audio output buffer was populated concurrently: %@", audioOutBufferId], nil);
                return;
            }
        }

        // Upgrade to mmap if it exceeds the threshold
        pa_upgradeToMmapIfNeeded(audioOutIdStr);

        resolve([NSNull null]);
    } @catch (NSException *exception) {
        NSString *reason = exception.reason ?: @"";
        NSString *reasonLower = [reason lowercaseString];
        if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
            reject(kOfflineOomCode, kOfflineTtsOomMessage, nil);
            return;
        }
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS synthesis: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_GENERATE_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *reason = @"unexpected native error" ?: @"";
        NSString *reasonLower = [reason lowercaseString];
        if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
            reject(kOfflineOomCode, kOfflineTtsOomMessage, nil);
            return;
        }
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS synthesis: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_GENERATE_FAILED", errorMsg, nil);
    }
}

@end
