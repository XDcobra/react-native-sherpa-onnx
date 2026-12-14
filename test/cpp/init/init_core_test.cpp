// Host tests of the shared init core (common/init/*.h, header-only): the scalar rules, the init
// envelope, the option table, the required-paths message and the re-init registry.
#include "OptionMap.h"
#include "init/SoInitOptionTable.h"
#include "init/SoInitRequest.h"
#include "init/SoInitScalars.h"
#include "init/SoReinit.h"
#include "init/SoRequiredPaths.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace sherpaonnx;
using sherpaonnx::so_init::ClampedNonNegativeFloatOr;
using sherpaonnx::so_init::NonNegativeFloatOr;
using sherpaonnx::so_init::SecondsToMsOr;
using sherpaonnx::so_init::TextOr;
using sherpaonnx::so_init::Trimmed;
using sherpaonnx::so_init::WholeOr;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();
}  // namespace

TEST(InitScalars, TrimAndTextRules) {
  EXPECT_EQ(Trimmed("  a b \t\n"), "a b");
  EXPECT_EQ(Trimmed(" \t "), "");
  EXPECT_EQ(TextOr(std::nullopt, "cpu"), "cpu");
  EXPECT_EQ(TextOr(std::string("   "), "cpu"), "cpu");
  EXPECT_EQ(TextOr(std::string(" coreml "), "cpu"), "coreml");
}

TEST(InitScalars, WholeNumberTable) {
  struct Row {
    std::optional<double> in;
    int32_t minimum;
    int32_t fallback;
    bool ok;
    int32_t expect;
  };
  const std::vector<Row> rows = {
      {std::nullopt, 1, 7, true, 7},         // unset
      {kNaN, 1, 7, true, 7},                 // not finite
      {kInf, 1, 7, true, 7},
      {0.0, 1, 7, true, 7},                  // below the minimum
      {-3.0, 1, 7, true, 7},
      {0.0, 0, 7, true, 0},                  // minimum 0 keeps 0
      {4.0, 1, 7, true, 4},
      {1.5, 1, 7, false, 0},                 // not whole: an error, never rounded
      {0.7, 1, 7, false, 0},                 // not truncated to 0 -> 1 either
      {3e10, 1, 7, false, 0},                // outside 32 bits
  };
  for (const Row& r : rows) {
    int32_t out = -1;
    std::string err;
    const bool ok = WholeOr("numThreads", r.in, r.minimum, r.fallback, &out, &err);
    EXPECT_EQ(ok, r.ok) << (r.in ? *r.in : -999);
    if (r.ok) {
      EXPECT_EQ(out, r.expect);
      EXPECT_TRUE(err.empty());
    } else {
      EXPECT_NE(err.find("'numThreads'"), std::string::npos) << err;
    }
  }
}

TEST(InitScalars, FloatRules) {
  float out = -1;
  std::string err;
  EXPECT_TRUE(NonNegativeFloatOr("dither", -0.5, 0.25f, &out, &err));
  EXPECT_EQ(out, 0.25f);  // negative -> default
  EXPECT_TRUE(ClampedNonNegativeFloatOr("threshold", -0.1, 0.5f, &out, &err));
  EXPECT_EQ(out, 0.f);  // negative -> 0
  EXPECT_TRUE(ClampedNonNegativeFloatOr("threshold", kNaN, 0.5f, &out, &err));
  EXPECT_EQ(out, 0.5f);
  EXPECT_TRUE(ClampedNonNegativeFloatOr("threshold", std::nullopt, 0.5f, &out, &err));
  EXPECT_EQ(out, 0.5f);
  EXPECT_FALSE(ClampedNonNegativeFloatOr("threshold", 1e300, 0.5f, &out, &err));
  EXPECT_NE(err.find("'threshold'"), std::string::npos);
}

