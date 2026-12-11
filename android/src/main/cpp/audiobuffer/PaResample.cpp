#include "PaResample.h"

#include "AudioRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <sys/stat.h>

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
/** Interleaved float swr with the output aligned to the input; caller frees. */
SwrContext *OpenSwr(int channels, int inRate, int outRate, std::string *errorMessage) {
  SwrContext *swr = nullptr;
  AVChannelLayout layout;
  av_channel_layout_default(&layout, channels);
  const int r = swr_alloc_set_opts2(&swr, &layout, AV_SAMPLE_FMT_FLT, outRate, &layout,
                                    AV_SAMPLE_FMT_FLT, inRate, 0, nullptr);
  av_channel_layout_uninit(&layout);
  if (r < 0 || swr == nullptr || swr_init(swr) < 0) {
    if (swr) swr_free(&swr);
    if (errorMessage) *errorMessage = "swr init failed";
    return nullptr;
  }
  return swr;
}

/**
 * Streams `count` interleaved frames through `swr` in chunks into `sink`,
 * trimmed or padded with silence to exactly `want` frames. libswresample
 * buffers about half its filter and releases it on flush, so frame 0 of the
 * output lines up with frame 0 of the input.
 */
bool ResampleStream(SwrContext *swr, const float *in, size_t count, int channels,
                    int64_t want, const PaResampleSink &sink, std::string *errorMessage) {
  int64_t emitted = 0;
  auto emit = [&](const float *data, int64_t n) {
    n = std::min(n, want - emitted);
    if (n <= 0) return true;
    emitted += n;
    if (sink(data, static_cast<size_t>(n))) return true;
    if (errorMessage) *errorMessage = "resample sink refused the samples";
    return false;
  };
  const size_t ch = static_cast<size_t>(channels);
  std::vector<float> buf;
  size_t pos = 0;
  for (;;) {
    const bool flushing = pos >= count;
    const size_t n = flushing ? 0 : std::min(kChunkFrames, count - pos);
    const int maxOut = std::max(swr_get_out_samples(swr, static_cast<int>(n)), 1);
    buf.resize(static_cast<size_t>(maxOut) * ch);
    uint8_t *o = reinterpret_cast<uint8_t *>(buf.data());
    const uint8_t *i = flushing ? nullptr : reinterpret_cast<const uint8_t *>(in + pos * ch);
    const int got = swr_convert(swr, &o, maxOut, flushing ? nullptr : &i, static_cast<int>(n));
    if (got < 0) {
      if (errorMessage) *errorMessage = "swr_convert failed";
      return false;
    }
    if (got > 0 && !emit(buf.data(), got)) return false;
    pos += n;
    if (flushing && got == 0) {
      break;
    }
  }
  if (emitted < want) {
    std::vector<float> zeros(std::min<size_t>(kChunkFrames, static_cast<size_t>(want - emitted)) *
                                 ch,
                             0.f);
    while (emitted < want) {
      if (!emit(zeros.data(), static_cast<int64_t>(zeros.size() / ch))) return false;
    }
  }
  return true;
}
#else
/** The linear fallback of `pa_resample_stream`: output frames computed block by block. */
bool ResampleLinearStream(const float *in, size_t count, int channels, int inRate, int outRate,
                          int64_t want, const PaResampleSink &sink, std::string *errorMessage) {
  const size_t ch = static_cast<size_t>(channels);
  const double ratio = static_cast<double>(inRate) / outRate;
  std::vector<float> block;
  for (int64_t pos = 0; pos < want;) {
    const size_t n = static_cast<size_t>(std::min<int64_t>(kChunkFrames, want - pos));
    block.resize(n * ch);
    for (size_t i = 0; i < n; i++) {
      const double src = static_cast<double>(pos + static_cast<int64_t>(i)) * ratio;
      const size_t left = std::min(static_cast<size_t>(src), count - 1);
      const size_t right = std::min(left + 1, count - 1);
      const float frac = static_cast<float>(src - static_cast<double>(left));
      for (size_t c = 0; c < ch; c++) {
        const float a = in[left * ch + c];
        const float b = in[right * ch + c];
        block[i * ch + c] = a + (b - a) * frac;
      }
    }
    if (!sink(block.data(), n)) {
      if (errorMessage) *errorMessage = "resample sink refused the samples";
      return false;
    }
    pos += static_cast<int64_t>(n);
  }
  return true;
}
#endif

void SetError(std::string *code, std::string *message, const char *c, const std::string &m) {
  if (code) *code = c;
  if (message) *message = m;
}

