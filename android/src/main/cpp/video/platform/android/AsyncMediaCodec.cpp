#ifdef __ANDROID__

#include "platform/android/AsyncMediaCodec.h"

#include "VideoLog.h"

namespace sherpa_onnx {
namespace video {

namespace {

void OnInput(AMediaCodec*, void* userdata, int32_t index) {
  static_cast<CodecCallbackQueue*>(userdata)->OnInput(index);
}

void OnOutput(AMediaCodec*, void* userdata, int32_t index, AMediaCodecBufferInfo* info) {
  static_cast<CodecCallbackQueue*>(userdata)->OnOutput(
      index, info != nullptr ? info->presentationTimeUs : 0,
      info != nullptr ? info->flags : 0, info != nullptr ? info->size : 0);
}

void OnFormat(AMediaCodec*, void* userdata, AMediaFormat*) {
  // The format is read on the client's thread (`AMediaCodec_getOutputFormat`
  // is a round trip to this very thread).
  static_cast<CodecCallbackQueue*>(userdata)->OnFormatChanged();
}

void OnError(AMediaCodec*, void* userdata, media_status_t error, int32_t actionCode,
             const char* detail) {
  bool fatal = true;
  if (__builtin_available(android 28, *)) {
    fatal = !AMediaCodecActionCode_isRecoverable(actionCode) &&
            !AMediaCodecActionCode_isTransient(actionCode);
  }
  VIDEO_LOGW("video.codec async error %d action %d%s (%s)", static_cast<int>(error),
             static_cast<int>(actionCode), fatal ? " fatal" : "", detail != nullptr ? detail : "");
  static_cast<CodecCallbackQueue*>(userdata)->OnError(static_cast<int32_t>(error), fatal);
}

}  // namespace

bool InstallCodecCallbacks(AMediaCodec* codec, CodecCallbackQueue* queue) {
  if (codec == nullptr || queue == nullptr) return false;
  if (__builtin_available(android 28, *)) {
    AMediaCodecOnAsyncNotifyCallback cb{};
    cb.onAsyncInputAvailable = OnInput;
    cb.onAsyncOutputAvailable = OnOutput;
    cb.onAsyncFormatChanged = OnFormat;
    cb.onAsyncError = OnError;
    return AMediaCodec_setAsyncNotifyCallback(codec, cb, queue) == AMEDIA_OK;
  }
  return false;
}

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