TEST(InitScalars, SecondsToWholeMilliseconds) {
  struct Row {
    std::optional<double> seconds;
    bool ok;
    int32_t expect;
  };
  const std::vector<Row> rows = {
      {std::nullopt, true, 5000}, {-1.0, true, 5000}, {kNaN, true, 5000},
      {1.4, true, 1400},          {1.9, true, 1900},  {0.0004, true, 0},
      {0.0006, true, 1},          {1e12, false, 0},
  };
  for (const Row& r : rows) {
    int32_t out = -1;
    std::string err;
    EXPECT_EQ(SecondsToMsOr("maxSpeechDurationS", r.seconds, 5000, &out, &err), r.ok)
        << (r.seconds ? *r.seconds : -999);
    if (r.ok) EXPECT_EQ(out, r.expect);
  }
}

namespace {
OptionMap Strings(std::initializer_list<std::pair<const char*, const char*>> items) {
  OptionMap m;
  for (const auto& kv : items) m[kv.first] = OptionValue::String(kv.second);
  return m;
}
}  // namespace

TEST(InitRequest, EnvelopeTable) {
  struct Row {
    const char* name;
    OptionMap options;
    OptionMap paths;
    bool ok;
    std::string mode;
    std::optional<std::string> modelDir;
    std::optional<std::string> modelType;
    std::optional<std::string> quantization;
    size_t pathCount;
  };
  const std::vector<Row> rows = {
      {"empty", {}, {}, true, "auto", std::nullopt, std::nullopt, std::nullopt, 0},
      {"trim", Strings({{"initMode", " custom "}, {"modelDir", "  /m "}, {"modelType", " ten_vad"}, {"quantization", " int8 "}}),
       {}, true, "custom", "/m", "ten_vad", "int8", 0},
      {"blank is unset", Strings({{"initMode", "  "}, {"modelDir", "   "}, {"modelType", ""}, {"quantization", "\t"}}),
       {}, true, "auto", std::nullopt, std::nullopt, std::nullopt, 0},
      {"paths trimmed and blanks dropped", {}, Strings({{"model", " /a.onnx "}, {"tokens", "   "}}), true, "auto",
       std::nullopt, std::nullopt, std::nullopt, 1},
      {"unknown init mode", Strings({{"initMode", "manual"}}), {}, false, "", std::nullopt, std::nullopt, std::nullopt, 0},
      {"unknown keys are ignored", Strings({{"threshold", "x"}, {"whatever", "y"}}), {}, true, "auto", std::nullopt,
       std::nullopt, std::nullopt, 0},
  };
  for (const Row& r : rows) {
    SoInitRequest q;
    std::string err;
    const bool ok = ParseSoInitRequest(r.options, r.paths, &q, &err);
    ASSERT_EQ(ok, r.ok) << r.name << ": " << err;
    if (!ok) continue;
    EXPECT_EQ(q.initMode, r.mode) << r.name;
    EXPECT_EQ(q.modelDir, r.modelDir) << r.name;
    EXPECT_EQ(q.modelType, r.modelType) << r.name;
    EXPECT_EQ(q.quantization, r.quantization) << r.name;
    EXPECT_EQ(q.modelPaths.size(), r.pathCount) << r.name;
  }
}

TEST(InitRequest, WrongTypesNameTheKey) {
  OptionMap options;
  options["modelDir"] = OptionValue::Number(3);
  SoInitRequest q;
  std::string err;
  EXPECT_FALSE(ParseSoInitRequest(options, {}, &q, &err));
  EXPECT_NE(err.find("'modelDir'"), std::string::npos) << err;

  OptionMap paths;
  paths["model"] = OptionValue::Number(1);
  err.clear();
  EXPECT_FALSE(ParseSoInitRequest({}, paths, &q, &err));
  EXPECT_NE(err.find("modelPaths"), std::string::npos) << err;
  EXPECT_NE(err.find("'model'"), std::string::npos) << err;

  OptionMap unsupported;
  unsupported["quantization"] = OptionValue::Unsupported();
  err.clear();
  EXPECT_FALSE(ParseSoInitRequest(unsupported, {}, &q, &err));
  EXPECT_NE(err.find("unsupported"), std::string::npos) << err;
}