bool Register(std::vector<float> &samples, int rate, int channels, std::string *bufferIdOut,
              std::string *errorCode, std::string *errorMessage) {
  const std::string bufferId = pa_generate_id("off");
  auto entry = pa_create_entry_with_threshold(bufferId, rate, channels, samples);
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

bool pa_resample_stream(const float *in, size_t count, int channels, int inRate, int outRate,
                        int64_t outFrames, const PaResampleSink &sink,
                        std::string *errorMessage) {
  if (!sink || channels < 1 || inRate <= 0 || outRate <= 0 || (count > 0 && in == nullptr)) {
    if (errorMessage) *errorMessage = "invalid resample arguments";
    return false;
  }
  if (count == 0) {
    return true;
  }
  const int64_t want = outFrames >= 0 ? outFrames : OutFrames(count, inRate, outRate);
  if (inRate == outRate) {
    const size_t ch = static_cast<size_t>(channels);
    for (size_t pos = 0; pos < count; pos += kChunkFrames) {
      const size_t n = std::min(kChunkFrames, count - pos);
      if (!sink(in + pos * ch, n)) {
        if (errorMessage) *errorMessage = "resample sink refused the samples";
        return false;
      }
    }
    return true;
  }
#ifdef HAVE_FFMPEG
  SwrContext *swr = OpenSwr(channels, inRate, outRate, errorMessage);
  if (swr == nullptr) {
    return false;
  }
  const bool ok = ResampleStream(swr, in, count, channels, want, sink, errorMessage);
  swr_free(&swr);
  return ok;
#else
  return ResampleLinearStream(in, count, channels, inRate, outRate, want, sink, errorMessage);
#endif
}

bool pa_resample_mono(const float *in, size_t count, int inRate, int outRate,
                      std::vector<float> *out, std::string *errorMessage) {
  if (out == nullptr || inRate <= 0 || outRate <= 0 || (count > 0 && in == nullptr)) {
    if (errorMessage) *errorMessage = "invalid resample arguments";
    return false;
  }
  out->clear();
  if (count == 0) {
    return true;
  }
  out->reserve(static_cast<size_t>(OutFrames(count, inRate, outRate)) + 64);
  return pa_resample_stream(
      in, count, 1, inRate, outRate, -1,
      [out](const float *data, size_t frames) {
        out->insert(out->end(), data, data + frames);
        return true;
      },
      errorMessage);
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
  // The samples are interleaved: the range is in frames of `channels` floats each.
  const int channels = std::max(view.entry->channelCount, 1);
  const int64_t total = static_cast<int64_t>(view.count) / channels;
  const int64_t start = std::clamp<int64_t>(startFrame < 0 ? 0 : startFrame, 0, total);
  const int64_t end = std::clamp<int64_t>(endFrame < 0 ? total : endFrame, 0, total);
  if (end <= start || view.data == nullptr) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT",
             "range lies outside the source audio");
    return false;
  }
  if (targetRate < 0) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT", "targetSampleRateHz must be >= 0");
    return false;
  }
  const int srcRate = view.sampleRate;
  const int rate = targetRate > 0 ? targetRate : srcRate;
  if (rate != srcRate && channels != 1) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT",
             "a new sample rate needs a mono source (this one has " + std::to_string(channels) +
                 " channels); copy the range at the source rate or downmix first");
    return false;
  }
  const float *in = view.data + start * channels;
  const size_t count = static_cast<size_t>(end - start) * static_cast<size_t>(channels);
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
  return Register(out, rate, channels, bufferIdOut, errorCode, errorMessage);
}

