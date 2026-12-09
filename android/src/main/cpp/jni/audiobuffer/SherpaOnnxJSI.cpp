#include "SherpaOnnxJSI.h"

#include "AudioRegistry.h"
#include "PaResample.h"
#include "peaks/PeaksStore.h"
#include "../audio/AudioVisualization.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace facebook;

namespace {

// Throws a JS Error carrying the error code as a `code` property, matching
// what promise rejections from the native modules expose. The message is
// "CODE: message" so logs stay readable.
[[noreturn]] void throwCoded(jsi::Runtime &rt, const std::string &errorCode,
                             const std::string &message) {
  const std::string code = errorCode.empty() ? "AUDIO_INTERNAL_ERROR" : errorCode;
  const std::string text = message.empty() ? code : code + ": " + message;
  jsi::Value ctor = rt.global().getProperty(rt, "Error");
  if (ctor.isObject() && ctor.asObject(rt).isFunction(rt)) {
    jsi::Value err = ctor.asObject(rt).asFunction(rt).callAsConstructor(
        rt, jsi::String::createFromUtf8(rt, text));
    if (err.isObject()) {
      err.asObject(rt).setProperty(rt, "code", jsi::String::createFromUtf8(rt, code));
      throw jsi::JSError(rt, std::move(err));
    }
  }
  throw jsi::JSError(rt, text);
}

std::string requireStringArg(jsi::Runtime &rt, const jsi::Value *args,
                             size_t index, const char *name) {
  if (!args[index].isString()) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", std::string("Expected string for ") + name);
  }
  return args[index].asString(rt).utf8(rt);
}

int requireIntArg(jsi::Runtime &rt, const jsi::Value *args, size_t index,
                  const char *name) {
  if (!args[index].isNumber()) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", std::string("Expected number for ") + name);
  }
  return static_cast<int>(args[index].asNumber());
}

jsi::ArrayBuffer requireArrayBufferArg(jsi::Runtime &rt, const jsi::Value *args,
                                       size_t index, const char *name) {
  if (!args[index].isObject()) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", std::string("Expected ArrayBuffer for ") + name);
  }

  auto obj = args[index].asObject(rt);
  if (!obj.isArrayBuffer(rt)) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", std::string("Expected ArrayBuffer for ") + name);
  }

  return obj.getArrayBuffer(rt);
}

std::vector<float> copyArrayBufferToFloatVector(jsi::Runtime &rt,
                                                 const jsi::ArrayBuffer &buffer) {
  const size_t byte_len = buffer.size(rt);
  if ((byte_len % sizeof(float)) != 0) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "ArrayBuffer byte length must be a multiple of 4 bytes");
  }

  const size_t sample_count = byte_len / sizeof(float);
  std::vector<float> out(sample_count);
  if (sample_count > 0) {
    std::memcpy(out.data(), buffer.data(rt), byte_len);
  }
  return out;
}


// Returns `buf` as an ArrayBuffer and tells the runtime how much native memory
// it holds. Without this a slice looks tiny to the garbage collector, so
// dropped slices pile up (hundreds of MB in a render loop) before any
// collection runs.
jsi::Value arrayBufferWithPressure(jsi::Runtime &rt,
                                   std::shared_ptr<sherpa::OwnedBuffer> buf,
                                   size_t bytes) {
  jsi::ArrayBuffer ab(rt, std::move(buf));
  if (bytes > 0) {
    ab.setExternalMemoryPressure(rt, bytes);
  }
  return jsi::Value(std::move(ab));
}