namespace {
struct DemoRequest {
  std::optional<double> threads;
  std::optional<double> ratio;
  std::optional<double> seconds;
  std::optional<bool> debug;
  std::optional<std::string> provider;
};
struct DemoSettings {
  int32_t threads = 0;
  float ratio = 0.f;
  int32_t ms = 0;
  bool debug = true;
  std::string provider;
};
const InitOptRow<DemoRequest, DemoSettings> (&DemoRows())[5] {
  using Q = DemoRequest;
  using S = DemoSettings;
  static const InitOptRow<Q, S> rows[5] = {
      WholeRow<Q, S>("threads", &Q::threads, &S::threads, 1, 2),
      FloatRow<Q, S>(InitOptKind::kClampedNonNegFloat, "ratio", &Q::ratio, &S::ratio, 0.5f),
      SecondsToMsRow<Q, S>("seconds", &Q::seconds, &S::ms, 5000),
      BoolRow<Q, S>("debug", &Q::debug, &S::debug, false),
      TextRow<Q, S>("provider", &Q::provider, &S::provider, "cpu"),
  };
  return rows;
}
}  // namespace

TEST(InitOptionTable, UnsetTakesTheDefaults) {
  DemoRequest q;
  OptionMap map;
  OptionReader r(map);
  ParseInitRows(DemoRows(), r, &q);
  ASSERT_TRUE(r.ok());
  DemoSettings s;
  std::string err;
  ASSERT_TRUE(ResolveInitRows(DemoRows(), q, &s, &err)) << err;
  EXPECT_EQ(s.threads, 2);
  EXPECT_EQ(s.ratio, 0.5f);
  EXPECT_EQ(s.ms, 5000);
  EXPECT_FALSE(s.debug);
  EXPECT_EQ(s.provider, "cpu");
}

TEST(InitOptionTable, SetValuesAndRules) {
  OptionMap map;
  map["threads"] = OptionValue::Number(4);
  map["ratio"] = OptionValue::Number(-1);
  map["seconds"] = OptionValue::Number(1.9);
  map["debug"] = OptionValue::Bool(true);
  map["provider"] = OptionValue::String("  coreml ");
  DemoRequest q;
  OptionReader r(map);
  ParseInitRows(DemoRows(), r, &q);
  ASSERT_TRUE(r.ok());
  DemoSettings s;
  std::string err;
  ASSERT_TRUE(ResolveInitRows(DemoRows(), q, &s, &err)) << err;
  EXPECT_EQ(s.threads, 4);
  EXPECT_EQ(s.ratio, 0.f);
  EXPECT_EQ(s.ms, 1900);
  EXPECT_TRUE(s.debug);
  EXPECT_EQ(s.provider, "coreml");
}

TEST(InitOptionTable, ErrorsNameTheKey) {
  {
    OptionMap map;
    map["threads"] = OptionValue::String("2");  // wrong type
    DemoRequest q;
    OptionReader r(map);
    ParseInitRows(DemoRows(), r, &q);
    EXPECT_FALSE(r.ok());
    EXPECT_NE(r.error().find("'threads'"), std::string::npos);
  }
  {
    OptionMap map;
    map["threads"] = OptionValue::Number(1.5);  // not whole
    DemoRequest q;
    OptionReader r(map);
    ParseInitRows(DemoRows(), r, &q);
    ASSERT_TRUE(r.ok());
    DemoSettings s;
    std::string err;
    EXPECT_FALSE(ResolveInitRows(DemoRows(), q, &s, &err));
    EXPECT_NE(err.find("'threads'"), std::string::npos);
  }
}

TEST(RequiredPaths, MessageShape) {
  EXPECT_EQ(FormatMissingRequiredKeys("VAD Silero VAD", "/m", {"model"}),
            "VAD Silero VAD: missing required paths in /m: model");
  EXPECT_EQ(FormatMissingRequiredKeys("KWS", "custom", {"encoder", "decoder", "joiner"}),
            "KWS: missing required paths in custom: encoder, decoder, joiner");
}

