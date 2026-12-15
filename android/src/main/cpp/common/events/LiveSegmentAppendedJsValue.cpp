#include "LiveSegmentAppendedJsValue.h"

#include <chrono>
#include <utility>

#include "SegEngine.h"

namespace sherpaonnx {
namespace events {

so::Value BuildLiveSegmentAppendedValue(const std::string& segmentBufferId, const SegRecord& rec,
                                        int segmentIndex, int totalSegments,
                                        const LiveSegmentAnnotation& annotation,
                                        int64_t nowMsIfNoAnnotation) {
  so::Value out = so::Value::MakeMap();
  out.Reserve(14);
  out.Set("segmentBufferId", so::Value::String(segmentBufferId));
  out.Set("segmentId", so::Value::String(rec.id));
  out.Set("kind", so::Value::String(rec.kind));
  out.Set("segmentIndex", so::Value::Int(segmentIndex));
  out.Set("totalSegments", so::Value::Int(totalSegments));
  out.Set("sourceAudioBufferId", so::Value::String(rec.sourceAudioBufferId));
  out.Set("startSample", so::Value::Int(rec.startSample));
  out.Set("endSample", so::Value::Int(rec.endSample));
  out.Set("sampleRate", so::Value::Int(rec.sampleRate));
  out.Set("durationUs", so::Value::Double(static_cast<double>(rec.durationUs)));
  if (annotation.present) {
    out.Set("reason", so::Value::String(annotation.reason));
    out.Set("source", so::Value::String(annotation.source));
    out.Set("createdAtMs", so::Value::Double(static_cast<double>(annotation.createdAtMs)));
  } else {
    out.Set("reason", so::Value::String("manual_commit"));
    out.Set("source", so::Value::String("manual"));
    out.Set("createdAtMs", so::Value::Double(static_cast<double>(nowMsIfNoAnnotation)));
  }
  // A Null entry is not converted: the key is absent without a confidence.
  out.Set("confidence",
          rec.hasConfidence ? so::Value::Double(rec.confidence) : so::Value());
  return out;
}

LiveSegmentAnnotation PeekLiveSegmentAnnotation(const std::string& segmentId) {
  LiveSegmentAnnotation out;
  int segmentIndex = 0;
  out.present = seg_engine_peek_annotation(segmentId, &out.reason, &out.source, &out.createdAtMs,
                                           &segmentIndex);
  return out;
}

int64_t LiveEventNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

}  // namespace events
}  // namespace sherpaonnx
