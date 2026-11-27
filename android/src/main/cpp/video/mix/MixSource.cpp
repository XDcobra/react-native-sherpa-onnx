#include "mix/MixSource.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "AudioRegistry.h"
#include "PaOfflineEntry.h"
#include "PaResample.h"
#include "VideoEntry.h"
#include "VideoRegistry.h"
#include "audio/AudioTimeline.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "mix/MixStretch.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

std::mutex& DecoderMu() {
  static std::mutex mu;
  return mu;
}

FileDecodeFn& Decoder() {
  static FileDecodeFn fn;
  return fn;
}

// Resampled sources above this go to a memory-mapped spool file.
constexpr size_t kRamLimitBytes = 8u * 1024u * 1024u;

std::string RateKey(int rate) { return "@" + std::to_string(rate); }

}  // namespace

SourceData::SourceData() = default;
SourceData::~SourceData() = default;

size_t SourceData::ramBytes() const { return ram.capacity() * sizeof(float); }

size_t SourceData::mappedBytes() const {
  return mapped && mapped->isValid() ? mapped->length : 0;
}

bool IsSilenceNotFailure(const Status& st, const AudioExtractResult& res) {
  return !st.ok && (res.noSamplesInRange || st.errorCode == kErrInvalidArgument);
}

bool ResampleInterleaved(const float* in, int64_t frames, int channels,
                         int inRate, int outRate, int64_t outFrames,
                         const PaResampleSink& sink, std::string* error) {
  if (channels < 1 || frames < 0) {
    if (error) *error = "resample arguments";
    return false;
  }
  return pa_resample_stream(in, static_cast<size_t>(frames), channels, inRate, outRate,
                            outFrames, sink, error);
}

void SourceStore::SetFileDecoder(FileDecodeFn fn) {
  std::lock_guard<std::mutex> lock(DecoderMu());
  Decoder() = std::move(fn);
}

SourceStore::SourceStore(int sampleRate, int maxChannels, std::string spoolDir)
    : rate_(sampleRate),
      maxChannels_(std::clamp(maxChannels, 1, 2)),
      spoolDir_(spoolDir.empty() ? pa_temp_dir() : std::move(spoolDir)) {}

SourceStore::~SourceStore() = default;

Result<SourcePtr> SourceStore::Acquire(const SourceNeed& need,
                                       std::atomic<bool>* cancel) {
  switch (need.ref.kind) {
    case SourceKind::Buffer:
      return FromBuffer(need.ref.ref);
    case SourceKind::File:
      return FromFile(need.ref.ref, cancel);
    case SourceKind::Video:
      return FromVideo(need.ref.ref, need.fromUs, need.toUs, cancel);
  }
  Result<SourcePtr> r;
  r.status = Status::Fail(kErrMixInvalidPlan, "source kind");
  return r;
}

