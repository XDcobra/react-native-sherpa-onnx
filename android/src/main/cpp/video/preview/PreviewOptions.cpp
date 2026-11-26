#include "preview/PreviewOptions.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include "codec/CodecTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

constexpr int64_t kDefaultLiveLatencyHeadroomUs = 2'000'000;

/** The scalars of a JSON document by dotted path ("audio.source"). */
struct FlatJson {
  std::unordered_map<std::string, std::string> strings;
  std::unordered_map<std::string, double> numbers;
  std::unordered_map<std::string, bool> bools;

  const std::string* String(const char* path) const {
    auto it = strings.find(path);
    return it == strings.end() ? nullptr : &it->second;
  }
  const double* Number(const char* path) const {
    auto it = numbers.find(path);
    return it == numbers.end() ? nullptr : &it->second;
  }
  const bool* Bool(const char* path) const {
    auto it = bools.find(path);
    return it == bools.end() ? nullptr : &it->second;
  }
};

class FlatJsonParser {
 public:
  FlatJsonParser(const std::string& s, FlatJson* out) : s_(s), out_(out) {}

  bool Run() {
    if (!Value(std::string(), 0)) return false;
    Ws();
    return i_ == s_.size();
  }

 private:
  static constexpr int kMaxDepth = 32;

  bool AtEnd() const { return i_ >= s_.size(); }
  char Peek() const { return AtEnd() ? '\0' : s_[i_]; }
  void Ws() {
    while (!AtEnd() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
  }
  bool Literal(const char* word) {
    const size_t n = std::strlen(word);
    if (s_.compare(i_, n, word) != 0) return false;
    i_ += n;
    return true;
  }

  bool String(std::string* out) {
    if (Peek() != '"') return false;
    ++i_;
    while (!AtEnd()) {
      const char c = s_[i_++];
      if (c == '"') return true;
      if (c != '\\') {
        out->push_back(c);
        continue;
      }
      if (AtEnd()) return false;
      const char e = s_[i_++];
      switch (e) {
        case 'n':
          out->push_back('\n');
          break;
        case 't':
          out->push_back('\t');
          break;
        case 'r':
          out->push_back('\r');
          break;
        case 'b':
          out->push_back('\b');
          break;
        case 'f':
          out->push_back('\f');
          break;
        case 'u':
          // No option value needs a \u escape: keep a placeholder.
          if (i_ + 4 > s_.size()) return false;
          i_ += 4;
          out->push_back('?');
          break;
        default:
          out->push_back(e);
          break;
      }
    }
    return false;
  }

  bool Value(const std::string& path, int depth) {
    if (depth > kMaxDepth) return false;
    Ws();
    const char c = Peek();
    if (c == '{') {
      ++i_;
      Ws();
      if (Peek() == '}') {
        ++i_;
        return true;
      }
      while (true) {
        Ws();
        std::string key;
        if (!String(&key)) return false;
        Ws();
        if (Peek() != ':') return false;
        ++i_;
        if (!Value(path.empty() ? key : path + "." + key, depth + 1)) {
          return false;
        }
        Ws();
        if (Peek() == ',') {
          ++i_;
          continue;
        }
        if (Peek() == '}') {
          ++i_;
          return true;
        }
        return false;
      }
    }
    if (c == '[') {
      // No option is a list; the items are read and dropped.
      ++i_;
      Ws();
      if (Peek() == ']') {
        ++i_;
        return true;
      }
      while (true) {
        if (!Value(path + "[]", depth + 1)) return false;
        Ws();
        if (Peek() == ',') {
          ++i_;
          continue;
        }
        if (Peek() == ']') {
          ++i_;
          return true;
        }
        return false;
      }
    }
    if (c == '"') {
      std::string v;
      if (!String(&v)) return false;
      out_->strings[path] = std::move(v);
      return true;
    }
    if (Literal("true")) {
      out_->bools[path] = true;
      return true;
    }
    if (Literal("false")) {
      out_->bools[path] = false;
      return true;
    }
    if (Literal("null")) return true;
    if (AtEnd()) return false;
    const char* begin = s_.c_str() + i_;
    char* end = nullptr;
    const double d = std::strtod(begin, &end);
    if (end == begin) return false;
    i_ += static_cast<size_t>(end - begin);
    out_->numbers[path] = d;
    return true;
  }

  const std::string& s_;
  FlatJson* out_;
  size_t i_ = 0;
};

}  // namespace