jsi::Value jsiGetOfflineSamples(jsi::Runtime &rt, const jsi::Value &,
                                const jsi::Value *args, size_t count) {
  if (count < 3) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "getOfflineBufferSamples requires 3 arguments");
  }

  const std::string buffer_id = requireStringArg(rt, args, 0, "bufferId");
  const int start_frame = requireIntArg(rt, args, 1, "startFrame");
  const int frame_count = requireIntArg(rt, args, 2, "frameCount");

  // Frames, not samples: a frame is `channelCount` interleaved floats, so the
  // result holds `frameCount * channelCount` floats (fewer near the end).
  if (start_frame < 0 || frame_count < 0) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "startFrame/frameCount must be >= 0");
  }
  int channels = 1;
  std::string error_code;
  std::string error_message;
  if (!pa_get_offline_channel_count(buffer_id, &channels, &error_code, &error_message)) {
    throwCoded(rt, error_code, error_message);
  }
  const size_t dest_floats = static_cast<size_t>(frame_count) * static_cast<size_t>(channels);
  auto out = std::make_shared<sherpa::OwnedBuffer>(dest_floats * sizeof(float));
  float dummy = 0.f;
  float *dest = (dest_floats > 0 && out->size() > 0) ? reinterpret_cast<float *>(out->data())
                                                     : &dummy;
  int64_t copied = 0;
  const bool ok = pa_copy_offline_frames(buffer_id, start_frame, dest,
                                         static_cast<int64_t>(dest_floats), &copied,
                                         &error_code, &error_message);
  if (!ok) {
    throwCoded(rt, error_code, error_message);
  }
  const size_t allocated = out->size();
  out->resize(static_cast<size_t>(copied) * static_cast<size_t>(channels) * sizeof(float));
  return arrayBufferWithPressure(rt, std::move(out), allocated);
}

jsi::Value jsiGetLiveSamples(jsi::Runtime &rt, const jsi::Value &,
                             const jsi::Value *args, size_t count) {
  if (count < 3) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "getLiveBufferSamples requires 3 arguments");
  }

  const std::string buffer_id = requireStringArg(rt, args, 0, "bufferId");
  const int start_frame = requireIntArg(rt, args, 1, "startFrame");
  const int frame_count = requireIntArg(rt, args, 2, "frameCount");

  // Live buffers are mono: a frame is one sample.
  auto out = std::make_shared<sherpa::OwnedBuffer>(
      frame_count > 0 ? static_cast<size_t>(frame_count) * sizeof(float) : 0);
  float dummy = 0.f;
  float *dest =
      (frame_count > 0 && out->size() > 0) ? reinterpret_cast<float *>(out->data()) : &dummy;
  int copied = 0;
  std::string error_code;
  std::string error_message;
  const bool ok = pa_copy_live_samples_slice(buffer_id, start_frame, frame_count, dest,
                                             frame_count, &copied, &error_code, &error_message);
  if (!ok) {
    throwCoded(rt, error_code, error_message);
  }
  const size_t allocated = out->size();
  out->resize(static_cast<size_t>(copied) * sizeof(float));
  return arrayBufferWithPressure(rt, std::move(out), allocated);
}

jsi::Value jsiCreateOfflineFromSamples(jsi::Runtime &rt, const jsi::Value &,
                                       const jsi::Value *args, size_t count) {
  if (count < 3) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "createOfflineFromSamples requires 3 or 4 arguments");
  }

  const auto array_buffer =
      requireArrayBufferArg(rt, args, 0, "samples ArrayBuffer");
  const int sample_rate = requireIntArg(rt, args, 1, "sampleRate");
  const int channel_count = requireIntArg(rt, args, 2, "channelCount");

  // Optional 4th argument: target rate (0 / absent = keep). Mono only when resampling.
  const int target_rate =
      count >= 4 && args[3].isNumber() ? static_cast<int>(args[3].asNumber()) : 0;

  auto samples = copyArrayBufferToFloatVector(rt, array_buffer);

  std::string json;
  std::string error_code;
  std::string error_message;
  bool ok = false;
  if (target_rate > 0 && target_rate != sample_rate) {
    if (channel_count != 1) {
      throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "resampling requires mono (channelCount=1)");
    }
    ok = pa_create_offline_from_samples_resampled(
        samples.data(), samples.size(), sample_rate, target_rate, &json,
        &error_code, &error_message);
  } else {
    ok = pa_create_offline_from_samples(samples.data(), samples.size(),
                                        sample_rate, channel_count, &json,
                                        &error_code, &error_message);
  }
  if (!ok) {
    throwCoded(rt, error_code, error_message);
  }

  return jsi::String::createFromUtf8(rt, json);
}