namespace {
struct FakeEngine {
  static inline int live = 0;
  static inline int released = 0;
  bool loaded = false;
  std::string tag;
  FakeEngine() { ++live; }
  ~FakeEngine() { --live; }
  void release() {
    if (loaded) ++released;
    loaded = false;
  }
};
}  // namespace

TEST(Reinit, FirstInitRegistersAndFailedFirstInitLeavesNothing) {
  SoEngineRegistry<FakeEngine> reg;
  std::shared_ptr<FakeEngine> loaded;
  EXPECT_EQ(reg.reinit("a", [](FakeEngine&) { return false; }), SoReinitResult::kFailed);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(reg.reinit("a", [](FakeEngine& e) { e.loaded = true; e.tag = "one"; return true; }, &loaded),
            SoReinitResult::kReady);
  EXPECT_TRUE(reg.registered("a"));
  ASSERT_NE(reg.get("a"), nullptr);
  EXPECT_EQ(reg.get("a")->tag, "one");
  EXPECT_EQ(loaded, reg.get("a"));
}

TEST(Reinit, ReleasesTheOldEngineBeforeTheNewOneLoads) {
  SoEngineRegistry<FakeEngine> reg;
  reg.reinit("a", [](FakeEngine& e) { e.loaded = true; return true; });
  const int releasedBefore = FakeEngine::released;
  int releasedWhenLoading = -1;
  int liveWhenLoading = -1;
  std::shared_ptr<FakeEngine> loaded;
  const auto state = reg.reinit(
      "a",
      [&](FakeEngine& e) {
        releasedWhenLoading = FakeEngine::released;
        liveWhenLoading = FakeEngine::live;
        e.loaded = true;
        return true;
      },
      &loaded);
  EXPECT_EQ(state, SoReinitResult::kReady);
  // The old engine was already released and gone when the new one loaded: only the new object lives.
  EXPECT_EQ(releasedWhenLoading, releasedBefore + 1);
  EXPECT_EQ(liveWhenLoading, 1);
  EXPECT_EQ(reg.get("a"), loaded);
}

TEST(Reinit, FailedReinitLeavesTheIdRegisteredButUninitialized) {
  SoEngineRegistry<FakeEngine> reg;
  reg.reinit("a", [](FakeEngine& e) { e.loaded = true; return true; });
  EXPECT_EQ(reg.reinit("a", [](FakeEngine&) { return false; }), SoReinitResult::kFailed);
  EXPECT_TRUE(reg.registered("a"));
  EXPECT_EQ(reg.get("a"), nullptr);
  EXPECT_EQ(FakeEngine::live, 0);
  // A later init of the same id works again.
  EXPECT_EQ(reg.reinit("a", [](FakeEngine& e) { e.loaded = true; return true; }), SoReinitResult::kReady);
  EXPECT_NE(reg.get("a"), nullptr);
  // Destroy drops the id, an uninitialized one too.
  reg.reinit("a", [](FakeEngine&) { return false; });
  EXPECT_TRUE(reg.registered("a"));
  EXPECT_EQ(reg.remove("a"), nullptr);
  EXPECT_FALSE(reg.registered("a"));
}

TEST(Reinit, DestroyDuringTheLoadReleasesTheNewEngine) {
  SoEngineRegistry<FakeEngine> reg;
  reg.reinit("a", [](FakeEngine& e) { e.loaded = true; return true; });
  const int releasedBefore = FakeEngine::released;
  const auto state = reg.reinit("a", [&](FakeEngine& e) {
    reg.remove("a");
    e.loaded = true;
    return true;
  });
  EXPECT_EQ(state, SoReinitResult::kDestroyed);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(FakeEngine::released, releasedBefore + 2);  // the old one, then the candidate
}

TEST(Reinit, RemoveAllReturnsEverything) {
  SoEngineRegistry<FakeEngine> reg;
  reg.reinit("a", [](FakeEngine& e) { e.loaded = true; return true; });
  reg.reinit("b", [](FakeEngine& e) { e.loaded = true; return true; });
  auto all = reg.removeAll();
  EXPECT_EQ(all.size(), 2u);
  EXPECT_FALSE(reg.registered("a"));
}
