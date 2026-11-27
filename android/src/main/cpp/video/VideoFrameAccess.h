#pragma once

#include <memory>
#include <vector>

#include "VideoTypes.h"
#include "core/FrameLease.h"
#include "decode/DecodeSession.h"

namespace sherpa_onnx {
namespace video {

class VideoEntry;

std::vector<int64_t> SelectPresentationIndices(const Timeline& timeline,
                                               const IterateRequest& req);

class VideoFrameIterator {
 public:
  VideoFrameIterator() = default;
  /**
   * `selected`: presentation indices (SelectPresentationIndices). The
   * iterator keeps their pts at once: in a live buffer that records, a late
   * B-frame moves the frames after it one index up.
   */
  VideoFrameIterator(std::shared_ptr<VideoEntry> entry, IterateRequest req,
                     const std::vector<int64_t>& selected);
  Result<VideoFrameLease> Next();
  bool done() const { return index_ >= static_cast<int64_t>(selectedPts_.size()); }
  int64_t size() const { return static_cast<int64_t>(selectedPts_.size()); }
  int64_t index() const { return index_; }
  int seekCount() const { return seekCount_; }
  /**
   * Whether the decoder that delivered the last frame keeps an HDR transfer
   * curve through its 8-bit output (a midstream fallback replaces it). Before
   * the first frame: the decoder that will deliver it.
   */
  bool KeepsHdrTransfer() const {
    return session_ ? session_->KeepsHdrTransfer() : true;
  }

 private:
  std::shared_ptr<VideoEntry> entry_;
  IterateRequest req_;
  std::vector<int64_t> selectedPts_;  // timeline pts of the selected frames
  int64_t index_ = 0;
  int seekCount_ = 0;
  std::shared_ptr<DecodeSession> session_;
};

class VideoFrameAccess {
 public:
  static Result<VideoFrameLease> Acquire(const std::string& bufferId,
                                         const FrameRequest& req);
  static Result<VideoFrameIterator> Iterate(const std::string& bufferId,
                                            const IterateRequest& req);
};

}  // namespace video
}  // namespace sherpa_onnx
