#include "SegJson.h"

#include "../common/SoJson.h"
#include "../common/SoJsonEscape.h"

#include <sstream>

std::string segment_records_to_json(const std::vector<SegRecord> &segments) {
  std::ostringstream ss;
  ss << "{\"segments\":[";
  for (size_t i = 0; i < segments.size(); ++i) {
    const auto &s = segments[i];
    if (i) ss << ',';
    ss << "{\"id\":\"" << so::SoJsonEscape(s.id) << "\"";
    ss << ",\"kind\":\"" << so::SoJsonEscape(s.kind) << "\"";
    ss << ",\"sourceAudioBufferId\":\"" << so::SoJsonEscape(s.sourceAudioBufferId) << "\"";
    ss << ",\"startSample\":" << s.startSample;
    ss << ",\"endSample\":" << s.endSample;
    ss << ",\"sampleRate\":" << s.sampleRate;
    ss << ",\"durationUs\":" << s.durationUs;
    if (s.hasConfidence) {
      ss << ",\"confidence\":" << s.confidence;
    }
    if (!s.payloadJson.empty()) {
      const size_t pi = s.payloadJson.find_first_not_of(" \t\r\n");
      if (pi != std::string::npos && (s.payloadJson[pi] == '{' || s.payloadJson[pi] == '[')) {
        ss << ",\"payload\":" << s.payloadJson;
      } else {
        ss << ",\"payload\":\"" << so::SoJsonEscape(s.payloadJson) << "\"";
      }
    }
    ss << '}';
  }
  ss << "]}";
  return ss.str();
}

std::vector<SegRecord> segment_records_from_json(const std::string &json) {
  const auto parsed = so::ParseJson(json);
  if (!parsed.ok) return {};
  const auto* segments = parsed.value.find("segments");
  if (!segments || !segments->isArray()) return {};

  std::vector<SegRecord> out;
  out.reserve(segments->array.size());
  for (const auto& item : segments->array) {
    if (!item.isObject()) continue;
    SegRecord record;
    if (const auto* id = item.find("id"); id && id->isString()) record.id = id->string;
    if (const auto* kind = item.find("kind"); kind && kind->isString()) record.kind = kind->string;
    if (record.kind.empty()) record.kind = "speech";
    if (const auto* source = item.find("sourceAudioBufferId"); source && source->isString()) {
      record.sourceAudioBufferId = source->string;
    }
    if (const auto* start = item.find("startSample")) start->readInt(record.startSample);
    if (const auto* end = item.find("endSample")) end->readInt(record.endSample);
    if (const auto* rate = item.find("sampleRate")) rate->readInt(record.sampleRate);
    if (const auto* duration = item.find("durationUs")) duration->readInt64(json, record.durationUs);
    if (const auto* confidence = item.find("confidence"); confidence && confidence->isNumber()) {
      record.hasConfidence = true;
      record.confidence = confidence->number;
    }
    // Keep the source representation, including string quotes and nested whitespace.
    if (const auto* payload = item.find("payload")) record.payloadJson = payload->raw(json);
    out.push_back(std::move(record));
  }
  return out;
}
