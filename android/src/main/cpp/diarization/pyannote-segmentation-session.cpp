#include "pyannote-segmentation-session.h"
#include "../audiobuffer/PaResample.h"
#include "../common/SoReleaseNoThrow.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace sherpaonnx::diarization {

PyannoteSegmentationSession::PyannoteSegmentationSession() = default;
PyannoteSegmentationSession::~PyannoteSegmentationSession() { sherpaonnx::SoReleaseNoThrow([this] { Release(); }); }

void PyannoteSegmentationSession::Release() {
  segmentation_.Release();
  timeline_config_ = {};
  initialized_ = false;
}

bool PyannoteSegmentationSession::isInitialized() const {
  return initialized_;
}

const PyannoteMeta& PyannoteSegmentationSession::meta() const {
  return segmentation_.meta();
}

Status PyannoteSegmentationSession::Initialize(
    const PyannoteSegOptions& options) {
  Release();

  if (options.model_path.empty()) {
    return Status::Fail(kErrInvalidArgument, "model_path is required");
  }

  PyannoteLoadOptions seg_opts;
  seg_opts.model_path = options.model_path;
  seg_opts.window_shift_ratio = options.window_shift_ratio;
  seg_opts.num_threads = options.num_threads;
  seg_opts.provider = options.provider;
  seg_opts.debug = options.debug;

  Status st = segmentation_.Load(seg_opts);
  if (!st.ok) {
    return st;
  }

  timeline_config_.meta = segmentation_.meta();
  timeline_config_.min_duration_on = options.min_duration_on;
  timeline_config_.min_duration_off = options.min_duration_off;
  initialized_ = true;
  return Status::Ok();
}

Status PyannoteSegmentationSession::ProcessMono(
    const float* samples, int32_t n, int32_t sample_rate,
    std::vector<PyannoteSpeechSpan>* out) {
  if (out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "out is required");
  }
  out->clear();

  if (!initialized_) {
    return Status::Fail(kErrInstanceNotFound,
                        "pyannote segmentation session not initialized");
  }
  if (samples == nullptr || n <= 0 || sample_rate <= 0) {
    return Status::Fail(kErrInvalidArgument,
                        "empty audio or invalid sample rate");
  }

  const int32_t target_sr = segmentation_.meta().sample_rate;
  std::vector<float> resampled;
  const float* audio = samples;
  int32_t audio_n = n;
  if (sample_rate != target_sr) {
    std::string message;
    if (!pa_resample_mono(samples, static_cast<size_t>(n), sample_rate, target_sr,
                          &resampled, &message)) {
      return Status::Fail(kErrInternal, "Audio resampling failed: " + message);
    }
    if (resampled.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
      return Status::Fail(kErrInvalidArgument, "Resampled audio is too long");
    }
    audio = resampled.data();
    audio_n = static_cast<int32_t>(resampled.size());
  }
  if (audio_n <= 0) {
    return Status::Ok();
  }

  const auto& meta = segmentation_.meta();
  std::vector<Int8Matrix> chunk_labels;

  int32_t num_chunks = 1;
  bool has_last = false;
  if (audio_n > meta.window_size) {
    num_chunks = (audio_n - meta.window_size) / meta.window_shift + 1;
    has_last = ((audio_n - meta.window_size) % meta.window_shift) > 0;
  }
  const int32_t total_windows = num_chunks + (has_last ? 1 : 0);
  chunk_labels.reserve(static_cast<size_t>(total_windows));

  auto process_window = [&](const float* ptr) -> Status {
    std::vector<float> logits;
    int32_t frames = 0;
    Status st =
        segmentation_.ForwardWindow(ptr, meta.window_size, &logits, &frames);
    if (!st.ok) {
      return st;
    }
    Int8Matrix labels = segmentation_.powerset().Decode(
        logits.data(), frames, meta.num_classes);
    chunk_labels.push_back(std::move(labels));
    return Status::Ok();
  };

  if (audio_n <= meta.window_size) {
    std::vector<float> buf(static_cast<size_t>(meta.window_size), 0.f);
    std::copy_n(audio, audio_n, buf.begin());
    Status st = process_window(buf.data());
    if (!st.ok) {
      return st;
    }
  } else {
    const float* p = audio;
    for (int32_t i = 0; i < num_chunks; ++i, p += meta.window_shift) {
      Status st = process_window(p);
      if (!st.ok) {
        return st;
      }
    }
    if (has_last) {
      std::vector<float> buf(static_cast<size_t>(meta.window_size), 0.f);
      const int32_t remaining =
          static_cast<int32_t>(audio + audio_n - p);
      std::copy(p, p + remaining, buf.begin());
      Status st = process_window(buf.data());
      if (!st.ok) {
        return st;
      }
    }
  }

  if (chunk_labels.empty()) {
    return Status::Ok();
  }

  if (chunk_labels.size() == 1) {
    Int8Matrix trimmed =
        TrimLabelsForNumSamples(chunk_labels[0], audio_n, meta);
    // Collapse multi-speaker columns to a single speech/silence column.
    Int8Matrix union_labels;
    union_labels.resize(trimmed.rows, 1, 0);
    for (int32_t r = 0; r < trimmed.rows; ++r) {
      int8_t any = 0;
      for (int32_t c = 0; c < trimmed.cols; ++c) {
        if (trimmed.at(r, c) > 0) {
          any = 1;
          break;
        }
      }
      union_labels.at(r, 0) = any;
    }
    auto segments = ComputeResult(union_labels, timeline_config_);
    out->reserve(segments.size());
    for (const auto& seg : segments) {
      PyannoteSpeechSpan span;
      span.start = seg.start;
      span.end = seg.end;
      out->push_back(span);
    }
    return Status::Ok();
  }

  auto speakers_per_frame = ComputeSpeakersPerFrame(chunk_labels, meta);
  Int8Matrix union_labels = SpeechUnionLabels(speakers_per_frame);
  auto segments = ComputeResult(union_labels, timeline_config_);
  out->reserve(segments.size());
  for (const auto& seg : segments) {
    PyannoteSpeechSpan span;
    span.start = seg.start;
    span.end = seg.end;
    out->push_back(span);
  }
  return Status::Ok();
}

}  // namespace sherpaonnx::diarization