Result<SourcePtr> SourceStore::FromBuffer(const std::string& id) {
  Result<SourcePtr> r;
  const std::string key = "b:" + id + RateKey(rate_);
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = whole_.find(key);
    if (it != whole_.end()) {
      if (auto alive = it->second.lock()) {
        r.value = std::move(alive);
        return r;
      }
    }
  }
  PaOfflineSampleView view;
  std::string code;
  std::string message;
  if (!pa_acquire_offline_sample_view(id, -1, -1, &view, &code, &message) ||
      !view.entry) {
    r.status = Status::Fail(kErrMixSourceFailed,
                            "audio buffer " + id + ": " + (message.empty() ? code : message));
    return r;
  }
  const int ch = view.entry->channelCount;
  if (ch != 1 && ch != 2) {
    r.status = Status::Fail(kErrMixSourceFailed, "audio buffer " + id + " has " +
                                                     std::to_string(ch) +
                                                     " channels; 1 or 2 are mixed");
    return r;
  }
  if (view.sampleRate <= 0 || view.count == 0 || view.data == nullptr) {
    r.status = Status::Fail(kErrMixSourceFailed, "audio buffer " + id + " is empty");
    return r;
  }
  auto src = std::make_shared<SourceData>();
  src->sampleRate = rate_;
  src->channels = ch;
  const int64_t inFrames = static_cast<int64_t>(view.count) / ch;
  src->sourceEndUs = inFrames * 1000000LL / view.sampleRate;
  if (view.sampleRate == rate_) {
    src->frames = inFrames;
    src->data = view.data;
    src->bufferEntry = std::move(view.entry);
  } else {
    std::string err;
    const int64_t outFrames = static_cast<int64_t>(
        std::llround(static_cast<double>(inFrames) * rate_ / view.sampleRate));
    src->frames = outFrames;
    const size_t chs = static_cast<size_t>(ch);
    if (static_cast<size_t>(outFrames) * chs * sizeof(float) > kRamLimitBytes) {
      // Straight into a spool file as it is resampled: the output never
      // exists in memory.
      const std::string path = spoolDir_ + "/mix_b_" + UuidV4() + ".f32";
      FILE* f = std::fopen(path.c_str(), "wb");
      if (f == nullptr) {
        r.status = Status::Fail(kErrSpoolIo, "open spool for " + id);
        return r;
      }
      bool writeFailed = false;
      const bool ok = ResampleInterleaved(
          view.data, inFrames, ch, view.sampleRate, rate_, outFrames,
          [&](const float* data, size_t n) {
            const size_t want = n * chs;
            if (std::fwrite(data, sizeof(float), want, f) == want) return true;
            writeFailed = true;
            return false;
          },
          &err);
      const bool closed = std::fclose(f) == 0;
      if (!ok || !closed) {
        ::unlink(path.c_str());
        r.status = writeFailed || !closed
                       ? Status::Fail(kErrSpoolIo, "write the resampled " + id)
                       : Status::Fail(kErrMixSourceFailed, "resample " + id + ": " + err);
        return r;
      }
      src->mapped = PaMmapRegion::mapFile(path);
      if (!src->mapped) {
        ::unlink(path.c_str());
        r.status = Status::Fail(kErrMixSourceFailed, "spool " + id);
        return r;
      }
      src->data = src->mapped->floatPtr();
    } else {
      src->ram.reserve(static_cast<size_t>(outFrames) * chs);
      if (!ResampleInterleaved(
              view.data, inFrames, ch, view.sampleRate, rate_, outFrames,
              [&](const float* data, size_t n) {
                src->ram.insert(src->ram.end(), data, data + n * chs);
                return true;
              },
              &err)) {
        r.status = Status::Fail(kErrMixSourceFailed, "resample " + id + ": " + err);
        return r;
      }
      src->ram.shrink_to_fit();
      src->data = src->ram.data();
    }
  }
  std::lock_guard<std::mutex> lock(mu_);
  whole_[key] = src;
  r.value = std::move(src);
  return r;
}

Result<SourcePtr> SourceStore::FromFile(const std::string& ref,
                                        std::atomic<bool>* cancel) {
  Result<SourcePtr> r;
  // "<identity>\n<path>" from the bridges (a bare path keys on itself): the
  // same file is reused even when the platform resolved it to a new path, and
  // two files behind the same path string (a reused fd) are told apart.
  const size_t nl = ref.find('\n');
  const std::string identity = nl == std::string::npos ? ref : ref.substr(0, nl);
  const std::string path = nl == std::string::npos ? ref : ref.substr(nl + 1);
  const std::string key = "f:" + identity + RateKey(rate_);
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = whole_.find(key);
    if (it != whole_.end()) {
      if (auto alive = it->second.lock()) {
        r.value = std::move(alive);
        return r;
      }
    }
  }
  FileDecodeFn fn;
  {
    std::lock_guard<std::mutex> lock(DecoderMu());
    fn = Decoder();
  }
  if (!fn) {
    r.status = Status::Fail(kErrMixSourceFailed, "file sources need FFmpeg");
    return r;
  }
  std::shared_ptr<SourceData> src;
  auto st = fn(path, rate_, 2, spoolDir_, cancel, &src);
  if (!st.ok || !src) {
    r.status = st.ok ? Status::Fail(kErrMixSourceFailed, "decode " + path) : st;
    return r;
  }
  std::lock_guard<std::mutex> lock(mu_);
  whole_[key] = src;
  r.value = std::move(src);
  return r;
}

