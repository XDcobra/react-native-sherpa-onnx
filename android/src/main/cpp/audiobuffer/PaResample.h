#pragma once

/**
 * Sample-rate conversion for pipeline AudioBuffers (mono float).
 *
 * With FFmpeg (`HAVE_FFMPEG`): libswresample, band-limited (windowed-sinc
 * polyphase filter), so content above the new Nyquist frequency is filtered
 * out instead of folding back as aliasing. Without FFmpeg: linear
 * interpolation (no anti-alias filter).
 */

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

/** True when the band-limited resampler is compiled in. */
bool pa_resampler_is_band_limited();

/**
 * Resamples `count` mono frames from `inRate` to `outRate` in one call.
 * The output has exactly `llround(count * outRate / inRate)` frames, aligned
 * with the input (frame 0 of both is the same instant).
 */
bool pa_resample_mono(const float *in, size_t count, int inRate, int outRate,
                      std::vector<float> *out, std::string *errorMessage);

/** Receives resampled interleaved frames in order; false stops the resampling. */
using PaResampleSink = std::function<bool(const float *interleaved, size_t frames)>;

/**
 * Streams `count` interleaved `channels`-channel frames from `inRate` to
 * `outRate` into `sink` in blocks (never the whole output in memory), the
 * channels filtered independently, aligned like `pa_resample_mono`. The blocks
 * add up to exactly `outFrames` frames (`outFrames < 0`: `llround(count *
 * outRate / inRate)`), padded with silence or trimmed at the end. Returns
 * false on an error or when `sink` returns false.
 */
bool pa_resample_stream(const float *in, size_t count, int channels, int inRate, int outRate,
                        int64_t outFrames, const PaResampleSink &sink,
                        std::string *errorMessage);

/**
 * Creates a new offline buffer from frames `[startFrame, endFrame)` of an
 * offline buffer (`endFrame < 0`: to the end), at `targetRate`
 * (`<= 0`: the source rate). A frame is `channelCount` interleaved floats;
 * the copy keeps the source's channel count. The source is read in place.
 * Fails with `AUDIO_BUFFER_NOT_FOUND`, or `AUDIO_INVALID_ARGUMENT` for an
 * empty range or a multi-channel source that needs resampling.
 */
bool pa_create_offline_from_offline_range(const std::string &sourceId,
                                          int64_t startFrame, int64_t endFrame,
                                          int targetRate, std::string *bufferIdOut,
                                          std::string *errorCode,
                                          std::string *errorMessage);

/** Same as `pa_create_offline_from_samples`, resampled to `targetRate` first. */
bool pa_create_offline_from_samples_resampled(const float *samples, size_t count,
                                              int sampleRate, int targetRate,
                                              std::string *json,
                                              std::string *errorCode,
                                              std::string *errorMessage);
