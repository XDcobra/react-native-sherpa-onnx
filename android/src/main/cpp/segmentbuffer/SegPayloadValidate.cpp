#include "../common/SoJson.h"
#include "SegPayloadValidate.h"

#include <string>
#include <unordered_set>

namespace {

const char *kSourceError =
    "SEGMENT_INVALID_ARGUMENT: speech payload.source must be one of vad, stt, tts, sid, "
    "pyannote, languageId, audioTagging, manual";

const std::unordered_set<std::string> kAnnotationKeys = {
    "__annotationReason",
    "__annotationSource",
    "__annotationCreatedAtMs",
};

std::unordered_set<std::string> allowedKeysForSource(const std::string &source) {
  std::unordered_set<std::string> keys = kAnnotationKeys;
  keys.insert("source");
  if (source == "vad") {
    keys.insert({"engine", "decision", "score"});
  } else if (source == "stt") {
    keys.insert({"transcript", "tokenCount", "isFinal"});
  } else if (source == "tts") {
    keys.insert({"text", "chunkIndex", "isFinalChunk"});
  } else if (source == "sid") {
    keys.insert("speakerName");
  } else if (source == "languageId") {
    keys.insert({"lang", "confidence"});
  } else if (source == "audioTagging") {
    keys.insert({"primaryName", "events"});
  } else if (source == "pyannote" || source == "manual") {
    // source + annotations only
  } else {
    keys.clear();
  }
  return keys;
}

void setError(std::string *error, const std::string &msg) {
  if (error) *error = msg;
}

}  // namespace

bool seg_validate_speech_payload_json(const std::string &payloadJson, std::string *error) {
  const auto parsed = so::ParseJson(payloadJson);
  if (!parsed.ok || !parsed.value.isObject()) {
    setError(error, "SEGMENT_INVALID_ARGUMENT: speech payload is required and must include source");
    return false;
  }
  const auto& fields = parsed.value;
  const auto* sourceField = fields.find("source");
  if (!sourceField || !sourceField->isString() || sourceField->string.empty()) {
    setError(error, kSourceError);
    return false;
  }
  const auto& source = sourceField->string;

  auto allowed = allowedKeysForSource(source);
  if (allowed.empty()) {
    setError(error, kSourceError);
    return false;
  }

  for (const auto &kv : fields.members) {
    if (allowed.find(kv.first) == allowed.end()) {
      setError(error, "SEGMENT_INVALID_ARGUMENT: speech payload." + kv.first +
                          " is not allowed for source=" + source);
      return false;
    }
  }

  if (source == "vad") {
    const auto* eng = fields.find("engine");
    if (eng) {
      if (!eng->isString() || eng->string != "vad") {
        setError(error, "SEGMENT_INVALID_ARGUMENT: speech payload.engine must be vad");
        return false;
      }
    }
    const auto* dec = fields.find("decision");
    if (dec) {
      if (!dec->isString() || dec->string != "model") {
        setError(error, "SEGMENT_INVALID_ARGUMENT: speech payload.decision must be model");
        return false;
      }
    }
  }

  if (source == "sid") {
    const auto* sn = fields.find("speakerName");
    if (!sn) {
      setError(error,
               "SEGMENT_INVALID_ARGUMENT: speech payload.speakerName is required for source=sid "
               "(string or null)");
      return false;
    }
    if (!(sn->isNull() || sn->isString())) {
      setError(error, "SEGMENT_INVALID_ARGUMENT: speech payload.speakerName must be a string or null");
      return false;
    }
  }

  if (source == "languageId") {
    const auto* langIt = fields.find("lang");
    if (!langIt || !langIt->isString() || langIt->string.empty()) {
      setError(error,
               "SEGMENT_INVALID_ARGUMENT: speech payload.lang is required for source=languageId "
               "(non-empty string)");
      return false;
    }
    const auto* conf = fields.find("confidence");
    if (conf && !conf->isNull()) {
      if (!conf->isNumber()) {
        setError(error,
                 "SEGMENT_INVALID_ARGUMENT: speech payload.confidence must be a finite number when "
                 "provided");
        return false;
      }
    }
  }

  if (source == "audioTagging") {
    const auto* pn = fields.find("primaryName");
    if (pn && !pn->isNull()) {
      if (!pn->isString()) {
        setError(error,
                 "SEGMENT_INVALID_ARGUMENT: speech payload.primaryName must be a string when "
                 "provided");
        return false;
      }
    }
    const auto* ev = fields.find("events");
    if (ev && !ev->isNull()) {
      if (!ev->isArray()) {
        setError(error,
                 "SEGMENT_INVALID_ARGUMENT: speech payload.events must be an array when provided");
        return false;
      }
    }
  }

  return true;
}