bool pa_move_live_to_offline_resampled(const std::string &liveBufferId, int targetRate,
                                       std::string *offlineBufferIdOut,
                                       std::string *errorCode, std::string *errorMessage) {
  auto live = pa_get_live_entry(liveBufferId);
  if (!live) {
    if (pa_is_live_invalidated(liveBufferId)) {
      SetError(errorCode, errorMessage, "AUDIO_BUFFER_INVALIDATED",
               std::string("Live audio buffer ") + liveBufferId + " was moved into an offline buffer and is no longer valid");
    } else {
      SetError(errorCode, errorMessage, "AUDIO_BUFFER_NOT_FOUND", "Live buffer not found");
    }
    return false;
  }
  if (targetRate < 0) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT", "targetSampleRateHz must be >= 0");
    return false;
  }
  const int liveRate = live->sampleRate;
  const int channels = std::max(live->channelCount, 1);
  const int rate = targetRate > 0 ? targetRate : liveRate;
  if (rate != liveRate && channels != 1) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT",
             "Resampling live to offline requires mono (channelCount=1)");
    return false;
  }
  bool finished = false;
  {
    // finalize_() publishes FINISHED under this mutex, after sealing the spool file.
    std::lock_guard<std::mutex> lock(live->spoolWriteMutex);
    finished = live->state == PaLiveEntry::FINISHED;
  }
  if (!finished) {
    SetError(errorCode, errorMessage, "AUDIO_TRANSFER_INVALID_STATE",
             "Live buffer must be finalized");
    return false;
  }
  if (live->activeCursorCount() > 0) {
    SetError(errorCode, errorMessage, "AUDIO_TRANSFER_CURSORS_ACTIVE",
             "Release cursors before moving the live buffer");
    return false;
  }

  const std::string offlineId = pa_generate_id("off");
  bool offlineRegistered = false;
  bool liveErased = false;
  bool adoptedFile = false;
  try {
    // Resample first, commit last: until the new buffer is registered the live buffer is
    // untouched, so a failure leaves the recording where it was.
    std::unique_ptr<PaMmapRegion> spool;
    std::vector<float> ring;
    const float *in = nullptr;
    size_t frames = 0;
    if (live->hasActiveSpool && !live->spoolPath.empty()) {
      // finalize_() seals the file under this mutex, so under it the file is complete.
      std::lock_guard<std::mutex> sealed(live->spoolWriteMutex);
      struct stat st {};
      // A move that committed after this call resolved the entry has unlinked or handed on the
      // spool: the file is gone because the id was moved, not because the spool broke. moved_
      // is set at the commit, before the file is touched, so seeing the file missing without it
      // set cannot be that.
      auto spoolUnavailable = [&](const char *message) {
        if (live->moved_) {
          SetError(errorCode, errorMessage, "AUDIO_BUFFER_INVALIDATED",
                   std::string("Live audio buffer ") + liveBufferId + " was moved into an offline buffer and is no longer valid");
        } else {
          SetError(errorCode, errorMessage, "AUDIO_TRANSFER_SPOOL_UNAVAILABLE", message);
        }
      };
      if (live->spoolFailed) {
        SetError(errorCode, errorMessage, "AUDIO_TRANSFER_SPOOL_UNAVAILABLE",
                 "A write to the live spool failed; the file does not hold the whole recording");
        return false;
      }
      if (stat(live->spoolPath.c_str(), &st) != 0 || st.st_size < 44 ||
          ((static_cast<int64_t>(st.st_size) - 44) % static_cast<int64_t>(sizeof(float))) != 0) {
        spoolUnavailable("Live spool file is missing or not a float WAV");
        return false;
      }
      // The file must hold exactly the samples the entry counted: a short file lost writes, a
      // longer one was changed from outside.
      if ((static_cast<int64_t>(st.st_size) - 44) / static_cast<int64_t>(sizeof(float)) !=
          live->spoolSamplesWritten.load()) {
        spoolUnavailable("Live spool file does not hold the recorded samples");
        return false;
      }
      if (st.st_size > 44) {
        // Read in place; the file is never deleted through this mapping until the move commits.
        spool = PaMmapRegion::mapFile(live->spoolPath, 44, false);
        if (!spool) {
          spoolUnavailable("Failed to read the live spool");
          return false;
        }
        in = spool->floatPtr();
        frames = static_cast<size_t>(spool->numSamples()) / static_cast<size_t>(channels);
      }
    } else {
      ring = live->snapshotRing();
      in = ring.data();
      frames = ring.size() / static_cast<size_t>(channels);
    }

    std::shared_ptr<PaOfflineEntry> entry;
    if (rate == liveRate) {
      if (spool && static_cast<int64_t>(spool->length) >=
                   static_cast<int64_t>(pa_file_origin_threshold_bytes())) {
        // Adopt the spool file: the offline buffer maps it, nothing is copied. Only a file the
        // SDK made (a temporary spool) goes away with the buffer; a caller's path is kept.
        entry = std::make_shared<PaOfflineEntry>();
        entry->bufferId = offlineId;
        entry->sampleRate = liveRate;
        entry->channelCount = live->channelCount;
        entry->mmapRegion = std::move(spool);
        adoptedFile = true;
      } else {
        std::vector<float> samples;
        if (spool) {
          samples.assign(in, in + static_cast<size_t>(spool->numSamples()));
        } else {
          samples = std::move(ring);
        }
        entry = pa_create_entry_with_threshold(offlineId, liveRate, live->channelCount, samples);
      }
    } else {
      std::vector<float> out;
      std::string message;
      if (!pa_resample_mono(in, frames, liveRate, rate, &out, &message)) {
        SetError(errorCode, errorMessage, "AUDIO_INTERNAL_ERROR", message);
        return false;
      }
      // Too few frames to give one at the new rate: an empty buffer, like an empty recording.
      entry = pa_create_entry_with_threshold(offlineId, rate, 1, out);
    }
    if (!entry) {
      SetError(errorCode, errorMessage, "AUDIO_INTERNAL_ERROR",
               "Failed to create offline from live");
      return false;
    }
    // An adopted file stays (deleteOnRelease is false) until the move has committed.
    spool.reset();

    // The id is handed out before the commit so a caller that loses control after it can
    // still report the new buffer; failures return false and the id is not used then.
    if (offlineBufferIdOut) *offlineBufferIdOut = offlineId;
    // Commit: with no cursor able to appear and the live id still registered (a release
    // since the checks above would otherwise be moved back to life), swap the ids.
    bool stillLive = true;
    bool movedByOther = false;
    const bool noCursors = live->commitIfNoCursors([&] {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      auto it = g_pa_live.find(liveBufferId);
      if (it == g_pa_live.end() || it->second != live) {
        stillLive = false;
        movedByOther = g_pa_invalidated_live_ids.count(liveBufferId) > 0;
        return;
      }
      // Set before the entry is published, so no reader of the new buffer sees it half set.
      if (adoptedFile) entry->mmapRegion->deleteOnRelease = live->isTemporarySpool;
      g_pa_offline[offlineId] = entry;
      offlineRegistered = true;
      g_pa_live.erase(it);
      liveErased = true;
      g_pa_invalidated_live_ids.insert(liveBufferId);
      // Last, under cursorMutex: from here on no cursor can be made on this entry, which
      // others may still hold (a worker that resolved it before the move).
      live->moved_ = true;
    });
    if (!noCursors) {
      if (offlineBufferIdOut) offlineBufferIdOut->clear();
      SetError(errorCode, errorMessage, "AUDIO_TRANSFER_CURSORS_ACTIVE",
               "Release cursors before moving the live buffer");
      return false;
    }
    if (!stillLive) {
      if (offlineBufferIdOut) offlineBufferIdOut->clear();
      if (movedByOther) {
        SetError(errorCode, errorMessage, "AUDIO_BUFFER_INVALIDATED",
                 std::string("Live audio buffer ") + liveBufferId + " was moved into an offline buffer and is no longer valid");
      } else {
        SetError(errorCode, errorMessage, "AUDIO_BUFFER_NOT_FOUND",
                 "Live buffer was released during the move");
      }
      return false;
    }
    // Committed: the recording lives in the new buffer. Cleanup below cannot undo the move.
    try {
      if (adoptedFile) {
        live->detachSpoolForTransfer();
      } else if (live->isTemporarySpool && !live->spoolPath.empty()) {
        // The copy has everything; unlink the temporary spool now so it does not stay on
        // disk. A holder that already has the file open keeps reading it. A path-based reader
        // (one that re-opens the spool by its path) finds it missing from now on, so its read
        // fails: the entry is invalidated by the move and refuses new reads.
        std::remove(live->spoolPath.c_str());
      }
      // Frees the ring; a temporary spool that was not adopted is deleted with it (an
      // adopted file was detached above, so it stays for the offline buffer). Only the
      // last holder frees: another one (a worker that resolved the entry before the move)
      // may still read it, and its destructor does the job then.
      if (live.use_count() == 1) live->release();
    } catch (...) {
    }
    return true;
  } catch (const std::exception &e) {
    // Never leave a registered id behind a failed move: put the live buffer back.
    {
      std::lock_guard<std::mutex> lock(g_pa_mutex);
      if (offlineRegistered) g_pa_offline.erase(offlineId);
      if (liveErased) {
        g_pa_live[liveBufferId] = live;
        g_pa_invalidated_live_ids.erase(liveBufferId);
      }
    }
    if (offlineBufferIdOut) offlineBufferIdOut->clear();
    SetError(errorCode, errorMessage, "AUDIO_INTERNAL_ERROR", e.what());
    return false;
  }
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
  if (targetRate < 0) {
    SetError(errorCode, errorMessage, "AUDIO_INVALID_ARGUMENT", "targetSampleRateHz must be >= 0");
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
  if (!Register(out, rate, 1, &bufferId, errorCode, errorMessage)) {
    return false;
  }
  if (json) {
    auto entry = pa_get_offline_entry(bufferId);
    *json = std::string("{\"bufferId\":\"") + bufferId +
            "\",\"kind\":\"offlinePcmBuffer\",\"state\":\"immutable\",\"sampleRate\":" +
            std::to_string(rate) + ",\"channelCount\":1,\"numSamples\":" +
            std::to_string(entry ? entry->numSamples() : 0) + ",\"durationUs\":" +
            std::to_string(entry ? entry->durationUs() : int64_t{0}) + "}";
  }
  return true;
}
