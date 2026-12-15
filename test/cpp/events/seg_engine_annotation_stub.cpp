#include "seg_engine_annotation_stub.h"

#include <map>
#include <tuple>

#include "SegEngine.h"

namespace {
std::map<std::string, std::tuple<std::string, std::string, int64_t>>& Store() {
  static std::map<std::string, std::tuple<std::string, std::string, int64_t>> store;
  return store;
}
}  // namespace

namespace events_test {
void SetStubAnnotation(const std::string& segmentId, const std::string& reason,
                       const std::string& source, int64_t createdAtMs) {
  Store()[segmentId] = {reason, source, createdAtMs};
}
void ClearStubAnnotations() { Store().clear(); }
}  // namespace events_test

bool seg_engine_peek_annotation(const std::string& segmentId, std::string* reason,
                                std::string* source, int64_t* createdAtMs, int* segmentIndex) {
  auto it = Store().find(segmentId);
  if (it == Store().end()) return false;
  if (reason) *reason = std::get<0>(it->second);
  if (source) *source = std::get<1>(it->second);
  if (createdAtMs) *createdAtMs = std::get<2>(it->second);
  if (segmentIndex) *segmentIndex = 0;
  return true;
}
