#include "peaks/PeaksCompute.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

#include "AudioRegistry.h"
#include "VideoEntry.h"
#include "VideoRegistry.h"
#include "audio/AudioTimeline.h"
#include "audio/VideoAudioExtractor.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

namespace {

std::mutex g_streamMu;
FileStreamFn g_stream;

bool Cancelled(std::atomic<bool>* c) { return c != nullptr && c->load(); }

int64_t FramesAtUs(int64_t us, int rate) {
  return static_cast<int64_t>(std::llround(static_cast<double>(us) * rate / 1e6));
}

/** The accumulator's options for a source of `rate` / `srcChannels` and about `durationUs`. */
Status MakeOptions(const PeaksRequest& r, int rate, int srcChannels, int64_t durationUs,
                   bool sourceCutsRange, PeaksOptions* out) {
  PeaksOptions o;
  o.sampleRate = rate;
  o.srcChannels = srcChannels;
  o.outChannels = r.channels;
  const int64_t from = std::max<int64_t>(r.fromUs, 0);
  if (!sourceCutsRange) {
    o.skipFrames = FramesAtUs(from, rate);
    if (r.toUs >= 0) o.maxFrames = std::max<int64_t>(0, FramesAtUs(r.toUs - from, rate));
  }
  int64_t rangeUs = -1;
  if (durationUs >= 0) {
    const int64_t end = r.toUs >= 0 ? std::min(r.toUs, durationUs) : durationUs;
    rangeUs = std::max<int64_t>(0, end - from);
  } else if (r.toUs >= 0) {
    rangeUs = std::max<int64_t>(0, r.toUs - from);
  }
  const int64_t minUs = (1000000 + rate - 1) / rate;
  if (r.buckets > 0) {
    const int64_t base = rangeUs > 0 ? (rangeUs + r.buckets - 1) / r.buckets : 0;
    o.bucketUs = std::max(base, minUs);
    o.maxBuckets = r.buckets;
    o.fitToMaxBuckets = true;
    o.expectedBuckets = r.buckets;
  } else {
    o.bucketUs = r.bucketUs;
    o.maxBuckets = r.maxBuckets;
    if (rangeUs > 0) o.expectedBuckets = rangeUs / std::max<int64_t>(r.bucketUs, 1) + 1;
  }
  *out = o;
  return Status::Ok();
}

Status Validate(const PeaksRequest& r) {
  if (r.channels != 1 && r.channels != 2) {
    return Status::Fail(kErrPeaksInvalid, "peaks: channels must be 1 or 2");
  }
  if ((r.bucketUs > 0) == (r.buckets > 0)) {
    return Status::Fail(kErrPeaksInvalid, "peaks: give exactly one of bucketUs and buckets");
  }
  if (r.fromUs < 0 || (r.toUs >= 0 && r.toUs <= r.fromUs)) {
    return Status::Fail(kErrPeaksInvalid, "peaks: the range must be fromUs >= 0 and toUs > fromUs");
  }
  if (r.maxBuckets < 0) return Status::Fail(kErrPeaksInvalid, "peaks: maxBuckets");
  if (r.ref.empty()) return Status::Fail(kErrPeaksInvalid, "peaks: source");
  return Status::Ok();
}

Status Finished(PeaksAccumulator* acc, int64_t startUs, PeaksStats* stats,
                std::shared_ptr<const PeaksData>* out) {
  if (stats) {
    stats->workingBytes = acc->workingBytes();
    stats->decodedFrames = acc->framesTaken();
  }
  if (acc->framesTaken() <= 0) {
    return Status::Fail(kErrPeaksSource, "peaks: the source has no audio in the range");
  }
  auto data = std::make_shared<PeaksData>(acc->Finish());
  data->startUs = startUs;
  *out = std::move(data);
  return Status::Ok();
}

Status FromBuffer(const PeaksRequest& r, std::atomic<bool>* cancel, PeaksStats* stats,
                  std::shared_ptr<const PeaksData>* out) {
  PaOfflineSampleView view;
  std::string code;
  std::string message;
  if (!pa_acquire_offline_sample_view(r.ref, -1, -1, &view, &code, &message) || !view.entry) {
    return Status::Fail(kErrPeaksSource,
                        "audio buffer " + r.ref + ": " + (message.empty() ? code : message));
  }
  const int ch = std::max(view.entry->channelCount, 1);
  if (view.sampleRate <= 0 || view.count == 0 || view.data == nullptr) {
    return Status::Fail(kErrPeaksSource, "audio buffer " + r.ref + " is empty");
  }
  const int64_t frames = static_cast<int64_t>(view.count) / ch;
  PeaksOptions o;
  auto st = MakeOptions(r, view.sampleRate, ch, frames * 1000000LL / view.sampleRate, false, &o);
  if (!st.ok) return st;
  PeaksAccumulator acc;
  st = acc.Init(o);
  if (!st.ok) return st;
  constexpr int64_t kBlock = 1 << 16;
  for (int64_t at = 0; at < frames && !acc.Done(); at += kBlock) {
    if (Cancelled(cancel)) return Status::Fail(kErrPeaksCancelled, "peaks cancelled");
    st = acc.Feed(view.data + at * ch, std::min(kBlock, frames - at));
    if (!st.ok) return st;
  }
  return Finished(&acc, std::max<int64_t>(r.fromUs, 0), stats, out);
}

Status FromFile(const PeaksRequest& r, std::atomic<bool>* cancel, PeaksStats* stats,
                std::shared_ptr<const PeaksData>* out) {
  FileStreamFn stream;
  {
    std::lock_guard<std::mutex> lock(g_streamMu);
    stream = g_stream;
  }
  if (!stream) return Status::Fail(kErrPeaksSource, "peaks: no file decoder installed");
  PeaksAccumulator acc;
  Status failure = Status::Ok();
  int rate = 0;
  auto st = stream(
      r.ref, cancel,
      [&](int sampleRate, int channels, int64_t durationUs) -> Status {
        PeaksOptions o;
        auto s = MakeOptions(r, sampleRate, channels, durationUs, false, &o);
        if (!s.ok) return s;
        rate = sampleRate;
        return acc.Init(o);
      },
      [&](const float* frames, int count) -> bool {
        auto s = acc.Feed(frames, count);
        if (!s.ok) {
          failure = s;
          return false;
        }
        return !acc.Done();
      });
  if (!failure.ok) return failure;
  if (!st.ok) return st;
  if (Cancelled(cancel)) return Status::Fail(kErrPeaksCancelled, "peaks cancelled");
  if (rate <= 0) return Status::Fail(kErrPeaksSource, "peaks: no audio stream");
  return Finished(&acc, std::max<int64_t>(r.fromUs, 0), stats, out);
}

Status FromVideo(const PeaksRequest& r, std::atomic<bool>* cancel, PeaksStats* stats,
                 std::shared_ptr<const PeaksData>* out) {
  auto entry = VideoRegistry::Instance().Get(r.ref);
  if (!entry) return Status::Fail(kErrPeaksSource, "video buffer " + r.ref + " not found");
  const AudioTrackInfo* track = entry->audioTrack();
  const AudioTimeline* tl = entry->audioTimeline();
  if (track == nullptr || tl == nullptr || tl->empty()) {
    return Status::Fail(kErrPeaksSource, "video " + r.ref + " has no audio track");
  }
  if (!track->decodable) {
    return Status::Fail(kErrPeaksSource,
                        "video " + r.ref + ": audio codec " + track->codecName +
                            " cannot be decoded");
  }
  const int rate = track->sampleRate;
  // The first real sample, not the timeline start (the encoder priming of AAC
  // lies before it): the extractor starts there too. A finished live buffer
  // that dropped its first audio holds it from its oldest packet on.
  const int64_t held = HeldAudioStartUs(*entry);
  const int64_t audioStart =
      held != INT64_MIN ? held : FirstRealAudioSampleUs(*track, tl->startUs());
  const int64_t from = std::max<int64_t>(r.fromUs, audioStart);
  PeaksOptions o;
  auto st = MakeOptions(r, rate, r.channels, tl->endUs(), true, &o);
  if (!st.ok) return st;
  // The extractor cuts the range itself, to the frame, and delivers `channels`
  // per frame.
  o.srcChannels = r.channels;
  PeaksAccumulator acc;
  st = acc.Init(o);
  if (!st.ok) return st;
  Status failure = Status::Ok();
  AudioExtractOptions eo;
  eo.rangeStartUs = r.fromUs;
  eo.rangeEndUs = r.toUs;
  eo.targetSampleRate = 0;
  eo.channels = r.channels;
  eo.sink = [&](const float* frames, int count) -> bool {
    auto s = acc.Feed(frames, count);
    if (!s.ok) {
      failure = s;
      return false;
    }
    return !acc.Done();
  };
  AudioExtractResult res;
  st = VideoAudioExtractor::Run(entry, eo, std::string(), cancel, nullptr, &res);
  if (!failure.ok) return failure;
  if (!st.ok && !(acc.Done() && st.errorCode == kErrCancelled)) {
    if (st.errorCode == kErrCancelled) return Status::Fail(kErrPeaksCancelled, "peaks cancelled");
    return Status::Fail(kErrPeaksSource, "video " + r.ref + " audio: " + st.errorMessage);
  }
  return Finished(&acc, from, stats, out);
}

}  // namespace

void SetFileStream(FileStreamFn fn) {
  std::lock_guard<std::mutex> lock(g_streamMu);
  g_stream = std::move(fn);
}

Result<std::shared_ptr<const PeaksData>> ComputePeaks(const PeaksRequest& request,
                                                      std::atomic<bool>* cancel,
                                                      PeaksStats* stats) {
  Result<std::shared_ptr<const PeaksData>> r;
  const auto t0 = std::chrono::steady_clock::now();
  if (stats) *stats = PeaksStats{};
  r.status = Validate(request);
  if (r.status.ok) {
    switch (request.kind) {
      case PeaksSourceKind::Buffer:
        r.status = FromBuffer(request, cancel, stats, &r.value);
        break;
      case PeaksSourceKind::File:
        r.status = FromFile(request, cancel, stats, &r.value);
        break;
      case PeaksSourceKind::Video:
        r.status = FromVideo(request, cancel, stats, &r.value);
        break;
    }
  }
  if (stats) {
    stats->computeMicros = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now() - t0)
                               .count();
  }
  return r;
}

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
