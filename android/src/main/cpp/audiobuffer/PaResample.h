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

/**
 * Moves a finalized live buffer into a new offline buffer at `targetRate`
 * (`<= 0`: the live rate). The one implementation behind `fullIfSpooled`
 * conversions and transfers on both platforms.
 *
 * The recording is read in place (the spool is mapped, else the ring is
 * snapshotted) and the new buffer is built before anything is changed. Only on
 * success the live id is invalidated and its storage freed; on failure the
 * live buffer is untouched and still valid. At the live rate a spool over the
 * file threshold is adopted (mapped, not copied); the file goes away with the
 * offline buffer only when it is a temporary spool, a caller's path is kept.
 * A caller's file that is mapped stays registered by (device, inode) until the buffer is
 * released (PaFileIdentity.h): the SDK unlinks it before it truncates the same path, and a
 * read of the buffer fails with `AUDIO_BUFFER_SOURCE_MODIFIED` once the file was changed in place.
 * Fewer frames than one at the new rate give an empty buffer, not an error.
 *
 * Errors: `AUDIO_BUFFER_NOT_FOUND`, `AUDIO_BUFFER_INVALIDATED`,
 * `AUDIO_INVALID_ARGUMENT` (multi-channel source that needs resampling),
 * `AUDIO_TRANSFER_INVALID_STATE` (not finalized), `AUDIO_TRANSFER_CURSORS_ACTIVE`,
 * `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` (spool file missing, unreadable, or incomplete: a write
 * to it failed or its size is not the counted samples), `AUDIO_INTERNAL_ERROR`.
 * A second move that loses the race to the first reports `AUDIO_BUFFER_INVALIDATED`.
 * After the commit the entry refuses new cursors; its storage is freed here only when this
 * call holds the last reference, else by the last holder's destructor.
 */
bool pa_move_live_to_offline_resampled(const std::string &liveBufferId, int targetRate,
                                       std::string *offlineBufferIdOut,
                                       std::string *errorCode, std::string *errorMessage);

/** Same as `pa_create_offline_from_samples`, resampled to `targetRate` first. */
bool pa_create_offline_from_samples_resampled(const float *samples, size_t count,
                                              int sampleRate, int targetRate,
                                              std::string *json,
                                              std::string *errorCode,
                                              std::string *errorMessage);
