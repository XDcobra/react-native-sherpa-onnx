#include "PaResample.h"

#include "AudioRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#endif

namespace {

constexpr size_t kChunkFrames = 64 * 1024;

int64_t OutFrames(size_t count, int inRate, int outRate) {
  return static_cast<int64_t>(std::llround(static_cast<double>(count) * outRate /
                                           static_cast<double>(inRate)));
}

#ifdef HAVE_FFMPEG
/** Mono float swr with the output aligned to the input; caller frees. */
SwrContext *OpenSwr(int inRate, int outRate, std::string *errorMessage) {
  SwrContext *swr = nullptr;
  AVChannelLayout mono;
  av_channel_layout_default(&mono, 1);
  const int r = swr_alloc_set_opts2(&swr, &mono, AV_SAMPLE_FMT_FLT, outRate, &mono,
                                    AV_SAMPLE_FMT_FLT, inRate, 0, nullptr);
  av_channel_layout_uninit(&mono);
  if (r < 0 || swr == nullptr || swr_init(swr) < 0) {
    if (swr) swr_free(&swr);
    if (errorMessage) *errorMessage = "swr init failed";
    return nullptr;
  }
  return swr;
}

/**
 * Streams `count` frames through `swr` in chunks into `out`, then trims or
 * pads to the exact length. libswresample buffers about half its filter and
 * releases it on flush, so frame 0 of the output lines up with frame 0 of the
 * input.
 */
bool ResampleStream(SwrContext *swr, const float *in, size_t count, int inRate,
                    int outRate, std::vector<float> *out, std::string *errorMessage) {
  const int64_t want = OutFrames(count, inRate, outRate);
  out->clear();
  out->reserve(static_cast<size_t>(want) + 64);
  std::vector<float> buf;
  size_t pos = 0;
  for (;;) {
    const bool flushing = pos >= count;
    const size_t n = flushing ? 0 : std::min(kChunkFrames, count - pos);
    const int maxOut = std::max(swr_get_out_samples(swr, static_cast<int>(n)), 1);
    buf.resize(static_cast<size_t>(maxOut));
    uint8_t *o = reinterpret_cast<uint8_t *>(buf.data());
    const uint8_t *i = flushing ? nullptr : reinterpret_cast<const uint8_t *>(in + pos);
    const int got = swr_convert(swr, &o, maxOut, flushing ? nullptr : &i, static_cast<int>(n));
    if (got < 0) {
      if (errorMessage) *errorMessage = "swr_convert failed";
      return false;
    }
    out->insert(out->end(), buf.begin(), buf.begin() + got);
    pos += n;
    if (flushing && got == 0) {
      break;
    }
  }
  out->resize(static_cast<size_t>(want), 0.f);
  return true;
}
#endif

std::vector<float> ResampleLinear(const float *input, size_t inputSize, int inputRate,
                                  int outputRate) {
  const size_t outputSize = static_cast<size_t>(OutFrames(inputSize, inputRate, outputRate));
  std::vector<float> out(outputSize);
  const double ratio = static_cast<double>(inputRate) / outputRate;
  for (size_t i = 0; i < outputSize; i++) {
    const double src = i * ratio;
    const size_t left = std::min(static_cast<size_t>(src), inputSize - 1);
    const size_t right = std::min(left + 1, inputSize - 1);
    const float frac = static_cast<float>(src - static_cast<double>(left));
    out[i] = input[left] + (input[right] - input[left]) * frac;
  }
  return out;
}

void SetError(std::string *code, std::string *message, const char *c, const std::string &m) {
  if (code) *code = c;
  if (message) *message = m;
}

bool Register(std::vector<float> &samples, int rate, std::string *bufferIdOut,
              std::string *errorCode, std::string *errorMessage) {
  const std::string bufferId = pa_generate_id("off");
  auto entry = pa_create_entry_with_threshold(bufferId, rate, 1, samples);
  if (!entry) {
    SetError(errorCode, errorMessage, "AUDIO_INTERNAL_ERROR",
             "Failed to create offline audio entry");
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    g_pa_offline[bufferId] = entry;
  }
  if (bufferIdOut) *bufferIdOut = bufferId;
  return true;
}

}  // namespace

bool pa_resampler_is_band_limited() {
#ifdef HAVE_FFMPEG
  return true;
#else
  return false;
#endif
}

