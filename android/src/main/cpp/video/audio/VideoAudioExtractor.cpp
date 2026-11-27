#include "audio/VideoAudioExtractor.h"

#include "VideoEntry.h"
#include "VideoLog.h"
#include "audio/AudioPacketReader.h"
#include "audio/FfmpegAudioDecoder.h"
#include "core/FileIo.h"
#include "core/Uuid.h"
#include "live/LiveVideoEntry.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <vector>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}
#endif

namespace sherpa_onnx {
namespace video {

namespace {

bool Cancelled(std::atomic<bool>* flag) {
  return flag != nullptr && flag->load();
}

void DownmixToMono(const PcmChunk& chunk, std::vector<float>* mono) {
  mono->resize(static_cast<size_t>(chunk.frames));
  if (chunk.channels <= 1) {
    std::copy(chunk.data, chunk.data + chunk.frames, mono->begin());
    return;
  }
  for (int i = 0; i < chunk.frames; ++i) {
    float acc = 0.f;
    for (int c = 0; c < chunk.channels; ++c) {
      acc += chunk.data[i * chunk.channels + c];
    }
    (*mono)[static_cast<size_t>(i)] = acc / static_cast<float>(chunk.channels);
  }
}

/** Interleaved stereo; a mono chunk is duplicated into both channels. */
void ToStereo(const PcmChunk& chunk, std::vector<float>* out) {
  out->resize(static_cast<size_t>(chunk.frames) * 2);
  if (chunk.channels == 2) {
    std::copy(chunk.data, chunk.data + chunk.frames * 2, out->begin());
    return;
  }
  for (int i = 0; i < chunk.frames; ++i) {
    const float* f = chunk.data + i * chunk.channels;
    (*out)[static_cast<size_t>(i) * 2] = f[0];
    (*out)[static_cast<size_t>(i) * 2 + 1] = chunk.channels > 1 ? f[1] : f[0];
  }
}

int64_t UsToFrame(int64_t us, int rate) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(us) * static_cast<double>(rate) / 1e6));
}

}  // namespace

Status VideoAudioExtractor::Run(std::shared_ptr<VideoEntry> entry,
                                const AudioExtractOptions& opts,
                                const std::string& outPath,
                                std::atomic<bool>* cancel, ProgressFn progress,
                                AudioExtractResult* out) {
  if (out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "extract result");
  }
  *out = AudioExtractResult{};
  if (!entry) {
    return Status::Fail(kErrBufferNotFound, "extract");
  }
  if (entry->state() == VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "recording live has no export");
  }
#ifndef HAVE_FFMPEG
  (void)opts;
  (void)outPath;
  (void)cancel;
  (void)progress;
  return Status::Fail(kErrFfmpegDisabled, "FFmpeg disabled");