AudioDecision DecidePreviewAudio(const VideoBufferInfo& info, bool off) {
  if (off) return AudioDecision::Off;
  if (!info.audio) return AudioDecision::Absent;
  if (!info.audio->decodable) return AudioDecision::Unsupported;
  return AudioDecision::Track;
}

PreviewPlayerOptions ParsePreviewCreateOptions(const std::string& json,
                                               const VideoBufferInfo& info) {
  FlatJson o;
  FlatJson parsed;
  if (FlatJsonParser(json, &parsed).Run()) o = std::move(parsed);

  PreviewPlayerOptions popts;
  const std::string* source = o.String("audio.source");
  const bool audioOff = source != nullptr && *source == "none";
  const bool* required = o.Bool("audio.required");
  popts.controller.isLive = info.kind == VideoKind::Live;
  popts.audioDecision = DecidePreviewAudio(info, audioOff);
  popts.controller.audioOff = audioOff;
  popts.controller.audioRequired = required != nullptr && *required;
  if (const bool* loop = o.Bool("loop")) popts.controller.loop = *loop;
  if (const bool* pob = o.Bool("pauseOnBackground")) {
    popts.controller.pauseOnBackground = *pob;
  }
  if (const bool* muted = o.Bool("muted")) popts.muted = *muted;
  if (const double* volume = o.Number("volume")) {
    popts.volume = static_cast<float>(*volume < 0 ? 0 : (*volume > 1 ? 1 : *volume));
  }
  // Where an offline clip (or a finished live buffer) starts.
  if (const double* startAt = o.Number("startAtMs")) {
    popts.controller.startAtUs = std::llround(*startAt * 1000.0);
  }
  // Where a recording live buffer starts, and how far behind its edge it may play.
  if (const std::string* liveStart = o.String("live.startAt")) {
    popts.controller.liveStartAtEdge = *liveStart != "oldest";
  }
  if (const double* target = o.Number("live.targetLatencyMs")) {
    popts.controller.liveTargetLatencyUs =
        *target < 0 ? 0 : std::llround(*target * 1000.0);
  }
  // Without a maximum, 2 s above the target (3 s at the default 1 s target): a
  // fixed default under a large target would resync on every progress check.
  popts.controller.liveMaxLatencyUs =
      popts.controller.liveTargetLatencyUs + kDefaultLiveLatencyHeadroomUs;
  if (const double* maxLatency = o.Number("live.maxLatencyMs")) {
    const int64_t v = std::llround(*maxLatency * 1000.0);
    if (v > popts.controller.liveTargetLatencyUs) {
      popts.controller.liveMaxLatencyUs = v;
    }
  }
  if (const double* interval = o.Number("progressIntervalMs")) {
    int v = static_cast<int>(*interval);
    if (v < 50) v = 50;
    if (v > 5000) v = 5000;
    popts.progressIntervalMs = v;
  }
  if (const std::string* policy = o.String("decodePolicy")) {
    popts.decodePolicy = sherpa_onnx::codec::ParsePolicy(*policy);
  }
  // Test-only (the example's device checks): not part of the documented options.
  if (const double* failAfter = o.Number("__testFaults.audioOutputFailAfterMs")) {
    if (std::isfinite(*failAfter) && *failAfter > 0) {
      popts.testAudioOutputFailAfterMs = static_cast<int64_t>(*failAfter);
    }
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
