#include "mix/MixStretch.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <string>

#include "mix/MixSource.h"
#include "../../vendor/signalsmith/signalsmith-stretch.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

// Input frames per `process` call; small enough to check `cancel` often.
constexpr int64_t kBlock = 4096;

Status ResampleForSpeed(const float* in, int64_t frames, int channels, double speed,
                        const StretchSink& sink, std::atomic<bool>* cancel) {
  // Reading the input `speed` times as fast = converting a rate of
  // `speed · 10⁶` to 10⁶ (reduced), so the pitch moves with the speed. The
  // output goes to the sink block by block, never whole.
  const int64_t a = std::llround(speed * 1e6);
  const int64_t b = 1000000;
  const int64_t g = std::gcd(a, b);
  const int64_t want = StretchedFrames(frames, speed);
  std::string err;
  bool cancelled = false;
  bool sinkFailed = false;
  const bool ok = ResampleInterleaved(
      in, frames, channels, static_cast<int>(a / g), static_cast<int>(b / g), want,
      [&](const float* data, size_t n) {
        if (cancel != nullptr && cancel->load()) {
          cancelled = true;
          return false;
        }
        if (sink(data, static_cast<int64_t>(n))) return true;
        sinkFailed = true;
        return false;
      },
      &err);
  if (cancelled) return Status::Fail(kErrCancelled, "stretch");
  if (sinkFailed) return Status::Fail(kErrSpoolIo, "stretch output");
  if (!ok) return Status::Fail(kErrMixSourceFailed, "resample for speed: " + err);
  return Status::Ok();
}

}  // namespace

Status StretchPcm(const float* in, int64_t frames, int channels, int rate,
                  double speed, bool keepPitch, const StretchSink& sink,
                  std::atomic<bool>* cancel) {
  if (!sink || in == nullptr || frames <= 0 || channels < 1 || channels > 2 || rate <= 0 ||
      !(speed >= kMinSpeed && speed <= kMaxSpeed)) {
    return Status::Fail(kErrMixInvalidPlan, "stretch arguments");
  }
  if (!keepPitch) return ResampleForSpeed(in, frames, channels, speed, sink, cancel);

  const int64_t want = StretchedFrames(frames, speed);
  const size_t C = static_cast<size_t>(channels);
  // Seeded: the stretcher randomises phases above 2x, and the same plan must
  // give the same samples every time (live, offline, export).
  signalsmith::stretch::SignalsmithStretch<float> st(12345);
  st.presetDefault(channels, static_cast<float>(rate));
  const int64_t inLat = st.inputLatency();
  const int64_t outLat = st.outputLatency();

  // Planar scratch: one block of input, its output, and the pre-roll.
  const int64_t inCap = std::max(kBlock, inLat);
  const int64_t outCap = std::max<int64_t>(StretchedFrames(kBlock, speed) + 2, outLat + 1);
  std::vector<std::vector<float>> inPlanes(C, std::vector<float>(static_cast<size_t>(inCap)));
  std::vector<std::vector<float>> outPlanes(C, std::vector<float>(static_cast<size_t>(outCap)));
  std::vector<float> inter(static_cast<size_t>(outCap) * C);
  std::vector<float*> inPtr(C);
  std::vector<float*> outPtr(C);
  for (size_t c = 0; c < C; ++c) {
    inPtr[c] = inPlanes[c].data();
    outPtr[c] = outPlanes[c].data();
  }

  // signalsmith-stretch bypasses a call whose input is all zero (energy below
  // 1e-15) once two blocks of silence have passed: it copies the input and
  // leaves its own output buffer as it was. Above about 2x that drops the
  // pending tail of the sound before the gap, and the stale tail comes back
  // later (a ghost of the sound after the gap, or at the end). A constant
  // dither of ±1e-7 (-140 dBFS, far below any real signal's noise) keeps
  // every call out of that shortcut.
  uint32_t dither = 0x9E3779B9u;
  auto noise = [&dither]() {
    dither = dither * 1664525u + 1013904223u;
    return (static_cast<float>(dither >> 8) * (1.0f / 8388608.0f) - 1.0f) * 1e-7f;
  };
  auto load = [&](int64_t from, int64_t n) {
    for (int64_t i = 0; i < n; ++i) {
      const int64_t f = from + i;
      for (size_t c = 0; c < C; ++c) {
        inPlanes[c][static_cast<size_t>(i)] =
            (f < frames ? in[static_cast<size_t>(f) * C + c] : 0.f) + noise();
      }
    }
  };

  // `outLat` frames of pre-roll come out first and are dropped; the
  // processing time then sits on input frame 0 (the first `inLat` frames are
  // handed over with `seek`), so output frame j is the source at j · speed.
  int64_t produced = -outLat;  // output frames so far, the pre-roll counted negative
  bool sinkOk = true;
  auto emit = [&](int64_t n) {
    // Frames `produced + i` of this call; those below 0 are pre-roll.
    const int64_t skip = std::clamp<int64_t>(-produced, 0, n);
    const int64_t keep = std::clamp<int64_t>(want - (produced + skip), 0, n - skip);
    for (int64_t i = 0; i < keep; ++i) {
      for (size_t c = 0; c < C; ++c) {
        inter[static_cast<size_t>(i) * C + c] = outPlanes[c][static_cast<size_t>(skip + i)];
      }
    }
    if (keep > 0 && !sink(inter.data(), keep)) sinkOk = false;
    produced += n;
  };

  st.reset();
  load(0, inLat);
  st.seek(inPtr, static_cast<int>(inLat), speed);

  // The rest of the input, then `inLat` frames of silence so the processing
  // time reaches the end; the running output total follows `p / speed`.
  int64_t fed = 0;  // processing time so far (frames of input consumed past the seek)
  int64_t outTotal = 0;
  while (fed < frames && sinkOk) {
    if (cancel != nullptr && cancel->load()) {
      return Status::Fail(kErrCancelled, "stretch");
    }
    const int64_t n = std::min<int64_t>(kBlock, frames - fed);
    const int64_t target = StretchedFrames(fed + n, speed);
    const int64_t m = target - outTotal;
    load(inLat + fed, n);
    if (m > outCap) return Status::Fail(kErrMixInvalidPlan, "stretch block");
    st.process(inPtr, static_cast<int>(n), outPtr, static_cast<int>(m));
    emit(m);
    outTotal = target;
    fed += n;
  }
  // The stretcher's tail.
  for (int64_t left = outLat; left > 0 && sinkOk;) {
    const int64_t m = std::min(left, outCap);
    st.flush(outPtr, static_cast<int>(m));
    emit(m);
    left -= m;
  }
  if (!sinkOk) return Status::Fail(kErrSpoolIo, "stretch output");
  return Status::Ok();
}

Status StretchPcm(const float* in, int64_t frames, int channels, int rate,
                  double speed, bool keepPitch, std::vector<float>* out,
                  std::atomic<bool>* cancel) {
  if (out == nullptr) return Status::Fail(kErrMixInvalidPlan, "stretch arguments");
  out->clear();
  if (frames > 0 && speed >= kMinSpeed && speed <= kMaxSpeed) {
    out->reserve(static_cast<size_t>(StretchedFrames(frames, speed)) *
                 static_cast<size_t>(std::max(channels, 1)));
  }
  const int64_t ch = channels;
  return StretchPcm(
      in, frames, channels, rate, speed, keepPitch,
      [out, ch](const float* data, int64_t n) {
        out->insert(out->end(), data, data + n * ch);
        return true;
      },
      cancel);
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