Result<SourcePtr> SourceStore::FromVideo(const std::string& id, int64_t fromUs,
                                         int64_t toUs, std::atomic<bool>* cancel) {
  Result<SourcePtr> r;
  auto entry = VideoRegistry::Instance().Get(id);
  if (!entry) {
    r.status = Status::Fail(kErrMixSourceFailed, "video buffer " + id + " not found");
    return r;
  }
  if (entry->state() == VideoBufferState::Recording) {
    r.status = Status::Fail(kErrMixSourceFailed, "video buffer " + id + " is recording");
    return r;
  }
  const AudioTrackInfo* track = entry->audioTrack();
  const AudioTimeline* tl = entry->audioTimeline();
  if (track == nullptr || tl == nullptr || tl->empty()) {
    r.status = Status::Fail(kErrMixSourceFailed, "video " + id + " has no audio track");
    return r;
  }
  if (!track->decodable) {
    r.status = Status::Fail(kErrMixSourceFailed,
                            "video " + id + ": audio codec " + track->codecName +
                                " cannot be decoded");
    return r;
  }
  const int ch = std::min(maxChannels_, std::max(track->channels, 1));
  // The first real sample: the encoder priming before it is not sound. A
  // finished live buffer that dropped its first audio holds it from its oldest
  // packet on (none held: silence, as for a range without sound).
  const int64_t heldStart = HeldAudioStartUs(*entry);
  const int64_t audioEnd = tl->endUs();
  const int64_t audioStart = heldStart == INT64_MIN ? audioEnd : heldStart;
  const int64_t from = std::max(fromUs, int64_t{0});
  const int64_t to = toUs < 0 ? audioEnd : toUs;
  const std::string key = "v:" + id + RateKey(rate_) + "/" + std::to_string(ch);
  {
    std::lock_guard<std::mutex> lock(mu_);
    auto& pieces = video_[key];
    pieces.erase(std::remove_if(pieces.begin(), pieces.end(),
                                [](const VideoPiece& p) { return p.data.expired(); }),
                 pieces.end());
    for (const VideoPiece& p : pieces) {
      if (exactVideo_ ? (p.fromUs == from && p.toUs == to)
                      : (p.fromUs <= from && p.toUs >= to)) {
        if (auto alive = p.data.lock()) {
          r.value = std::move(alive);
          return r;
        }
      }
    }
  }
  auto src = std::make_shared<SourceData>();
  src->sampleRate = rate_;
  src->channels = ch;
  src->sourceEndUs = audioEnd;
  src->originUs = from;
  const int64_t a = std::max(from, audioStart);
  const int64_t b = std::min(to, audioEnd);
  if (b > a) {
    const std::string path = spoolDir_ + "/mix_v_" + UuidV4() + ".f32";
    AudioExtractOptions o;
    o.rangeStartUs = from;
    o.rangeEndUs = to;
    o.targetSampleRate = rate_;
    o.channels = ch;
    AudioExtractResult res;
    auto st = VideoAudioExtractor::Run(entry, o, path, cancel, nullptr, &res);
    if (!st.ok) {
      ::unlink(path.c_str());
      if (st.errorCode == kErrCancelled) {
        r.status = st;
        return r;
      }
      if (!IsSilenceNotFailure(st, res)) {
        r.status = st;
        r.status.errorMessage = "video " + id + " audio: " + st.errorMessage;
        return r;
      }
      // No audio in this range (the track ends early or starts late): silence.
    } else {
      src->mapped = PaMmapRegion::mapFile(path, 0, true);
      if (!src->mapped) {
        ::unlink(path.c_str());
        r.status = Status::Fail(kErrMixSourceFailed, "map video audio " + id);
        return r;
      }
      src->originUs = res.mediaStartUs;
      src->data = src->mapped->floatPtr();
      src->frames = res.numSamples;
    }
  }
  std::lock_guard<std::mutex> lock(mu_);
  video_[key].push_back(VideoPiece{from, to, src});
  r.value = std::move(src);
  return r;
}

