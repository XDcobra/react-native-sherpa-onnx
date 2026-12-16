#include "preview/PreviewOptions.h"

#include "../../common/SoJson.h"

#include <cmath>

#include "codec/CodecTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

constexpr int64_t kDefaultLiveLatencyHeadroomUs = 2'000'000;

const std::string* String(const so::JsonValue* v) {
  return v && v->isString() ? &v->string : nullptr;
}

const double* Number(const so::JsonValue* v) {
  return v && v->isNumber() ? &v->number : nullptr;
}

const bool* Bool(const so::JsonValue* v) {
  return v && v->isBool() ? &v->boolean : nullptr;
}

const so::JsonValue* Field(const so::JsonValue& root, const char* object, const char* key) {
  const auto* parent = root.find(object);
  return parent ? parent->find(key) : nullptr;
}

}  // namespace

AudioDecision DecidePreviewAudio(const VideoBufferInfo& info, bool off) {
  if (off) return AudioDecision::Off;
  if (!info.audio) return AudioDecision::Absent;
  if (!info.audio->decodable) return AudioDecision::Unsupported;
  return AudioDecision::Track;
}

PreviewPlayerOptions ParsePreviewCreateOptions(const std::string& json,
                                               const VideoBufferInfo& info) {
  const auto parsed = so::ParseJson(json, kPreviewOptionsMaxJsonDepth);
  const so::JsonValue empty;
  return ParsePreviewCreateOptions(parsed.ok ? parsed.value : empty, info);
}

PreviewPlayerOptions ParsePreviewCreateOptions(const so::JsonValue& options,
                                               const VideoBufferInfo& info) {
  PreviewPlayerOptions popts;
  const std::string* source = String(Field(options, "audio", "source"));
  const bool audioOff = source != nullptr && *source == "none";
  const bool* required = Bool(Field(options, "audio", "required"));
  popts.controller.isLive = info.kind == VideoKind::Live;
  popts.audioDecision = DecidePreviewAudio(info, audioOff);
  popts.controller.audioOff = audioOff;
  popts.controller.audioRequired = required != nullptr && *required;
  if (const bool* loop = Bool(options.find("loop"))) popts.controller.loop = *loop;
  if (const bool* pob = Bool(options.find("pauseOnBackground"))) {
    popts.controller.pauseOnBackground = *pob;
  }
  if (const bool* muted = Bool(options.find("muted"))) popts.muted = *muted;
  if (const double* volume = Number(options.find("volume"))) {
    popts.volume = static_cast<float>(*volume < 0 ? 0 : (*volume > 1 ? 1 : *volume));
  }
  // Where an offline clip (or a finished live buffer) starts.
  if (const double* startAt = Number(options.find("startAtUs"))) {
    popts.controller.startAtUs = std::llround(*startAt);
  }
  // Where a recording live buffer starts, and how far behind its edge it may play.
  if (const std::string* liveStart = String(Field(options, "live", "startAt"))) {
    popts.controller.liveStartAtEdge = *liveStart != "oldest";
  }
  if (const double* target = Number(Field(options, "live", "targetLatencyMs"))) {
    popts.controller.liveTargetLatencyUs =
        *target < 0 ? 0 : std::llround(*target * 1000.0);
  }
  // Without a maximum, 2 s above the target (3 s at the default 1 s target): a
  // fixed default under a large target would resync on every progress check.
  popts.controller.liveMaxLatencyUs =
      popts.controller.liveTargetLatencyUs + kDefaultLiveLatencyHeadroomUs;
  if (const double* maxLatency = Number(Field(options, "live", "maxLatencyMs"))) {
    const int64_t v = std::llround(*maxLatency * 1000.0);
    if (v > popts.controller.liveTargetLatencyUs) {
      popts.controller.liveMaxLatencyUs = v;
    }
  }
  if (const double* interval = Number(options.find("progressIntervalMs"))) {
    int v = static_cast<int>(*interval);
    if (v < 50) v = 50;
    if (v > 5000) v = 5000;
    popts.progressIntervalMs = v;
  }
  if (const std::string* policy = String(options.find("decodePolicy"))) {
    popts.decodePolicy = sherpa_onnx::codec::ParsePolicy(*policy);
  }
  if (info.audio) {
    popts.codecName = info.audio->codecName.empty()
                          ? AudioCodecName(info.audio->codec)
                          : info.audio->codecName;
  }
  return popts;
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
