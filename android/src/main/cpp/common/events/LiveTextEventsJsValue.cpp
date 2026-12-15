#include "LiveTextEventsJsValue.h"

namespace sherpaonnx {
namespace events {

so::Value BuildLiveTextSegmentAppendedValue(const std::string& liveBufferId,
                                            const std::string& source, int segmentIndex,
                                            int utf16Length, int totalSegments) {
  so::Value out = so::Value::MakeMap();
  out.Reserve(5);
  out.Set("liveBufferId", so::Value::String(liveBufferId));
  out.Set("totalSegments", so::Value::Int(totalSegments));
  out.Set("source", so::Value::String(source));
  out.Set("segmentIndex", so::Value::Int(segmentIndex));
  out.Set("utf16Length", so::Value::Int(utf16Length));
  return out;
}

so::Value BuildLiveTextPartialValue(const std::string& liveBufferId, const std::string& source,
                                    int utf16Length, int64_t revision) {
  so::Value out = so::Value::MakeMap();
  out.Reserve(4);
  out.Set("liveBufferId", so::Value::String(liveBufferId));
  out.Set("source", so::Value::String(source));
  out.Set("utf16Length", so::Value::Int(utf16Length));
  out.Set("revision", so::Value::Int(revision));
  return out;
}

}  // namespace events
}  // namespace sherpaonnx