jsi::Value jsiAppendSamplesToLive(jsi::Runtime &rt, const jsi::Value &,
                                  const jsi::Value *args, size_t count) {
  if (count < 3) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "appendSamplesToLive requires 3 arguments");
  }

  const std::string buffer_id = requireStringArg(rt, args, 0, "liveBufferId");
  const auto array_buffer =
      requireArrayBufferArg(rt, args, 1, "samples ArrayBuffer");
  const int sample_rate = requireIntArg(rt, args, 2, "sampleRate");

  auto samples = copyArrayBufferToFloatVector(rt, array_buffer);

  std::string error_code;
  std::string error_message;
  const bool ok = pa_append_samples_to_live(
      buffer_id, samples.data(), samples.size(), sample_rate, &error_code,
      &error_message);
  if (!ok) {
    throwCoded(rt, error_code, error_message);
  }

  return jsi::Value::undefined();
}

jsi::Value jsiTakeVisualizationFrames(jsi::Runtime &rt, const jsi::Value &,
                                      const jsi::Value *args, size_t count) {
  if (count < 1) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "takeVisualizationFrames requires 1 argument");
  }

  const std::string transfer_id = requireStringArg(rt, args, 0, "transferId");

  std::vector<float> frames;
  if (!sherpa::takeVisualizationFramesTransfer(transfer_id, &frames)) {
    throwCoded(rt, "AUDIO_VISUALIZATION_TRANSFER_NOT_FOUND", "Visualization frame transfer not found or already consumed");
  }

  auto out =
      std::make_shared<sherpa::OwnedBuffer>(frames.size() * sizeof(float));
  if (!frames.empty()) {
    std::memcpy(out->data(), frames.data(), frames.size() * sizeof(float));
  }
  const size_t bytes = out->size();
  return arrayBufferWithPressure(rt, std::move(out), bytes);
}

// Copies whole frames of an offline buffer straight into a caller-owned
// ArrayBuffer (the memory of a Float32Array): no allocation, so a render loop
// can reuse one array. `destFloats` is the room in `dest` (floats); a frame is
// `channelCount` interleaved floats and at most `destFloats / channelCount`
// frames are copied. Returns the frames copied.
jsi::Value jsiCopyOfflineSamplesInto(jsi::Runtime &rt, const jsi::Value &,
                                     const jsi::Value *args, size_t count) {
  if (count < 5) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "copyOfflineBufferSamplesInto requires 5 arguments");
  }
  const std::string buffer_id = requireStringArg(rt, args, 0, "bufferId");
  const int start_frame = requireIntArg(rt, args, 1, "startFrame");
  jsi::ArrayBuffer dest = requireArrayBufferArg(rt, args, 2, "dest");
  const int byte_offset = requireIntArg(rt, args, 3, "byteOffset");
  const int dest_floats = requireIntArg(rt, args, 4, "destFloats");
  const size_t dest_size = dest.size(rt);
  if (byte_offset < 0 || dest_floats < 0 ||
      (static_cast<size_t>(byte_offset) % sizeof(float)) != 0 ||
      static_cast<size_t>(byte_offset) +
              static_cast<size_t>(dest_floats) * sizeof(float) >
          dest_size) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "copyOfflineBufferSamplesInto: dest range is outside the ArrayBuffer");
  }
  if (dest_floats == 0) {
    return jsi::Value(0);
  }
  float *out = reinterpret_cast<float *>(dest.data(rt) + byte_offset);
  int64_t copied = 0;
  std::string error_code;
  std::string error_message;
  if (!pa_copy_offline_frames(buffer_id, start_frame, out, dest_floats, &copied, &error_code,
                              &error_message)) {
    throwCoded(rt, error_code, error_message);
  }
  return jsi::Value(static_cast<double>(copied));
}