#else
  const AudioTrackInfo* track = entry->audioTrack();
  const AudioTimeline* tl = entry->audioTimeline();
  if (track == nullptr || tl == nullptr || tl->empty()) {
    return Status::Fail(kErrNoAudioTrack, "extract");
  }
  if (!track->decodable) {
    return Status::Fail(kErrAudioCodecUnsupported,
                        std::string("codec=") +
                            (track->codecName.empty()
                                 ? AudioCodecName(track->codec)
                                 : track->codecName.c_str()));
  }
  if (Cancelled(cancel)) {
    return Status::Fail(kErrCancelled, "extract");
  }

  int64_t rangeStart = opts.rangeStartUs;
  int64_t rangeEnd = opts.rangeEndUs;
  // The timeline starts at the first packet, which carries the encoder priming
  // (before media time 0 for AAC). The decoder drops those samples, so the first
  // real one is later: a range cannot start before it, and `mediaStartUs` is where
  // the first sample is. A finished live buffer that dropped its first audio holds
  // it from its oldest packet on.
  const int64_t oldestPacket = entry->OldestAudioPacketIndex();
  const int64_t audioStart = HeldAudioStartUs(*entry);
  const int64_t audioEnd = tl->endUs();
  if (audioStart == INT64_MIN) {
    return Status::Fail(kErrFrameEvicted, "the buffer holds no audio");
  }
  if (rangeEnd < 0) {
    rangeEnd = audioEnd;
  }
  if (oldestPacket > 0 && rangeEnd <= audioStart) {
    return Status::Fail(kErrFrameEvicted, "the buffer no longer holds this audio");
  }
  if (rangeStart < audioStart) {
    rangeStart = audioStart;
  }
  if (rangeEnd <= rangeStart) {
    return Status::Fail(kErrInvalidArgument, "empty extract range");
  }

  const int targetRate =
      opts.targetSampleRate > 0 ? opts.targetSampleRate : track->sampleRate;
  if (targetRate <= 0) {
    return Status::Fail(kErrInvalidArgument, "target sample rate");
  }
  if (opts.channels != 1 && opts.channels != 2) {
    return Status::Fail(kErrInvalidArgument, "extract channels must be 1 or 2");
  }
  const int outCh = opts.channels;

  // The range as source-rate frame indices [startFrame, endFrame): the trim
  // below counts whole frames, so a range of N frames delivers N frames.
  const int srcRate = track->sampleRate;
  const int64_t startFrame = UsToFrame(rangeStart, srcRate);
  const int64_t endFrame = UsToFrame(rangeEnd, srcRate);
  if (endFrame <= startFrame) {
    return Status::Fail(kErrInvalidArgument, "empty extract range");
  }
  // Output frames the range stands for at the target rate; nothing past it.
  const int64_t maxOutFrames =
      srcRate == targetRate
          ? endFrame - startFrame
          : static_cast<int64_t>(std::llround(
                static_cast<double>(endFrame - startFrame) *
                static_cast<double>(targetRate) / static_cast<double>(srcRate)));

  AudioPacketReader reader(entry);
  auto seekSt = reader.SeekTo(rangeStart);
  if (!seekSt.ok) {
    return seekSt;
  }
  // The packet before the range (its pre-roll) may be gone with the dropped
  // audio: the decode then starts at the oldest packet held. The priming is in
  // the stream's first packet only, so such a decode drops nothing as priming.
  AudioTrackInfo decodeTrack = *track;
  if (oldestPacket > 0) {
    if (reader.nextIndex() < oldestPacket) reader.SetNextIndex(oldestPacket);
    decodeTrack.initialPaddingSamples = 0;
  }

  FfmpegAudioDecoder decoder;
  auto cfg = decoder.Configure(decodeTrack, 2);
  if (!cfg.ok) {
    return cfg;
  }

  SwrContext* swr = nullptr;
  AVChannelLayout inLayout;
  AVChannelLayout outLayout;
  av_channel_layout_default(&inLayout, outCh);
  av_channel_layout_default(&outLayout, outCh);
  const int swrRet = swr_alloc_set_opts2(
      &swr, &outLayout, AV_SAMPLE_FMT_FLT, targetRate, &inLayout,
      AV_SAMPLE_FMT_FLT, track->sampleRate, 0, nullptr);
  av_channel_layout_uninit(&inLayout);
  av_channel_layout_uninit(&outLayout);
  if (swrRet < 0 || swr == nullptr || swr_init(swr) < 0) {
    if (swr) {
      swr_free(&swr);
    }
    return Status::Fail(kErrAudioDecodeFailed, "extract swr");
  }

  FileIo& io = DefaultFileIo();
  const bool toSink = static_cast<bool>(opts.sink);
  const int fd =
      toSink ? -1 : io.Open(outPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (!toSink && fd < 0) {
    swr_free(&swr);
    return Status::Fail(kErrSpoolIo, "open extract f32");
  }

  int64_t written = 0;
  int64_t writeOff = 0;
  bool started = false;
  const int64_t mediaStartUs = rangeStart;
  std::vector<float> mono;
  std::vector<float> resampled;
  Status fail = Status::Ok();
  bool eos = false;

  // The one place converted frames leave: the file, or the caller's sink.
  auto emit = [&](const float* frames, int count, const char* what) -> bool {
    if (toSink) {
      if (!opts.sink(frames, count)) {
        fail = Status::Fail(kErrCancelled, "extract sink stopped");
        return false;
      }
      written += count;
      return true;
    }
    const size_t bytes =
        static_cast<size_t>(count) * static_cast<size_t>(outCh) * sizeof(float);
    const int64_t n = io.Pwrite(fd, frames, bytes, writeOff);
    if (n != static_cast<int64_t>(bytes)) {
      fail = Status::Fail(kErrSpoolIo, what);
      return false;
    }
    writeOff += n;
    written += count;
    return true;
  };

  auto writeConverted = [&](const float* in, int inFrames) -> bool {
    if (inFrames <= 0) {
      return true;
    }
    const uint8_t* inPtr = reinterpret_cast<const uint8_t*>(in);
    int maxOut = swr_get_out_samples(swr, inFrames);
    if (maxOut < 0) {
      maxOut = inFrames;
    }
    resampled.resize(static_cast<size_t>(std::max(maxOut, 1)) *
                     static_cast<size_t>(outCh));
    uint8_t* outPtr = reinterpret_cast<uint8_t*>(resampled.data());
    int got =
        swr_convert(swr, &outPtr, maxOut, &inPtr, inFrames);
    if (got < 0) {
      fail = Status::Fail(kErrAudioDecodeFailed, "extract swr_convert");
      return false;
    }
    if (got == 0) {
      return true;
    }
    got = static_cast<int>(std::min<int64_t>(got, maxOutFrames - written));
    if (got <= 0) {
      return true;
    }
    return emit(resampled.data(), got, "extract pwrite");
  };

  auto drainDecoder = [&]() {
    PcmChunk chunk;
    while (decoder.Receive(&chunk)) {
      if (outCh == 1) {
        DownmixToMono(chunk, &mono);
      } else {
        ToStereo(chunk, &mono);
      }
      // Whole-frame trim against the range's frame indices. The chunk's start
      // pts is in whole microseconds; rounding it back recovers its frame.
      const int64_t chunkStart = UsToFrame(chunk.ptsUs, chunk.sampleRate);
      const int64_t chunkEnd = chunkStart + chunk.frames;
      const int begin = static_cast<int>(
          std::clamp<int64_t>(startFrame - chunkStart, 0, chunk.frames));
      const int end = static_cast<int>(
          std::clamp<int64_t>(endFrame - chunkStart, 0, chunk.frames));
      if (end > begin) {
        if (!started) {
          started = true;
        }
        if (!writeConverted(mono.data() + static_cast<size_t>(begin) * outCh,
                            end - begin)) {
          decoder.ReturnChunk(&chunk);
          return false;
        }
      }
      decoder.ReturnChunk(&chunk);
      if (chunkEnd >= endFrame) {
        eos = true;
        return true;
      }
    }
    return true;
  };

  while (!eos) {
    if (Cancelled(cancel)) {
      fail = Status::Fail(kErrCancelled, "extract");
      break;
    }
    auto pkt = reader.Next(0);
    if (!pkt.ok()) {
      EncodedPacket empty;
      decoder.Submit(empty);
      drainDecoder();
      break;
    }
    auto st = decoder.Submit(pkt.value);
    if (!st.ok) {
      fail = st;
      break;
    }
    if (!drainDecoder()) {
      break;
    }
    if (progress) {
      const int64_t now = pkt.value.ptsUs;
      int pct = 0;
      if (rangeEnd > rangeStart) {
        pct = static_cast<int>(
            std::clamp((now - rangeStart) * 100 / (rangeEnd - rangeStart),
                       static_cast<int64_t>(0), static_cast<int64_t>(100)));
      }
      progress(pct, now - mediaStartUs);
    }
  }

  // Flush the resampler's delay (also when the range ended before the end of
  // the audio): the frames fed so far are only complete with it. Capped, so
  // nothing past the range leaves.
  if (fail.ok && !Cancelled(cancel)) {
    resampled.resize(1024 * static_cast<size_t>(outCh));
    uint8_t* outPtr = reinterpret_cast<uint8_t*>(resampled.data());
    int got = 0;
    do {
      got = swr_convert(swr, &outPtr, 1024, nullptr, 0);
      got = static_cast<int>(
          std::min<int64_t>(std::max(got, 0), maxOutFrames - written));
      if (got > 0 && !emit(resampled.data(), got, "extract pwrite flush")) {
        break;
      }
    } while (got > 0);
  }

  if (!toSink) io.Close(fd);
  swr_free(&swr);

  if (!fail.ok) {
    if (!toSink) io.Unlink(outPath.c_str());
    return fail;
  }
  if (written <= 0) {
    if (!toSink) io.Unlink(outPath.c_str());
    out->noSamplesInRange = true;
    return Status::Fail(kErrAudioDecodeFailed, "no samples in range");
  }

  out->numSamples = written;
  out->channels = outCh;
  out->sampleRate = targetRate;
  out->mediaStartUs = mediaStartUs;
  out->sourceCodec =
      track->codecName.empty() ? AudioCodecName(track->codec) : track->codecName;
  out->sourceSampleRate = track->sampleRate;
  out->sourceChannels = track->channels;
  out->path = outPath;
  VIDEO_LOGI(
      "video.audio extract samples=%lld rate=%d startUs=%lld codec=%s path=%s",
      static_cast<long long>(written), targetRate,
      static_cast<long long>(mediaStartUs), out->sourceCodec.c_str(),
      outPath.c_str());
  if (progress) {
    progress(100, rangeEnd - mediaStartUs);
  }
  return Status::Ok();
#endif
}

}  // namespace video
}  // namespace sherpa_onnx