Result<SourcePtr> SourceStore::Stretch(const SourcePtr& base, int64_t fromFrame,
                                       int64_t toFrame, double speed, bool keepPitch,
                                       int64_t originUs, int64_t sourceEndUs,
                                       std::atomic<bool>* cancel) {
  Result<SourcePtr> r;
  if (!base || fromFrame < 0 || toFrame > base->frames || toFrame <= fromFrame ||
      base->data == nullptr) {
    r.status = Status::Fail(kErrMixInvalidPlan, "stretch range");
    return r;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    stretched_.erase(
        std::remove_if(stretched_.begin(), stretched_.end(),
                       [](const StretchEntry& e) {
                         return e.data.expired() || e.base.expired();
                       }),
        stretched_.end());
    for (const StretchEntry& e : stretched_) {
      if (e.base.lock() == base && e.from == fromFrame && e.to == toFrame &&
          e.speed == speed && e.keepPitch == keepPitch && e.originUs == originUs &&
          e.sourceEndUs == sourceEndUs) {
        if (auto alive = e.data.lock()) {
          r.value = std::move(alive);
          return r;
        }
      }
    }
  }
  const int ch = base->channels;
  const int64_t outFrames = StretchedFrames(toFrame - fromFrame, speed);
  auto src = std::make_shared<SourceData>();
  src->sampleRate = rate_;
  src->channels = ch;
  src->frames = outFrames;
  src->originUs = originUs;
  src->sourceEndUs = sourceEndUs;
  const float* in = base->data + fromFrame * ch;
  if (static_cast<size_t>(outFrames) * static_cast<size_t>(ch) * sizeof(float) >
      kRamLimitBytes) {
    // A long clip goes straight to a spool file as it is produced, so it
    // never exists in memory twice.
    const std::string path = spoolDir_ + "/mix_stretch_" + UuidV4() + ".f32";
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
      r.status = Status::Fail(kErrSpoolIo, "open spool for a stretched clip");
      return r;
    }
    const size_t chs = static_cast<size_t>(ch);
    r.status = StretchPcm(
        in, toFrame - fromFrame, ch, rate_, speed, keepPitch,
        [f, chs](const float* data, int64_t n) {
          const size_t want = static_cast<size_t>(n) * chs;
          return std::fwrite(data, sizeof(float), want, f) == want;
        },
        cancel);
    const bool closed = std::fclose(f) == 0;
    if (!r.status.ok || !closed) {
      ::unlink(path.c_str());
      if (r.status.ok) r.status = Status::Fail(kErrSpoolIo, "write stretched clip");
      return r;
    }
    src->mapped = PaMmapRegion::mapFile(path);
    if (!src->mapped ||
        (src->mapped->length - src->mapped->dataOffsetBytes) / sizeof(float) !=
            static_cast<size_t>(outFrames) * static_cast<size_t>(ch)) {
      ::unlink(path.c_str());
      r.status = Status::Fail(kErrMixSourceFailed, "spool stretched clip");
      return r;
    }
    src->data = src->mapped->floatPtr();
  } else {
    std::vector<float> out;
    r.status = StretchPcm(in, toFrame - fromFrame, ch, rate_, speed, keepPitch, &out, cancel);
    if (!r.status.ok) return r;
    src->frames = static_cast<int64_t>(out.size()) / ch;
    src->ram = std::move(out);
    src->data = src->ram.data();
  }
  StretchEntry e;
  e.base = base;
  e.from = fromFrame;
  e.to = toFrame;
  e.speed = speed;
  e.keepPitch = keepPitch;
  e.originUs = originUs;
  e.sourceEndUs = sourceEndUs;
  e.data = src;
  {
    std::lock_guard<std::mutex> lock(mu_);
    stretched_.push_back(std::move(e));
  }
  r.value = std::move(src);
  return r;
}

void SourceStore::Memory(size_t* ramBytes, size_t* mappedBytes) {
  size_t ram = 0;
  size_t mapped = 0;
  std::lock_guard<std::mutex> lock(mu_);
  for (const auto& kv : whole_) {
    if (auto s = kv.second.lock()) {
      ram += s->ramBytes();
      mapped += s->mappedBytes();
    }
  }
  for (const auto& kv : video_) {
    for (const VideoPiece& p : kv.second) {
      if (auto s = p.data.lock()) {
        ram += s->ramBytes();
        mapped += s->mappedBytes();
      }
    }
  }
  for (const StretchEntry& e : stretched_) {
    if (auto s = e.data.lock()) {
      ram += s->ramBytes();
      mapped += s->mappedBytes();
    }
  }
  if (ramBytes) *ramBytes = ram;
  if (mappedBytes) *mappedBytes = mapped;
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