// Audio peaks (E11): copies buckets of a native peaks result straight into a
// caller-owned ArrayBuffer (the memory of a Float32Array), `channels * 2`
// floats per bucket: min, max per channel. `mergeBuckets` > 1 gives a coarser
// zoom level. Returns the buckets written.
jsi::Value jsiCopyAudioPeaksInto(jsi::Runtime &rt, const jsi::Value &,
                                 const jsi::Value *args, size_t count) {
  if (count < 6) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "copyAudioPeaksInto requires 6 arguments");
  }
  const std::string peaks_id = requireStringArg(rt, args, 0, "peaksId");
  const int from_bucket = requireIntArg(rt, args, 1, "fromBucket");
  jsi::ArrayBuffer dest = requireArrayBufferArg(rt, args, 2, "dest");
  const int byte_offset = requireIntArg(rt, args, 3, "byteOffset");
  const int bucket_count = requireIntArg(rt, args, 4, "bucketCount");
  const int merge = requireIntArg(rt, args, 5, "mergeBuckets");
  const auto data = sherpa_onnx::video::peaks::PeaksStore::Instance().Get(peaks_id);
  if (!data) {
    throwCoded(rt, "AUDIO_PEAKS_NOT_FOUND", "Peaks " + peaks_id + " were released or never existed");
  }
  const size_t dest_size = dest.size(rt);
  if (byte_offset < 0 || (static_cast<size_t>(byte_offset) % sizeof(float)) != 0 ||
      static_cast<size_t>(byte_offset) > dest_size) {
    throwCoded(rt, "AUDIO_INVALID_ARGUMENT", "copyAudioPeaksInto: byteOffset is outside the ArrayBuffer");
  }
  const size_t dest_floats = (dest_size - static_cast<size_t>(byte_offset)) / sizeof(float);
  if (bucket_count == 0) {
    return jsi::Value(0);
  }
  float dummy = 0.f;
  float *out = dest_floats > 0 ? reinterpret_cast<float *>(dest.data(rt) + byte_offset) : &dummy;
  std::string error_code;
  std::string error_message;
  const int64_t copied = sherpa_onnx::video::peaks::CopyPeaksInto(
      *data, from_bucket, bucket_count, merge, out, dest_floats, &error_code, &error_message);
  if (copied < 0) {
    throwCoded(rt, error_code, error_message);
  }
  return jsi::Value(static_cast<double>(copied));
}

}  // namespace

namespace sherpa {

void installJSIBindings(jsi::Runtime &rt) {
  auto obj = jsi::Object(rt);

  obj.setProperty(
      rt, "getOfflineBufferSamples",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "getOfflineBufferSamples"), 3,
          jsiGetOfflineSamples));

  obj.setProperty(
      rt, "copyOfflineBufferSamplesInto",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "copyOfflineBufferSamplesInto"), 5,
          jsiCopyOfflineSamplesInto));

  obj.setProperty(
      rt, "createOfflineFromSamples",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "createOfflineFromSamples"), 3,
          jsiCreateOfflineFromSamples));

  obj.setProperty(
      rt, "getLiveBufferSamples",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "getLiveBufferSamples"), 3,
          jsiGetLiveSamples));

  obj.setProperty(
      rt, "appendSamplesToLive",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "appendSamplesToLive"), 3,
          jsiAppendSamplesToLive));

  obj.setProperty(
      rt, "takeVisualizationFrames",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "takeVisualizationFrames"), 1,
          jsiTakeVisualizationFrames));

  obj.setProperty(
      rt, "copyAudioPeaksInto",
      jsi::Function::createFromHostFunction(
          rt, jsi::PropNameID::forAscii(rt, "copyAudioPeaksInto"), 6,
          jsiCopyAudioPeaksInto));

  rt.global().setProperty(rt, "__SherpaOnnxJSI", std::move(obj));
}

}  // namespace sherpa
