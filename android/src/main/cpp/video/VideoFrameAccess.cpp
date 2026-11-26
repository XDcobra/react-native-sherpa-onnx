#include "VideoFrameAccess.h"

#include <algorithm>
#include <cstdint>

#include "VideoLog.h"
#include "VideoRegistry.h"
#include "decode/ThinningPlanner.h"
#include "live/LiveVideoEntry.h"

namespace sherpa_onnx {
namespace video {

namespace {

/**
 * A decoder that lost its session again right after being opened is not recoverable
 * here; report it with a VIDEO_DECODE_* code instead of the decoder's internal one.
 */
void ExplainLostSession(Result<VideoFrameLease>* r) {
  if (!r->ok() && IsDecoderSessionLost(r->status)) {
    r->status = Status::Fail(
        kErrDecodeFailed,
        "the decoder session was lost and opening it again did not help: " +
            r->status.errorMessage);
  }
}

}  // namespace

std::vector<int64_t> SelectPresentationIndices(const Timeline& timeline,
                                               const IterateRequest& req) {
  std::vector<int64_t> out;
  const int64_t n = timeline.frameCount();
  if (n <= 0) {
    return out;
  }
  // Time range rule: a frame belongs to [startUs, endUs) when its midpoint
  // does (Timeline::FirstSampleAtOrAfterMid). Neighboring ranges tile the
  // clip without overlap or gap and the frame count equals the range length
  // in whole frames. endUs < 0 means "to the last frame". A non-empty range
  // that holds no midpoint (shorter than a frame) yields the frame covering
  // startUs, so the iterator is never empty.
  const int64_t first = timeline.FirstSampleAtOrAfterMid(req.startUs);
  const int64_t past =
      req.endUs < 0 ? n : timeline.FirstSampleAtOrAfterMid(req.endUs);
  int64_t start = first;
  int64_t end = past - 1;
  if (end < start || start >= n) {
    start = timeline.SampleAtPts(req.startUs);
    end = start;
  }
  // Samplers that pick a frame per time step (fps, stride, times) pick the
  // frame covering each time, so they filter against the covering frames of
  // the two bounds.
  int64_t timedStart = timeline.SampleAtPts(req.startUs);
  int64_t timedEnd = req.endUs < 0 ? n - 1 : timeline.SampleAtPts(req.endUs);
  if (timedEnd < timedStart) {
    timedEnd = timedStart;
  }
  auto push = [&](int64_t i) {
    if (i >= start && i <= end) {
      out.push_back(i);
    }
  };
  auto pushTimed = [&](int64_t i) {
    if (i >= timedStart && i <= timedEnd) {
      out.push_back(i);
    }
  };
  switch (req.sampling) {
    case SamplingMode::Keyframes: {
      SampleEntry s;
      for (int64_t i = start; i <= end; ++i) {
        if (timeline.Get(i, &s).ok && (s.flags & kSampleKey)) {
          out.push_back(i);
        }
      }
      break;
    }
    case SamplingMode::Fps: {
      if (req.fps <= 0) {
        break;
      }
      const int64_t strideUs = static_cast<int64_t>(1000000.0 / req.fps);
      int64_t t = timeline.startUs();
      if (req.startUs > t) {
        t = req.startUs;
      }
      const int64_t tEnd = req.endUs < 0 ? timeline.endUs() : req.endUs;
      while (t <= tEnd) {
        pushTimed(timeline.SampleAtPts(t));
        t += strideUs;
      }
      break;
    }
    case SamplingMode::StrideUs: {
      int64_t t = req.startUs;
      const int64_t tEnd = req.endUs < 0 ? timeline.endUs() : req.endUs;
      const int64_t stride = req.strideUs > 0 ? req.strideUs : 33333;
      while (t <= tEnd) {
        pushTimed(timeline.SampleAtPts(t));
        t += stride;
      }
      break;
    }
    case SamplingMode::Uniform: {
      const int c = req.uniformCount > 0 ? req.uniformCount : 1;
      if (end == start) {
        out.push_back(start);
        break;
      }
      for (int i = 0; i < c; ++i) {
        const int64_t idx =
            start + (end - start) * i / (c > 1 ? (c - 1) : 1);
        push(idx);
      }
      break;
    }
    case SamplingMode::Times:
      // The frame nearest to each time (the midpoint rule of a range), so a
      // time rounded to whole milliseconds lands on the frame it names. A
      // time outside the clip keeps the covering lookup and its range check.
      for (int64_t t : req.timesUs) {
        const int64_t covering = timeline.SampleAtPts(t);
        if (covering < 0) {
          pushTimed(covering);
          continue;
        }
        pushTimed(std::min(timeline.FirstSampleAtOrAfterMid(t), n - 1));
      }
      break;
    case SamplingMode::All:
    default:
      for (int64_t i = start; i <= end; ++i) {
        out.push_back(i);
      }
      break;
  }
  return out;
}

VideoFrameIterator::VideoFrameIterator(std::shared_ptr<VideoEntry> entry,
                                       IterateRequest req,
                                       const std::vector<int64_t>& selected)
    : entry_(std::move(entry)), req_(std::move(req)) {
  if (entry_) {
    const Timeline* tl = entry_->timeline();
    selectedPts_.reserve(selected.size());
    for (int64_t pres : selected) {
      SampleEntry s;
      // An index past the timeline stays a miss (Next reports it).
      selectedPts_.push_back(tl && tl->Get(pres, &s).ok ? s.ptsUs : INT64_MIN);
    }
    session_ = entry_->StickySession();
  }
}

Result<VideoFrameLease> VideoFrameIterator::Next() {
  Result<VideoFrameLease> r;
  if (entry_ == nullptr) {
    r.status = Status::Fail(kErrFrameOutOfRange, "iterator done");
    return r;
  }
  if (session_ == nullptr) {
    r.status = entry_->lastStickyError().ok
                   ? Status::Fail(kErrDecoderUnavailable, "session")
                   : entry_->lastStickyError();
    VIDEO_LOGE("video.iterate no-session code=%s msg=%s reason=%s",
               r.status.errorCode.c_str(), r.status.errorMessage.c_str(),
               r.status.codecReason.c_str());
    return r;
  }
  if (done()) {
    r.status = Status::Fail(kErrFrameOutOfRange, "iterator done");
    return r;
  }
  const int64_t pts = selectedPts_[static_cast<size_t>(index_++)];
  if (entry_->timeline() == nullptr || pts == INT64_MIN) {
    r.status = Status::Fail(kErrFrameOutOfRange, "sample");
    return r;
  }
  FrameRequest fr;
  fr.ptsUs = pts;
  fr.mode = SeekMode::Accurate;
  fr.format = req_.format;
  fr.maxSide = req_.maxSide;
  fr.applyTransform = req_.applyTransform;
  fr.packed = req_.packed;
  fr.retainInCache = req_.retainInCache;
  const int flushesBefore = session_->flushCount();
  auto lease = session_->SeekAndAcquire(fr);
  if (!lease.ok() && entry_->TryReopenAfterSessionLoss(&lease.status)) {
    session_ = entry_->StickySession();
    if (session_) {
      lease = session_->SeekAndAcquire(fr);
    }
  }
  if (!lease.ok() && entry_->TryMidstreamSoftwareFallback(&lease.status)) {
    session_ = entry_->StickySession();
    if (session_) {
      lease = session_->SeekAndAcquire(fr);
    }
  }
  ExplainLostSession(&lease);
  if (session_ && session_->flushCount() > flushesBefore) {
    ++seekCount_;
  } else if (index_ == 1) {
    ++seekCount_;
  }
  return lease;
}

Result<VideoFrameLease> VideoFrameAccess::Acquire(const std::string& bufferId,
                                                  const FrameRequest& req) {
  Result<VideoFrameLease> r;
  auto e = VideoRegistry::Instance().Get(bufferId);
  if (!e) {
    r.status = Status::Fail(kErrBufferNotFound, bufferId);
    return r;
  }
  if (auto live = std::dynamic_pointer_cast<LiveVideoEntry>(e)) {
    if (live->state() == VideoBufferState::Recording &&
        req.mode == SeekMode::Accurate) {
      // live random Get is allowed; iterator is preferred.
    }
  }
  auto sess = e->StickySession();
  if (!sess) {
    r.status = e->lastStickyError().ok
                   ? Status::Fail(kErrDecoderUnavailable, "session")
                   : e->lastStickyError();
    return r;
  }
  auto lease = sess->SeekAndAcquire(req);
  if (!lease.ok() && e->TryReopenAfterSessionLoss(&lease.status)) {
    sess = e->StickySession();
    if (sess) {
      lease = sess->SeekAndAcquire(req);
    }
  }
  if (!lease.ok() && e->TryMidstreamSoftwareFallback(&lease.status)) {
    sess = e->StickySession();
    if (sess) {
      lease = sess->SeekAndAcquire(req);
    }
  }
  ExplainLostSession(&lease);
  return lease;
}

Result<VideoFrameIterator> VideoFrameAccess::Iterate(
    const std::string& bufferId, const IterateRequest& req) {
  Result<VideoFrameIterator> r;
  auto e = VideoRegistry::Instance().Get(bufferId);
  if (!e || e->timeline() == nullptr) {
    r.status = Status::Fail(kErrBufferNotFound, bufferId);
    return r;
  }
  auto selected = SelectPresentationIndices(*e->timeline(), req);
  r.value = VideoFrameIterator(e, req, std::move(selected));
  return r;
}

}  // namespace video
}  // namespace sherpa_onnx