bool pa_resample_mono(const float *in, size_t count, int inRate, int outRate,
                      std::vector<float> *out, std::string *errorMessage) {
  if (out == nullptr || inRate <= 0 || outRate <= 0 || (count > 0 && in == nullptr)) {
    if (errorMessage) *errorMessage = "invalid resample arguments";
    return false;
  }
  if (count == 0) {
    out->clear();
    return true;
  }
  if (inRate == outRate) {
    out->assign(in, in + count);
    return true;
  }
#ifdef HAVE_FFMPEG
  SwrContext *swr = OpenSwr(inRate, outRate, errorMessage);
  if (swr == nullptr) {
    return false;
  }
  const bool ok = ResampleStream(swr, in, count, inRate, outRate, out, errorMessage);
  swr_free(&swr);
  return ok;
#else
  *out = ResampleLinear(in, count, inRate, outRate);
  return true;
#endif
}

bool pa_create_offline_from_offline_range(const std::string &sourceId,
                                          int64_t startFrame, int64_t endFrame,
                                          int targetRate, std::string *bufferIdOut,
                                          std::string *errorCode,
                                          std::string *errorMessage) {
  PaOfflineSampleView view;
  std::string code;
  std::string message;
  if (!pa_acquire_offline_sample_view(sourceId, -1, -1, &view, &code, &message)) {
    SetError(errorCode, errorMessage, code.empty() ? "AUDIO_BUFFER_NOT_FOUND" : code.c_str(),
             message.empty() ? "Offline buffer not found" : message);
    return false;
  }
  const int64_t total = static_cast<int64_t>(view.count);
  const int64_t start = std::clamp<int64_t>(startFrame < 0 ? 0 : startFrame, 0, total);
  const int64_t end = std::clamp<int64_t>(endFrame < 0 ? total : endFrame, 0, total);
  if (end <= start || view.data == nullptr) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT",
             "range lies outside the source audio");
    return false;
  }
  const int srcRate = view.sampleRate;
  const int rate = targetRate > 0 ? targetRate : srcRate;
  if (rate != srcRate && view.entry->channelCount != 1) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT",
             "Resampling requires mono (channelCount=1)");
    return false;
  }
  const float *in = view.data + start;
  const size_t count = static_cast<size_t>(end - start);
  std::vector<float> out;
  if (rate == srcRate) {
    out.assign(in, in + count);
  } else if (!pa_resample_mono(in, count, srcRate, rate, &out, &message)) {
    SetError(errorCode, errorMessage, "AUDIO_INTERNAL_ERROR", message);
    return false;
  }
  if (out.empty()) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT", "range is too short");
    return false;
  }
  return Register(out, rate, bufferIdOut, errorCode, errorMessage);
}

bool pa_create_offline_from_samples_resampled(const float *samples, size_t count,
                                              int sampleRate, int targetRate,
                                              std::string *json,
                                              std::string *errorCode,
                                              std::string *errorMessage) {
  if (samples == nullptr || count == 0 || sampleRate <= 0) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT",
             "Invalid audio samples or format");
    return false;
  }
  const int rate = targetRate > 0 ? targetRate : sampleRate;
  if (rate == sampleRate) {
    return pa_create_offline_from_samples(samples, count, sampleRate, 1, json, errorCode,
                                          errorMessage);
  }
  std::vector<float> out;
  std::string message;
  if (!pa_resample_mono(samples, count, sampleRate, rate, &out, &message)) {
    SetError(errorCode, errorMessage, "AUDIO_INTERNAL_ERROR", message);
    return false;
  }
  if (out.empty()) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT", "too few samples to resample");
    return false;
  }
  std::string bufferId;
  if (!Register(out, rate, &bufferId, errorCode, errorMessage)) {
    return false;
  }
  if (json) {
    auto entry = pa_get_offline_entry(bufferId);
    *json = std::string("{\"bufferId\":\"") + bufferId +
            "\",\"kind\":\"offlinePcmBuffer\",\"state\":\"immutable\",\"sampleRate\":" +
            std::to_string(rate) + ",\"channelCount\":1,\"numSamples\":" +
            std::to_string(entry ? entry->numSamples() : 0) + ",\"durationMs\":" +
            std::to_string(entry ? entry->durationMs() : 0.0) + "}";
  }
  return true;
}
