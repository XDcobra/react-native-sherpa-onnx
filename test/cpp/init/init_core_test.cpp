// Host tests of the shared init core (common/init/*.h, header-only): the one scalar rule layer,
// the init envelope, the option table, the error kinds and the code row, the required-paths
// message and the lease registry (with threaded tests of its concurrency rules).
#include "OptionMap.h"
#include "SoStartReservations.h"
#include "init/SoEngineRegistry.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"
#include "init/SoInitErrors.h"
#include "init/SoInitOptionTable.h"
#include "init/SoInitRequest.h"
#include "init/SoInitScalars.h"
#include "init/SoRequiredPaths.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <cmath>
#include <future>
#include <stdexcept>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using sherpaonnx::ApplyDeferredDefaults;
using sherpaonnx::FormatMissingRequiredKeys;
using sherpaonnx::OptionMap;
using sherpaonnx::OptionReader;
using sherpaonnx::OptionValue;
using sherpaonnx::ParseSoInitRequest;
using sherpaonnx::ReadInitRows;
using sherpaonnx::SoCheckInstanceId;
using sherpaonnx::SoEngineRegistry;
using sherpaonnx::SoInitDeferred;
using sherpaonnx::SoNoQuiesce;
using sherpaonnx::SoReinitGuarded;
using sherpaonnx::SoInitError;
using sherpaonnx::SoInitErrorKind;
using sherpaonnx::SoInitMode;
using sherpaonnx::SoInitRequest;
using sherpaonnx::SoInitRows;
using sherpaonnx::SoModuleCodes;
using sherpaonnx::SoRegistryError;
using sherpaonnx::SoRegistryStatus;
using sherpaonnx::so_init::FloatOr;
using sherpaonnx::so_init::NonNegativeFloatOr;
using sherpaonnx::so_init::SecondsOr;
using sherpaonnx::so_init::TextOr;
using sherpaonnx::so_init::Trimmed;
using sherpaonnx::so_init::WholeOr;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

OptionMap Opts(std::initializer_list<std::pair<const char*, OptionValue>> items) {
  OptionMap m;
  for (const auto& kv : items) m[kv.first] = kv.second;
  return m;
}
OptionValue S(const char* v) { return OptionValue::String(v); }
OptionValue N(double v) { return OptionValue::Number(v); }
}  // namespace

// ---- the one scalar rule layer ----------------------------------------------------------------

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
    bool ok;
    int32_t expect;
  };
  const std::vector<Row> rows = {
      {std::nullopt, 1, true, 7},  // unset
      {0.0, 1, true, 7},           // below the minimum
      {-3.0, 1, true, 7},
      {0.0, 0, true, 0},           // minimum 0 keeps 0
      {4.0, 1, true, 4},
      {1.5, 1, false, 0},          // not whole: an error, never rounded
      {0.7, 1, false, 0},          // not truncated to 0 -> 1 either
      {3e10, 1, false, 0},         // outside 32 bits
      {kNaN, 1, false, 0},         // not finite: the one non-finite rule (an error)
      {kInf, 1, false, 0},
  };
  for (const Row& r : rows) {
    int32_t out = -1;
    std::string err;
    const bool ok = WholeOr("numThreads", r.in, r.minimum, 7, &out, &err);
    EXPECT_EQ(ok, r.ok) << (r.in ? *r.in : -999);
    if (r.ok) {
      EXPECT_EQ(out, r.expect);
      EXPECT_TRUE(err.empty());
    } else {
      EXPECT_NE(err.find("'numThreads'"), std::string::npos) << err;
    }
  }
}

TEST(InitScalars, FloatAndSecondsRules) {
  float out = -1;
  std::string err;
  EXPECT_TRUE(NonNegativeFloatOr("dither", -0.5, 0.25f, &out, &err));
  EXPECT_EQ(out, 0.25f);  // negative -> default
  EXPECT_TRUE(FloatOr("score", -2.0, 1.f, &out, &err));
  EXPECT_EQ(out, -2.f);  // negative kept
  EXPECT_FALSE(FloatOr("score", 1e300, 1.f, &out, &err));
  EXPECT_EQ(err, "option 'score' is outside the float range");
  EXPECT_FALSE(FloatOr("score", kNaN, 1.f, &out, &err));
  EXPECT_EQ(err, "option 'score' must be a finite number");
  EXPECT_TRUE(SecondsOr("rule", 1500.0, 2.f, false, &out, &err));
  EXPECT_FLOAT_EQ(out, 1.5f);
  EXPECT_TRUE(SecondsOr("rule", 0.0, 2.f, /*zeroIsUnset=*/true, &out, &err));
  EXPECT_FLOAT_EQ(out, 2.f);
  EXPECT_FALSE(SecondsOr("rule", kInf, 2.f, false, &out, &err));
  EXPECT_EQ(err, "option 'rule' must be a finite number");
}

TEST(InitScalars, OptionReaderUsesTheSameMessages) {
  const OptionMap m = Opts({{"a", N(1.5)}, {"b", N(kNaN)}, {"c", N(-1)}, {"d", N(1e300)}});
  {
    OptionReader r(m);
    EXPECT_FALSE(r.int32("a").has_value());
    EXPECT_EQ(r.error(), "option 'a' must be a whole number in the 32-bit range");
    EXPECT_EQ(r.errorKey(), "a");
  }
  {
    OptionReader r(m);
    EXPECT_FALSE(r.float32("b").has_value());
    EXPECT_EQ(r.error(), "option 'b' must be a finite number");
  }
  {
    OptionReader r(m);
    EXPECT_FALSE(r.int32("c", /*nonNegative=*/true).has_value());
    EXPECT_EQ(r.error(), "option 'c' must not be negative");
    EXPECT_FALSE(r.float32("b").has_value());
    EXPECT_EQ(r.errorKey(), "c");  // the first failure is the one kept
  }
  {
    OptionReader r(m);
    EXPECT_FALSE(r.float32("d").has_value());
    EXPECT_EQ(r.error(), "option 'd' is outside the float range");
  }
}

// ---- envelope -----------------------------------------------------------------------------------

TEST(InitRequest, EnvelopeTable) {
  struct Row {
    const char* name;
    OptionMap options;
    OptionMap paths;
    bool ok;
    SoInitMode mode;
    std::optional<std::string> modelDir;
    std::optional<std::string> modelType;
    std::optional<std::string> quantization;
    size_t pathCount;
  };
  const std::vector<Row> rows = {
      {"empty", {}, {}, true, SoInitMode::kAuto, std::nullopt, std::nullopt, std::nullopt, 0},
      {"trim",
       Opts({{"initMode", S(" custom ")}, {"modelDir", S("  /m ")}, {"modelType", S(" ten_vad")},
             {"quantization", S(" int8 ")}}),
       {}, true, SoInitMode::kCustom, "/m", "ten_vad", "int8", 0},
      {"blank is unset",
       Opts({{"initMode", S("  ")}, {"modelDir", S("   ")}, {"modelType", S("")}, {"quantization", S("\t")}}), {},
       true, SoInitMode::kAuto, std::nullopt, std::nullopt, std::nullopt, 0},
      {"paths trimmed and blanks dropped", {}, Opts({{"model", S(" /a.onnx ")}, {"tokens", S("   ")}}), true,
       SoInitMode::kAuto, std::nullopt, std::nullopt, std::nullopt, 1},
      {"unknown init mode", Opts({{"initMode", S("manual")}}), {}, false, SoInitMode::kAuto, std::nullopt,
       std::nullopt, std::nullopt, 0},
      {"unknown keys are ignored", Opts({{"threshold", S("x")}, {"whatever", S("y")}}), {}, true, SoInitMode::kAuto,
       std::nullopt, std::nullopt, std::nullopt, 0},
  };
  for (const Row& r : rows) {
    SoInitRequest q;
    const SoInitError e = ParseSoInitRequest(r.options, r.paths, &q);
    ASSERT_EQ(!e.failed(), r.ok) << r.name << ": " << e.message;
    if (e.failed()) {
      EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
      EXPECT_EQ(e.key, "initMode");
      continue;
    }
    EXPECT_EQ(q.initMode, r.mode) << r.name;
    EXPECT_EQ(q.modelDir, r.modelDir) << r.name;
    EXPECT_EQ(q.modelType, r.modelType) << r.name;
    EXPECT_EQ(q.quantization, r.quantization) << r.name;
    EXPECT_EQ(q.modelPaths.size(), r.pathCount) << r.name;
  }
}

TEST(InitRequest, WrongTypesNameTheKey) {
  SoInitRequest q;
  SoInitError e = ParseSoInitRequest(Opts({{"modelDir", N(3)}}), {}, &q);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "modelDir");
  EXPECT_EQ(e.message, "option 'modelDir' must be a string");

  e = ParseSoInitRequest({}, Opts({{"model", N(1)}}), &q);
  EXPECT_EQ(e.key, "modelPaths");
  EXPECT_EQ(e.message, "modelPaths: option 'model' must be a string");

  e = ParseSoInitRequest(Opts({{"quantization", OptionValue::Unsupported()}}), {}, &q);
  EXPECT_EQ(e.message, "option 'quantization' has an unsupported value type");
}

// ---- option table --------------------------------------------------------------------------------

namespace {
struct DemoConfig {
  int32_t threads = -1;
  int32_t window = -1;
  int32_t silenceMs = -1;
  float threshold = -1.f;
  bool debug = true;
  std::string provider;
};
struct DemoCtx {
  bool large = false;
};
int32_t DemoWindow(const DemoCtx& ctx) { return ctx.large ? 1024 : 256; }

using DemoRows = SoInitRows<DemoConfig, DemoCtx>;
constexpr DemoRows::Row kDemoRows[] = {
    DemoRows::NumThreads(&DemoConfig::threads, 2),
    DemoRows::Provider(&DemoConfig::provider, "cpu"),
    DemoRows::Debug(&DemoConfig::debug, false),
    DemoRows::NonNegativeFloat("threshold", &DemoConfig::threshold, 0.5f),
    DemoRows::NonNegativeWhole("silenceMs", &DemoConfig::silenceMs, 250),
    DemoRows::CountOf("window", &DemoConfig::window, 1, &DemoWindow),
};
static_assert(sizeof(kDemoRows) / sizeof(kDemoRows[0]) == 6, "the table size is deduced");
}  // namespace

TEST(InitOptionTable, UnsetTakesTheDefaultsAndDefersTheContextDefault) {
  DemoConfig c;
  SoInitDeferred deferred = 0;
  ASSERT_FALSE(ReadInitRows(kDemoRows, {}, &c, &deferred).failed());
  EXPECT_EQ(c.threads, 2);
  EXPECT_EQ(c.provider, "cpu");
  EXPECT_FALSE(c.debug);
  EXPECT_FLOAT_EQ(c.threshold, 0.5f);
  EXPECT_EQ(c.silenceMs, 250);
  EXPECT_EQ(c.window, -1);  // left for the context
  EXPECT_NE(deferred, 0u);
  ApplyDeferredDefaults(kDemoRows, deferred, DemoCtx{true}, &c);
  EXPECT_EQ(c.window, 1024);
}

TEST(InitOptionTable, SetValuesWriteStraightIntoTheConfig) {
  DemoConfig c;
  SoInitDeferred deferred = 0;
  const OptionMap m = Opts({{"numThreads", N(0)}, {"provider", S(" xnnpack ")}, {"debug", OptionValue::Bool(true)},
                            {"threshold", N(0)}, {"silenceMs", N(0)}, {"window", N(512)}});
  ASSERT_FALSE(ReadInitRows(kDemoRows, m, &c, &deferred).failed());
  EXPECT_EQ(c.threads, 2);  // a count below its minimum takes the default
  EXPECT_EQ(c.provider, "xnnpack");
  EXPECT_TRUE(c.debug);
  EXPECT_FLOAT_EQ(c.threshold, 0.f);
  EXPECT_EQ(c.silenceMs, 0);
  EXPECT_EQ(c.window, 512);
  EXPECT_EQ(deferred, 0u);
  ApplyDeferredDefaults(kDemoRows, deferred, DemoCtx{true}, &c);
  EXPECT_EQ(c.window, 512);  // a set value is never replaced by the context default
}

TEST(InitOptionTable, ErrorsNameTheKey) {
  struct Row {
    OptionMap options;
    const char* key;
    const char* message;
  };
  const std::vector<Row> rows = {
      {Opts({{"numThreads", N(1.5)}}), "numThreads", "option 'numThreads' must be a whole number in the 32-bit range"},
      {Opts({{"threshold", N(-0.1)}}), "threshold", "option 'threshold' must not be negative"},
      {Opts({{"silenceMs", N(-1)}}), "silenceMs", "option 'silenceMs' must not be negative"},
      {Opts({{"window", N(kNaN)}}), "window", "option 'window' must be a finite number"},
      {Opts({{"debug", S("true")}}), "debug", "option 'debug' must be a boolean"},
      {Opts({{"provider", OptionValue::Unsupported()}}), "provider", "option 'provider' has an unsupported value type"},
  };
  for (const Row& r : rows) {
    DemoConfig c;
    SoInitDeferred deferred = 0;
    const SoInitError e = ReadInitRows(kDemoRows, r.options, &c, &deferred);
    EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption) << r.key;
    EXPECT_EQ(e.key, r.key);
    EXPECT_EQ(e.message, r.message);
  }
}

// A signed float row (scores that keep negative values) and a seconds-from-ms row (rule times).
namespace {
struct SignedConfig {
  float score = 0.f;
  float trailing = 0.f;
  float utterance = 0.f;
  float hold = 0.f;
};
using SignedRows = SoInitRows<SignedConfig, int>;
constexpr SignedRows::Row kSignedRows[] = {
    SignedRows::Float("score", &SignedConfig::score, 1.5f),
    SignedRows::SecondsFromMs("trailingMs", &SignedConfig::trailing, 2.4f, /*zeroIsUnset=*/true),
    SignedRows::SecondsFromMs("utteranceMs", &SignedConfig::utterance, 0.f, /*zeroIsUnset=*/false),
    SignedRows::NonNegativeSecondsFromMs("holdMs", &SignedConfig::hold, 0.5f),
};
}  // namespace

TEST(InitOptionTable, FloatRowKeepsNegativeValuesAndRejectsNonFinite) {
  SignedConfig c;
  SoInitDeferred deferred = 0;
  ASSERT_FALSE(ReadInitRows(kSignedRows, {}, &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.score, 1.5f);
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"score", N(-2.5)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.score, -2.5f);
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"score", N(0)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.score, 0.f);
  SoInitError e = ReadInitRows(kSignedRows, Opts({{"score", N(kNaN)}}), &c, &deferred);
  EXPECT_EQ(e.key, "score");
  EXPECT_EQ(e.message, "option 'score' must be a finite number");
  e = ReadInitRows(kSignedRows, Opts({{"score", N(1e39)}}), &c, &deferred);
  EXPECT_EQ(e.message, "option 'score' is outside the float range");
  e = ReadInitRows(kSignedRows, Opts({{"score", S("1")}}), &c, &deferred);
  EXPECT_EQ(e.message, "option 'score' must be a number");
}

TEST(InitOptionTable, SecondsFromMsRowConvertsOnceAndTakesTheDefaultWhereUnset) {
  SignedConfig c;
  SoInitDeferred deferred = 0;
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"trailingMs", N(800)}, {"utteranceMs", N(1500)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.trailing, 0.8f);
  EXPECT_FLOAT_EQ(c.utterance, 1.5f);
  // Negative: the default; zero: the default only where the row says it has no "off".
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"trailingMs", N(-1)}, {"utteranceMs", N(-1)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.trailing, 2.4f);
  EXPECT_FLOAT_EQ(c.utterance, 0.f);
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"trailingMs", N(0)}, {"utteranceMs", N(0)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.trailing, 2.4f);
  EXPECT_FLOAT_EQ(c.utterance, 0.f);
  SoInitError e = ReadInitRows(kSignedRows, Opts({{"trailingMs", N(kInf)}}), &c, &deferred);
  EXPECT_EQ(e.key, "trailingMs");
  EXPECT_EQ(e.message, "option 'trailingMs' must be a finite number");
  e = ReadInitRows(kSignedRows, Opts({{"utteranceMs", N(1e43)}}), &c, &deferred);
  EXPECT_EQ(e.key, "utteranceMs");
  EXPECT_EQ(e.message, "option 'utteranceMs' is outside the float range");
  e = ReadInitRows(kSignedRows, Opts({{"utteranceMs", S("x")}}), &c, &deferred);
  EXPECT_EQ(e.message, "option 'utteranceMs' must be a number");
}

TEST(InitOptionTable, NonNegativeSecondsFromMsRowRejectsANegativeValueInsteadOfTakingTheDefault) {
  SignedConfig c;
  SoInitDeferred deferred = 0;
  ASSERT_FALSE(ReadInitRows(kSignedRows, {}, &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.hold, 0.5f);
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"holdMs", N(0)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.hold, 0.f);  // 0 is a real value
  ASSERT_FALSE(ReadInitRows(kSignedRows, Opts({{"holdMs", N(250)}}), &c, &deferred).failed());
  EXPECT_FLOAT_EQ(c.hold, 0.25f);
  const SoInitError e = ReadInitRows(kSignedRows, Opts({{"holdMs", N(-1)}}), &c, &deferred);
  EXPECT_EQ(e.kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(e.key, "holdMs");
  EXPECT_EQ(e.message, "option 'holdMs' must not be negative");
}

// ---- error kinds, codes, instance ids ------------------------------------------------------------

TEST(InitError, CodeRowAndInstanceId) {
  constexpr SoModuleCodes kDemo{"M_INVALID_ARGUMENT", "M_INIT_FAILED", "M_OUT_OF_MEMORY",
                                "M_PROVIDER_FAILED", "M_INSTANCE_BUSY", "M_INSTANCE_NOT_FOUND",
                                "M_DESTROY_FAILED"};
  EXPECT_STREQ(kDemo.destroyError(false), "M_DESTROY_FAILED");
  EXPECT_STREQ(kDemo.destroyError(true), "M_OUT_OF_MEMORY");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kInvalidOption), "M_INVALID_ARGUMENT");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kModel), "M_INIT_FAILED");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kDetect), "M_INIT_FAILED");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kLoad), "M_INIT_FAILED");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kOutOfMemory), "M_OUT_OF_MEMORY");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kProvider), "M_PROVIDER_FAILED");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kBusy), "M_INSTANCE_BUSY");
  EXPECT_STREQ(kDemo.codeFor(SoInitErrorKind::kInstance), "M_INSTANCE_NOT_FOUND");
  EXPECT_TRUE(SoCheckInstanceId("").failed());
  EXPECT_TRUE(SoCheckInstanceId("  \t").failed());
  EXPECT_EQ(SoCheckInstanceId(" ").kind, SoInitErrorKind::kInvalidOption);
  EXPECT_FALSE(SoCheckInstanceId("vad-1").failed());
  EXPECT_EQ(SoRegistryError(SoRegistryStatus::kNotFound, "VAD", "x").kind, SoInitErrorKind::kInstance);
  const auto busy = SoRegistryError(SoRegistryStatus::kBusy, "VAD", "x");
  EXPECT_EQ(busy.kind, SoInitErrorKind::kBusy);
  EXPECT_EQ(busy.message.find("destroy"), std::string::npos);
  EXPECT_EQ(SoRegistryError(SoRegistryStatus::kInvalidId, "VAD", "").kind, SoInitErrorKind::kInvalidOption);
  EXPECT_EQ(SoRegistryError(SoRegistryStatus::kLoadFailed, "VAD", "x",
                            SoInitError::Of(SoInitErrorKind::kOutOfMemory, "", "oom"))
                .kind,
            SoInitErrorKind::kOutOfMemory);
  EXPECT_FALSE(SoRegistryError(SoRegistryStatus::kOk, "VAD", "x").failed());
}

TEST(RequiredPaths, MessageShape) {
  EXPECT_EQ(FormatMissingRequiredKeys("Silero VAD", "/m", {"model"}), "Silero VAD: missing required paths in /m: model");
  EXPECT_EQ(FormatMissingRequiredKeys("Zipformer Transducer", "modelPaths", {"encoder", "decoder", "joiner"}),
            "Zipformer Transducer: missing required paths in modelPaths: encoder, decoder, joiner");
}

// ---- lease registry ------------------------------------------------------------------------------

namespace {
/** Counts the engines that hold a model, to prove at most one load per id (and per feature). */
struct FakeEngine {
  static inline std::atomic<int> loadedNow{0};
  static inline std::atomic<int> loadingNow{0};
  static inline std::atomic<int> maxLoading{0};
  static inline std::atomic<int> releases{0};
  bool loaded = false;
  std::string tag;
  bool load(const std::string& t, std::chrono::milliseconds hold = std::chrono::milliseconds(0)) {
    const int now = ++loadingNow;
    int prev = maxLoading.load();
    while (now > prev && !maxLoading.compare_exchange_weak(prev, now)) {
    }
    std::this_thread::sleep_for(hold);
    --loadingNow;
    loaded = true;
    tag = t;
    ++loadedNow;
    return true;
  }
  void release() {
    if (loaded) {
      --loadedNow;
      ++releases;
    }
    loaded = false;
  }
  ~FakeEngine() { release(); }
  static void Reset() {
    loadedNow = 0;
    loadingNow = 0;
    maxLoading = 0;
    releases = 0;
  }
};
using Registry = SoEngineRegistry<FakeEngine>;

auto Load(const char* tag, std::chrono::milliseconds hold = std::chrono::milliseconds(0)) {
  return [tag, hold](FakeEngine& e) { return e.load(tag, hold); };
}
auto Fail() {
  return [](FakeEngine&) { return false; };
}
}  // namespace

TEST(EngineRegistry, FirstInitAndFailedFirstInitLeavesNothing) {
  FakeEngine::Reset();
  Registry reg;
  EXPECT_EQ(reg.reinit("a", Fail()), SoRegistryStatus::kLoadFailed);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  auto lease = reg.acquire("a");
  ASSERT_TRUE(lease);
  EXPECT_EQ(lease->tag, "one");
  SoRegistryStatus status = SoRegistryStatus::kOk;
  EXPECT_FALSE(reg.acquire(" ", &status));
  EXPECT_EQ(status, SoRegistryStatus::kInvalidId);
  EXPECT_FALSE(reg.acquire("unknown", &status));
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  EXPECT_EQ(reg.reinit("", Load("x")), SoRegistryStatus::kInvalidId);
}

TEST(EngineRegistry, ReleasesTheOldEngineBeforeTheNewOneLoads) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  int loadedWhileLoading = -1;
  ASSERT_EQ(reg.reinit("a",
                       [&](FakeEngine& e) {
                         loadedWhileLoading = FakeEngine::loadedNow.load();
                         return e.load("two");
                       }),
            SoRegistryStatus::kOk);
  EXPECT_EQ(loadedWhileLoading, 0);  // never two models of the id at once
  EXPECT_EQ(reg.acquire("a")->tag, "two");
  EXPECT_EQ(FakeEngine::loadedNow.load(), 1);
}

TEST(EngineRegistry, FailedReinitLeavesTheIdRegisteredButUninitialized) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.reinit("a", Fail()), SoRegistryStatus::kLoadFailed);
  EXPECT_TRUE(reg.registered("a"));
  SoRegistryStatus status = SoRegistryStatus::kOk;
  EXPECT_FALSE(reg.acquire("a", &status));
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);
  // A second failure keeps it registered; a later init works; destroy drops it.
  EXPECT_EQ(reg.reinit("a", Fail()), SoRegistryStatus::kLoadFailed);
  EXPECT_TRUE(reg.registered("a"));
  EXPECT_EQ(reg.reinit("a", Load("three")), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.acquire("a")->tag, "three");
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kNotFound);
}

TEST(EngineRegistry, QuiesceRunsAfterClosingAndBeforeTheDrain) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  bool sawClosed = false;
  ASSERT_EQ(reg.reinit("a", Load("two"), [&] { sawClosed = !reg.acquire("a"); }), SoRegistryStatus::kOk);
  EXPECT_TRUE(sawClosed);  // no new lease once the re-init started
  bool removedClosed = false;
  ASSERT_EQ(reg.remove("a", [&] { removedClosed = !reg.acquire("a"); }), SoRegistryStatus::kOk);
  EXPECT_TRUE(removedClosed);
}

// Threaded: two inits of the same id at once. The second is busy at once; never two engines.
TEST(EngineRegistry, ConcurrentInitOfTheSameIdIsBusy) {
  FakeEngine::Reset();
  Registry reg;
  std::promise<void> loading;
  std::promise<void> finish;
  auto first = std::async(std::launch::async, [&] {
    return reg.reinit("a", [&](FakeEngine& e) {
      loading.set_value();
      finish.get_future().wait();
      return e.load("first");
    });
  });
  loading.get_future().wait();
  EXPECT_EQ(reg.reinit("a", Load("second")), SoRegistryStatus::kBusy);
  finish.set_value();
  EXPECT_EQ(first.get(), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.acquire("a")->tag, "first");
  EXPECT_EQ(FakeEngine::loadedNow.load(), 1);
}

// Threaded: a destroy while the init of the id loads is not busy: the id is gone at once, the
// init finishes, releases what it loaded and answers kNotFound.
TEST(EngineRegistry, DestroyDuringInitResolvesAtOnceAndTheInitDiscardsItsEngine) {
  FakeEngine::Reset();
  Registry reg;
  std::promise<void> loading;
  std::promise<void> finish;
  auto first = std::async(std::launch::async, [&] {
    return reg.reinit("a", [&](FakeEngine& e) {
      loading.set_value();
      finish.get_future().wait();
      return e.load("first");
    });
  });
  loading.get_future().wait();
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
  EXPECT_FALSE(reg.registered("a"));
  finish.set_value();
  EXPECT_EQ(first.get(), SoRegistryStatus::kNotFound);
  EXPECT_FALSE(reg.acquire("a"));
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("a", Load("again")), SoRegistryStatus::kOk);  // a later init works
}

// Threaded: a held lease makes the re-init wait; it goes on once the lease ends.
TEST(EngineRegistry, ReinitWaitsForAHeldLease) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(5000));
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  auto lease = reg.acquire("a");
  ASSERT_TRUE(lease);
  std::atomic<bool> loaded{false};
  auto re = std::async(std::launch::async, [&] {
    return reg.reinit("a", [&](FakeEngine& e) {
      loaded = true;
      return e.load("two");
    });
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_FALSE(loaded.load());       // waiting for the lease
  EXPECT_TRUE(lease->loaded);        // the leased engine was not released under the user
  EXPECT_EQ(lease->tag, "one");
  EXPECT_FALSE(reg.acquire("a"));    // closing: no new lease meanwhile
  lease.reset();
  EXPECT_EQ(re.get(), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.acquire("a")->tag, "two");
}

// Threaded: a lease that outlives the drain timeout: busy, nothing released or loaded, the old
// engine stays usable.
TEST(EngineRegistry, DrainTimeoutIsBusyAndKeepsTheOldEngine) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(100));
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  auto lease = reg.acquire("a");
  bool loadRan = false;
  EXPECT_EQ(reg.reinit("a",
                       [&](FakeEngine& e) {
                         loadRan = true;
                         return e.load("two");
                       }),
            SoRegistryStatus::kBusy);
  EXPECT_FALSE(loadRan);
  EXPECT_TRUE(lease->loaded);
  EXPECT_EQ(FakeEngine::releases.load(), 0);
  // The slot is open again: a new lease works, and so does a destroy once the uses ended.
  auto second = reg.acquire("a");
  ASSERT_TRUE(second);
  EXPECT_EQ(second->tag, "one");
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);  // a destroy never waits and is never busy
  EXPECT_TRUE(second->loaded);                         // ... and the leased engine stays alive
  EXPECT_EQ(FakeEngine::releases.load(), 0);
  lease.reset();
  EXPECT_EQ(FakeEngine::releases.load(), 0);  // one lease still runs
  second.reset();
  EXPECT_EQ(FakeEngine::releases.load(), 1);  // the last one frees it
}

// Threaded: a destroy while a run holds the engine resolves at once; later acquires are
// kNotFound; the engine is released exactly when the run's lease ends, never under it.
TEST(EngineRegistry, DestroyDuringUseResolvesAtOnceAndFreesWhenTheLeaseEnds) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(5000));
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  std::promise<void> using_;
  std::promise<void> done;
  std::atomic<bool> releasedDuringUse{false};
  auto run = std::async(std::launch::async, [&] {
    auto lease = reg.acquire("a");
    using_.set_value();
    done.get_future().wait();
    if (!lease->loaded) releasedDuringUse = true;
  });
  using_.get_future().wait();
  bool quiesced = false;
  EXPECT_EQ(reg.remove("a", [&] { quiesced = true; }), SoRegistryStatus::kOk);  // no wait
  EXPECT_TRUE(quiesced);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  EXPECT_FALSE(reg.acquire("a", &status));
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(FakeEngine::releases.load(), 0);  // still in use
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kNotFound);
  done.set_value();
  run.get();
  EXPECT_FALSE(releasedDuringUse.load());
  EXPECT_EQ(FakeEngine::releases.load(), 1);  // exactly once, by the last lease
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);
}

// Threaded: a failed first init racing a good one of the same id: one is busy, the outcome is
// either "no id" (the failure ran alone) or the good engine, never a half state.
TEST(EngineRegistry, FailedFirstInitRacingAGoodOne) {
  for (int round = 0; round < 50; ++round) {
    FakeEngine::Reset();
    Registry reg;
    std::promise<void> go;
    std::shared_future<void> start = go.get_future().share();
    auto bad = std::async(std::launch::async, [&] {
      start.wait();
      return reg.reinit("a", Fail());
    });
    auto good = std::async(std::launch::async, [&] {
      start.wait();
      return reg.reinit("a", Load("good"));
    });
    go.set_value();
    const SoRegistryStatus b = bad.get();
    const SoRegistryStatus g = good.get();
    EXPECT_TRUE(b == SoRegistryStatus::kLoadFailed || b == SoRegistryStatus::kBusy) << round;
    EXPECT_TRUE(g == SoRegistryStatus::kOk || g == SoRegistryStatus::kBusy) << round;
    auto lease = reg.acquire("a");
    if (g == SoRegistryStatus::kOk) {
      // The good init ran last or alone: its engine is there (a failure after it would have
      // released it; then the id is registered but uninitialized).
      if (b == SoRegistryStatus::kLoadFailed && !lease) {
        EXPECT_TRUE(reg.registered("a"));
      } else {
        ASSERT_TRUE(lease) << round;
        EXPECT_EQ(lease->tag, "good");
      }
    } else {
      EXPECT_FALSE(lease) << round;
    }
    EXPECT_LE(FakeEngine::loadedNow.load(), 1) << round;
  }
}

// Threaded: inits of different ids of one feature load one at a time (the feature load mutex).
TEST(EngineRegistry, OneLoadAtATimePerFeature) {
  FakeEngine::Reset();
  Registry reg;
  std::vector<std::future<SoRegistryStatus>> inits;
  for (const char* id : {"a", "b", "c", "d"}) {
    inits.push_back(std::async(std::launch::async,
                               [&reg, id] { return reg.reinit(id, Load(id, std::chrono::milliseconds(30))); }));
  }
  for (auto& f : inits) EXPECT_EQ(f.get(), SoRegistryStatus::kOk);
  EXPECT_EQ(FakeEngine::maxLoading.load(), 1);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 4);
}

TEST(EngineRegistry, RemoveAllDetachesBothIdleAndLeasedIds) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  ASSERT_EQ(reg.reinit("a", Load("a")), SoRegistryStatus::kOk);
  ASSERT_EQ(reg.reinit("b", Load("b")), SoRegistryStatus::kOk);
  ASSERT_EQ(reg.reinit("c", Fail()), SoRegistryStatus::kLoadFailed);
  auto held = reg.acquire("b");
  EXPECT_EQ(reg.removeAll(), 2u);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_FALSE(reg.registered("b"));
  EXPECT_TRUE(held->loaded);
  held.reset();
  EXPECT_EQ(reg.removeAll(), 0u);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);
}

// Threaded: an init still running when the registry is shut down must not publish its engine
// into it: it releases the engine at once and answers kNotFound; a later init works again.
TEST(EngineRegistry, InitRunningDuringShutdownDiscardsItsEngine) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  std::promise<void> loading;
  std::promise<void> finish;
  auto init = std::async(std::launch::async, [&] {
    return reg.reinit("a", [&](FakeEngine& e) {
      loading.set_value();
      finish.get_future().wait();
      return e.load("late");
    });
  });
  loading.get_future().wait();
  EXPECT_EQ(reg.removeAll(), 1u);  // the loading slot is detached too
  finish.set_value();
  EXPECT_EQ(init.get(), SoRegistryStatus::kNotFound);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("a", Load("again")), SoRegistryStatus::kOk);  // the registry is reusable
  EXPECT_EQ(reg.acquire("a")->tag, "again");
}

TEST(EngineRegistry, ALoadThatThrowsLeavesTheSlotUsable) {
  FakeEngine::Reset();
  Registry reg;
  EXPECT_THROW(reg.reinit("a", [](FakeEngine&) -> bool { throw std::runtime_error("boom"); }), std::runtime_error);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_EQ(reg.reinit("a", Load("ok")), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.acquire("a")->tag, "ok");
}

// ---- two engine registries of one module (offline + online STT) ----------------------------------

namespace {
struct OnlineFake {
  static inline std::atomic<int> loadingNow{0};
  static inline std::atomic<int> maxLoading{0};
  static inline std::atomic<int> releases{0};
  bool loaded = false;
  bool load(std::chrono::milliseconds hold) {
    const int now = ++loadingNow;
    int prev = maxLoading.load();
    while (now > prev && !maxLoading.compare_exchange_weak(prev, now)) {
    }
    std::this_thread::sleep_for(hold);
    --loadingNow;
    loaded = true;
    return true;
  }
  void release() {
    if (loaded) ++releases;
    loaded = false;
  }
};
}  // namespace

// The offline and the streaming registry hold their own load mutex: a load of the online
// registry finishes while a load of the offline registry is still running (latches, no clock).
// With one shared mutex the online load would wait for the offline one and the wait below fails.
TEST(SttRegistries, EachRegistryHasItsOwnLoadMutex) {
  FakeEngine::Reset();
  OnlineFake::loadingNow = 0;
  OnlineFake::maxLoading = 0;
  SoEngineRegistry<FakeEngine> offline;
  SoEngineRegistry<OnlineFake> online;
  std::promise<void> offlineLoading;
  std::promise<void> offlineMayFinish;
  auto a = std::async(std::launch::async, [&] {
    return offline.reinit("x", [&](FakeEngine& e) {
      offlineLoading.set_value();
      offlineMayFinish.get_future().wait();
      return e.load("off");
    });
  });
  offlineLoading.get_future().wait();  // the offline load now holds its load mutex
  auto b = std::async(std::launch::async,
                      [&] { return online.reinit("y", [](OnlineFake& e) { return e.load(std::chrono::milliseconds(0)); }); });
  const bool onlineFinishedFirst = b.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
  offlineMayFinish.set_value();  // always let the offline load go, also when the check failed
  EXPECT_TRUE(onlineFinishedFirst);
  EXPECT_EQ(b.get(), SoRegistryStatus::kOk);
  EXPECT_EQ(a.get(), SoRegistryStatus::kOk);
}

// A live pipeline holds a lease for its whole run; the quiesce hook stops it, then the re-init
// goes on. A pipeline that does not stop in time makes the re-init answer busy and the engine
// stays usable (a destroy never waits: see DestroyDuringUseResolvesAtOnceAndFreesWhenTheLeaseEnds).
TEST(SttRegistries, QuiesceStopsAPipelineThatHoldsALease) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(300));
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  std::atomic<bool> stop{false};
  std::atomic<bool> usedAfterStop{false};
  std::thread pipeline([&] {
    Registry::Lease lease = reg.acquire("a");
    ASSERT_TRUE(lease);
    while (!stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    usedAfterStop = lease->loaded;  // still the old engine while the lease lives
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(reg.reinit("a", Load("two"), [&] { stop = true; }), SoRegistryStatus::kOk);
  pipeline.join();
  EXPECT_TRUE(usedAfterStop.load());
  EXPECT_EQ(reg.acquire("a")->tag, "two");

  // A pipeline that ignores the quiesce: busy, nothing released, the old engine still answers.
  std::atomic<bool> release{false};
  std::thread stubborn([&] {
    Registry::Lease lease = reg.acquire("a");
    while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(reg.reinit("a", Load("three"), [] {}), SoRegistryStatus::kBusy);
  release = true;
  stubborn.join();
  EXPECT_EQ(reg.acquire("a")->tag, "two");
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
}

// Failed re-init: the id stays registered without an engine; every use is "no usable engine"
// (STT_INSTANCE_NOT_FOUND) and a later init works - for the offline and the streaming registry.
TEST(SttRegistries, FailedReinitMakesEveryUseInstanceNotFoundUntilTheNextInit) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("a", Load("one")), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.reinit("a", Fail()), SoRegistryStatus::kLoadFailed);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  EXPECT_FALSE(reg.acquire("a", &status));
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  const SoInitError e = SoRegistryError(status, "STT", "a");
  EXPECT_EQ(e.kind, SoInitErrorKind::kInstance);
  EXPECT_NE(e.message.find("no usable STT engine for instance 'a'"), std::string::npos) << e.message;
  EXPECT_EQ(reg.reinit("a", Load("two")), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.acquire("a")->tag, "two");
}

// Concurrent use and re-init of one id: every use holds a lease, so a re-init never releases an
// engine under a running use (the loaded count of FakeEngine never exceeds one).
TEST(SttRegistries, ThreadedUsesAndReinitsNeverShareAReleasedEngine) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("a", Load("seed")), SoRegistryStatus::kOk);
  std::atomic<bool> stop{false};
  std::atomic<int> uses{0};
  std::atomic<bool> bad{false};
  std::vector<std::thread> users;
  for (int i = 0; i < 4; ++i) {
    users.emplace_back([&] {
      while (!stop.load()) {
        Registry::Lease lease = reg.acquire("a");
        if (!lease) continue;  // between a release and the next publish: no usable engine
        if (!lease->loaded) bad = true;
        ++uses;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        if (!lease->loaded) bad = true;
      }
    });
  }
  // The users run before and between the re-inits (a re-init waits for their leases).
  while (uses.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  for (int round = 0; round < 20; ++round) {
    const SoRegistryStatus s = reg.reinit("a", Load("next", std::chrono::milliseconds(2)));
    EXPECT_TRUE(s == SoRegistryStatus::kOk || s == SoRegistryStatus::kBusy) << round;
  }
  const int usesAfterReinits = uses.load();
  while (uses.load() == usesAfterReinits) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  stop = true;
  for (auto& t : users) t.join();
  EXPECT_FALSE(bad.load());
  EXPECT_GT(uses.load(), 0);
  EXPECT_LE(FakeEngine::loadedNow.load(), 1);
}

// ---- TTS registry usage ----------------------------------------------------------------------
// The TTS bridges (JNI, ObjC++) use one registry for the batch synthesis, the streaming run, the
// live pipeline and updateTtsParams: a run holds a lease for its whole duration, a live pipeline
// one lease for its run, an update copies the running config under a lease and then re-inits.
// The tests below order their threads with latches only (no sleeps); the one clock left is the
// registry's own drain timeout, set short where a timeout is the case under test.

namespace {
/** A one-shot event: wait() blocks until open() was called (any number of waiters). */
class Latch {
 public:
  void open() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      open_ = true;
    }
    cv_.notify_all();
  }
  void wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return open_; });
  }
  /** True when opened within `timeout` (only for the "never happens" side of an assertion). */
  bool waitFor(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] { return open_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool open_ = false;
};
}  // namespace

// A batch synthesis (one lease for the whole run) makes a re-init wait for it; a run that
// outlasts the drain wait makes it answer busy and the engine answers on.
TEST(TtsRegistry, AGenerationRunHoldsItsLeaseForTheWholeRun) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  ASSERT_EQ(reg.reinit("tts", Load("big")), SoRegistryStatus::kOk);
  Latch running, finish;
  std::atomic<bool> usedWhileReleasing{false};
  std::thread run([&] {
    Registry::Lease lease = reg.acquire("tts");
    ASSERT_TRUE(lease);
    running.open();
    finish.wait();
    usedWhileReleasing = lease->loaded;
  });
  running.wait();
  // Busy: the run outlasts the drain wait, nothing is released, the engine still answers.
  EXPECT_EQ(reg.reinit("tts", Load("next")), SoRegistryStatus::kBusy);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 1);
  EXPECT_EQ(reg.acquire("tts")->tag, "big");
  finish.open();
  run.join();
  EXPECT_TRUE(usedWhileReleasing.load());
}

// A run that ends within the wait (here: the quiesce step ends it): the re-init waits for it and
// never frees the engine under it.
TEST(TtsRegistry, AReinitWaitsForARunThatEndsInTime) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(5000));
  ASSERT_EQ(reg.reinit("tts", Load("big")), SoRegistryStatus::kOk);
  Latch running, finish;
  std::atomic<bool> usedWhileReleasing{false};
  std::thread run([&] {
    Registry::Lease lease = reg.acquire("tts");
    running.open();
    finish.wait();
    usedWhileReleasing = lease->loaded;
  });
  running.wait();
  EXPECT_EQ(reg.reinit("tts", Load("next"), [&] { finish.open(); }), SoRegistryStatus::kOk);
  run.join();
  EXPECT_TRUE(usedWhileReleasing.load());
  EXPECT_EQ(reg.acquire("tts")->tag, "next");
  EXPECT_EQ(FakeEngine::loadedNow.load(), 1);
}

// The live pipeline of an id holds one lease for its run and ends when the quiesce hook says so;
// the segments in between acquire nothing more (the pipeline lease covers them).
TEST(TtsRegistry, ALivePipelineHoldsOneLeasePerRun) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("tts", Load("one")), SoRegistryStatus::kOk);
  Latch started, stop;
  std::atomic<bool> loadedAtEnd{false};
  std::thread pipeline([&] {
    Registry::Lease run = reg.acquire("tts");
    ASSERT_TRUE(run);
    started.open();
    stop.wait();
    loadedAtEnd = run->loaded;
  });
  started.wait();
  EXPECT_EQ(reg.reinit("tts", Load("two"), [&] { stop.open(); }), SoRegistryStatus::kOk);
  pipeline.join();
  EXPECT_TRUE(loadedAtEnd.load());  // the engine lived as long as the pipeline's lease
  EXPECT_EQ(reg.acquire("tts")->tag, "two");
  // Destroy stops the pipeline the same way and answers ok; a second destroy of the id is unknown.
  Latch started2, stop2;
  std::thread again([&] {
    Registry::Lease run = reg.acquire("tts");
    started2.open();
    stop2.wait();
  });
  started2.wait();
  EXPECT_EQ(reg.remove("tts", [&] { stop2.open(); }), SoRegistryStatus::kOk);
  again.join();
  EXPECT_EQ(reg.remove("tts"), SoRegistryStatus::kNotFound);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);
}

// updateTtsParams: the running config is copied under a lease, the lease is dropped, then the
// re-init drains and reloads. A failed load leaves every use "no usable engine" until the next init.
TEST(TtsRegistry, UpdateCopiesTheConfigThenReinitsAndAFailedLoadLeavesNoEngine) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("tts", Load("noise=0.3")), SoRegistryStatus::kOk);
  std::string running;
  {
    Registry::Lease lease = reg.acquire("tts");
    ASSERT_TRUE(lease);
    running = lease->tag;
  }  // the lease ends before the re-init, which would wait for it
  EXPECT_EQ(reg.reinit("tts", Load((running + ",length=1.2").c_str())), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.acquire("tts")->tag, "noise=0.3,length=1.2");
  EXPECT_EQ(reg.reinit("tts", Fail()), SoRegistryStatus::kLoadFailed);
  SoRegistryStatus status = SoRegistryStatus::kOk;
  EXPECT_FALSE(reg.acquire("tts", &status));
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  const SoInitError e = SoRegistryError(status, "TTS", "tts");
  EXPECT_EQ(e.kind, SoInitErrorKind::kInstance);
  EXPECT_NE(e.message.find("no usable TTS engine for instance 'tts'"), std::string::npos) << e.message;
  EXPECT_EQ(FakeEngine::loadedNow.load(), 0);  // release before load: nothing stays loaded
  EXPECT_EQ(reg.reinit("tts", Load("again")), SoRegistryStatus::kOk);
}

// The largest models: two ids of the feature never load at the same time (peak RAM), and the
// old model of an id is gone before its replacement loads. The load of "a" holds until the
// second init has started; with one load mutex "b" can only load after "a" finished.
TEST(TtsRegistry, OneModelLoadsAtATimeAndTheOldOneIsReleasedFirst) {
  FakeEngine::Reset();
  Registry reg;
  ASSERT_EQ(reg.reinit("a", Load("a1")), SoRegistryStatus::kOk);
  Latch aLoading, secondStarted;
  std::atomic<bool> aFinished{false};
  std::atomic<bool> bSawAUnfinished{false};
  std::atomic<int> loadedWhileLoading{-1};
  auto first = std::async(std::launch::async, [&] {
    return reg.reinit("a", [&](FakeEngine& e) {
      loadedWhileLoading = FakeEngine::loadedNow.load();
      aLoading.open();
      secondStarted.wait();
      const bool ok = e.load("a2");
      aFinished = true;
      return ok;
    });
  });
  aLoading.wait();
  auto second = std::async(std::launch::async, [&] {
    secondStarted.open();
    return reg.reinit("b", [&](FakeEngine& e) {
      if (!aFinished.load()) bSawAUnfinished = true;
      return e.load("b1");
    });
  });
  EXPECT_EQ(first.get(), SoRegistryStatus::kOk);
  EXPECT_EQ(second.get(), SoRegistryStatus::kOk);
  EXPECT_FALSE(bSawAUnfinished.load());
  EXPECT_EQ(loadedWhileLoading.load(), 0);
  EXPECT_EQ(FakeEngine::maxLoading.load(), 1);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 2);
}

// Generation runs, queries and updates of one id at the same time: an engine is never released
// under a run (every run sees a loaded engine for its whole lease).
TEST(TtsRegistry, ThreadedRunsAndUpdatesNeverShareAReleasedEngine) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(2000));
  ASSERT_EQ(reg.reinit("tts", Load("seed")), SoRegistryStatus::kOk);
  std::atomic<bool> stop{false};
  std::atomic<bool> bad{false};
  Latch firstRun;
  std::vector<std::thread> users;
  for (int i = 0; i < 3; ++i) {
    users.emplace_back([&] {
      while (!stop.load()) {
        Registry::Lease lease = reg.acquire("tts");
        if (!lease) continue;  // between a release and the next publish
        if (!lease->loaded) bad = true;
        firstRun.open();
        std::this_thread::yield();
        if (!lease->loaded) bad = true;
      }
    });
  }
  firstRun.wait();
  for (int round = 0; round < 15; ++round) {
    const SoRegistryStatus s = reg.reinit("tts", Load("update"));
    EXPECT_TRUE(s == SoRegistryStatus::kOk || s == SoRegistryStatus::kBusy) << round;
  }
  stop = true;
  for (auto& t : users) t.join();
  EXPECT_FALSE(bad.load());
  EXPECT_LE(FakeEngine::loadedNow.load(), 1);
}

// Template v2.2: a load waits for the deferred releases of the registry. A destroyed id whose
// run still holds the engine keeps its model in memory until that run ends; an init of another
// id must not load its model next to it. The run is ended by a lease holder that opens only when
// the init has not loaded (it waits for the run, which ends after `bLoaded` or the timeout), so
// an init that did not wait loads while the destroyed engine is still alive and the row fails.
TEST(EngineRegistry, ALoadWaitsForThePendingDeferredRelease) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(5000));
  ASSERT_EQ(reg.reinit("a", Load("old")), SoRegistryStatus::kOk);
  Latch running, bLoaded;
  std::thread run([&] {
    Registry::Lease lease = reg.acquire("a");
    running.open();
    // The run ends when the init loaded (a failing implementation) or after a bounded wait
    // (the correct one: the init is waiting for this very release).
    bLoaded.waitFor(std::chrono::milliseconds(300));
  });
  running.wait();
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);  // deferred: the run still holds the engine
  EXPECT_EQ(FakeEngine::releases.load(), 0);
  std::atomic<int> aliveAtLoad{-1};
  EXPECT_EQ(reg.reinit("b", [&](FakeEngine& e) {
              aliveAtLoad = FakeEngine::loadedNow.load();
              bLoaded.open();
              return e.load("new");
            }),
            SoRegistryStatus::kOk);
  run.join();
  EXPECT_EQ(aliveAtLoad.load(), 0);  // the destroyed model was freed before the new one loaded
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(FakeEngine::loadedNow.load(), 1);
}

// The wait is bounded: a deferred release that does not end within the drain timeout makes the
// init answer busy; nothing is loaded, a first init leaves no slot, and the init works once the
// release ended. The same wait applies to a re-init of an id (its old engine stays usable).
TEST(EngineRegistry, ALoadTimesOutBusyWhileADeferredReleaseIsPending) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  ASSERT_EQ(reg.reinit("a", Load("old")), SoRegistryStatus::kOk);
  ASSERT_EQ(reg.reinit("c", Load("keep")), SoRegistryStatus::kOk);
  Latch running, end;
  std::thread run([&] {
    Registry::Lease lease = reg.acquire("a");
    running.open();
    end.wait();
  });
  running.wait();
  ASSERT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
  bool loaded = false;
  EXPECT_EQ(reg.reinit("b", [&](FakeEngine& e) {
              loaded = true;
              return e.load("new");
            }),
            SoRegistryStatus::kBusy);
  EXPECT_FALSE(loaded);
  EXPECT_FALSE(reg.registered("b"));
  EXPECT_EQ(reg.reinit("c", Load("changed")), SoRegistryStatus::kBusy);
  EXPECT_EQ(reg.acquire("c")->tag, "keep");  // the old engine of a re-init stays usable
  end.open();
  run.join();
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("b", Load("new")), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.reinit("c", Load("changed")), SoRegistryStatus::kOk);
}

// The queued init can pass its first drain before a destroy creates a pending
// release. Recheck when the loader is available, while the old slot is intact.
TEST(EngineRegistry, QueuedReinitRechecksReleasesAndKeepsOldEngineOnTimeout) {
  for (bool timeout : {false, true}) {
    SCOPED_TRACE(timeout);
    FakeEngine::Reset();
    Registry reg(std::chrono::milliseconds(timeout ? 250 : 3000));
    ASSERT_EQ(reg.reinit("target", Load("original")), SoRegistryStatus::kOk);
    ASSERT_EQ(reg.reinit("other", Load("held")), SoRegistryStatus::kOk);
    auto held = reg.acquire("other");
    ASSERT_TRUE(held);
    Latch loading, finish, quiesced, attempted;
    auto first = std::async(std::launch::async, [&] {
      return reg.reinit("first", [&](FakeEngine& e) {
        loading.open();
        finish.wait();
        return e.load("first");
      });
    });
    loading.wait();
    auto queued = std::async(std::launch::async, [&] {
      return reg.reinit("target", [&](FakeEngine& e) {
        attempted.open();
        EXPECT_EQ(FakeEngine::releases.load(), 2);  // both held and original released
        return e.load("replacement");
      }, [&] { quiesced.open(); });
    });
    quiesced.wait();
    EXPECT_EQ(queued.wait_for(std::chrono::milliseconds(40)), std::future_status::timeout);
    EXPECT_EQ(reg.remove("other"), SoRegistryStatus::kOk);
    finish.open();
    EXPECT_EQ(first.get(), SoRegistryStatus::kOk);
    EXPECT_FALSE(attempted.waitFor(std::chrono::milliseconds(50)));
    if (!timeout) held.reset();
    EXPECT_EQ(queued.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(queued.get(), timeout ? SoRegistryStatus::kBusy : SoRegistryStatus::kOk);
    auto current = reg.acquire("target");
    ASSERT_TRUE(current);
    EXPECT_EQ(current->tag, timeout ? "original" : "replacement");
    current.reset();
    held.reset();
    EXPECT_EQ(reg.reinit("target", Load("retry")), SoRegistryStatus::kOk);
  }
}

// A destroy that frees at once (no lease) never leaves a pending release behind.
TEST(EngineRegistry, AnIdleDestroyLeavesNothingPending) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  ASSERT_EQ(reg.reinit("a", Load("old")), SoRegistryStatus::kOk);
  ASSERT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("b", Load("new")), SoRegistryStatus::kOk);
}

namespace {
/** An engine whose release is slow and observable: a load must never run while one is running. */
struct SlowReleaseEngine {
  static inline std::atomic<int> releasing{0};
  static inline std::atomic<bool> throwOnRelease{false};
  static inline Latch* started = nullptr;
  bool loaded = false;
  void release() {
    if (!loaded) return;
    loaded = false;
    ++releasing;
    if (started) started->open();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    --releasing;
    if (throwOnRelease) throw std::runtime_error("release failed");
  }
};
}  // namespace

// The old engine a re-init releases is a pending release like a destroy's: a load of another id
// waits for it, so two models of one feature never overlap in memory.
TEST(EngineRegistry, ALoadWaitsForTheReleaseOfAReinitsOldEngine) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(5000));
  Latch started;
  SlowReleaseEngine::started = &started;
  SlowReleaseEngine::throwOnRelease = false;
  auto load = [](SlowReleaseEngine& e) {
    e.loaded = true;
    return true;
  };
  ASSERT_EQ(reg.reinit("a", load), SoRegistryStatus::kOk);
  std::thread again([&] { EXPECT_EQ(reg.reinit("a", load), SoRegistryStatus::kOk); });
  started.wait();  // the old engine of "a" is being released
  int releasingAtLoad = -1;
  EXPECT_EQ(reg.reinit("b",
                       [&](SlowReleaseEngine& e) {
                         releasingAtLoad = SlowReleaseEngine::releasing.load();
                         e.loaded = true;
                         return true;
                       }),
            SoRegistryStatus::kOk);
  again.join();
  EXPECT_EQ(releasingAtLoad, 0);
  SlowReleaseEngine::started = nullptr;
}

// A release that throws leaves the slot usable (uninitialized, a later init works) and nothing pending.
TEST(EngineRegistry, AThrowingReleaseOfTheOldEngineLeavesTheSlotUsableAndNothingPending) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(2000));
  SlowReleaseEngine::started = nullptr;
  SlowReleaseEngine::throwOnRelease = false;
  auto load = [](SlowReleaseEngine& e) {
    e.loaded = true;
    return true;
  };
  ASSERT_EQ(reg.reinit("a", load), SoRegistryStatus::kOk);
  SlowReleaseEngine::throwOnRelease = true;
  EXPECT_THROW(reg.reinit("a", load), std::runtime_error);
  SlowReleaseEngine::throwOnRelease = false;
  EXPECT_FALSE(reg.acquire("a"));
  EXPECT_EQ(reg.reinit("a", load), SoRegistryStatus::kOk);
  EXPECT_EQ(reg.reinit("b", load), SoRegistryStatus::kOk);  // no pending release left behind
}

// The guarded re-init (what JniInitializeEngine runs): no C++ exception escapes, bad_alloc is
// out of memory, any other exception a load failure, and the slot is usable afterwards.
TEST(EngineRegistry, AGuardedReinitTurnsEveryExceptionIntoAnInitError) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(2000));
  SlowReleaseEngine::started = nullptr;
  SlowReleaseEngine::throwOnRelease = false;
  auto noLoadError = [] { return SoInitError{}; };
  auto good = [](SlowReleaseEngine& e) {
    e.loaded = true;
    return true;
  };
  SoInitError ok = SoReinitGuarded(reg, "test", "a", good, SoNoQuiesce(), noLoadError);
  EXPECT_FALSE(ok.failed());

  SoInitError oom = SoReinitGuarded(
      reg, "test", "a", [](SlowReleaseEngine&) -> bool { throw std::bad_alloc(); }, SoNoQuiesce(), noLoadError);
  EXPECT_EQ(oom.kind, SoInitErrorKind::kOutOfMemory);

  SoInitError load = SoReinitGuarded(
      reg, "test", "a", [](SlowReleaseEngine&) -> bool { throw std::runtime_error("boom"); }, SoNoQuiesce(),
      noLoadError);
  EXPECT_EQ(load.kind, SoInitErrorKind::kLoad);
  EXPECT_NE(load.message.find("boom"), std::string::npos);

  SoInitError quiesce = SoReinitGuarded(
      reg, "test", "a", good, [] { throw std::runtime_error("quiesce"); }, noLoadError);
  EXPECT_EQ(quiesce.kind, SoInitErrorKind::kLoad);

  SlowReleaseEngine::throwOnRelease = true;  // the id holds no engine after the failed load
  SoInitError none = SoReinitGuarded(reg, "test", "a", good, SoNoQuiesce(), noLoadError);
  EXPECT_FALSE(none.failed());
  SoInitError release = SoReinitGuarded(reg, "test", "a", good, SoNoQuiesce(), noLoadError);
  EXPECT_EQ(release.kind, SoInitErrorKind::kLoad);
  SlowReleaseEngine::throwOnRelease = false;

  SoInitError failed = SoReinitGuarded(
      reg, "test", "a", [](SlowReleaseEngine&) { return false; }, SoNoQuiesce(),
      [] { return SoInitError::Of(SoInitErrorKind::kModel, "", "bad model"); });
  EXPECT_EQ(failed.kind, SoInitErrorKind::kModel);
  EXPECT_FALSE(SoReinitGuarded(reg, "test", "a", good, SoNoQuiesce(), noLoadError).failed());  // usable after all
}

// A throwing release of the partially loaded engine (load threw, or returned false) must not skip
// the slot's reopening: the next init of the id is not busy and not stuck.
TEST(EngineRegistry, AThrowingReleaseInTheLoadFailurePathStillReopensTheSlot) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(2000));
  SlowReleaseEngine::started = nullptr;
  SlowReleaseEngine::throwOnRelease = true;
  auto good = [](SlowReleaseEngine& e) {
    e.loaded = true;
    return true;
  };
  // load returned false after taking a resource; its release throws
  EXPECT_EQ(reg.reinit("a",
                       [](SlowReleaseEngine& e) {
                         e.loaded = true;
                         return false;
                       }),
            SoRegistryStatus::kLoadFailed);
  // load threw; the release of the candidate throws too: the load's exception is what surfaces
  EXPECT_THROW(reg.reinit("a",
                          [](SlowReleaseEngine& e) -> bool {
                            e.loaded = true;
                            throw std::logic_error("load");
                          }),
               std::logic_error);
  SlowReleaseEngine::throwOnRelease = false;
  EXPECT_FALSE(reg.acquire("a"));
  EXPECT_EQ(reg.reinit("a", good), SoRegistryStatus::kOk);  // not kBusy, the slot was reopened
  EXPECT_TRUE(reg.acquire("a"));
}

// The engine of an init that a destroy discarded is a pending release (a load of another id waits
// for it), and a throwing discard release does not turn the discarded init into an error.
TEST(EngineRegistry, ADiscardedEnginesReleaseIsPendingAndItsFailureIsSwallowed) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(5000));
  Latch started;
  SlowReleaseEngine::started = &started;
  SlowReleaseEngine::throwOnRelease = true;
  Latch loading;
  Latch finish;
  SoRegistryStatus firstStatus = SoRegistryStatus::kOk;
  std::thread first([&] {
    firstStatus = reg.reinit("a", [&](SlowReleaseEngine& e) {
      loading.open();
      finish.wait();
      e.loaded = true;
      return true;
    });
  });
  loading.wait();
  EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
  finish.open();
  started.wait();  // the discarded engine of "a" is being released
  int releasingAtLoad = -1;
  EXPECT_EQ(reg.reinit("b",
                       [&](SlowReleaseEngine& e) {
                         releasingAtLoad = SlowReleaseEngine::releasing.load();
                         e.loaded = true;
                         return true;
                       }),
            SoRegistryStatus::kOk);
  first.join();
  SlowReleaseEngine::throwOnRelease = false;
  SlowReleaseEngine::started = nullptr;
  EXPECT_EQ(releasingAtLoad, 0);
  EXPECT_EQ(firstStatus, SoRegistryStatus::kNotFound);  // discarded, not INIT_FAILED
}

// Unlike a load that starts during discard, this one passed the drain check before
// the first load even returned. It must still wait for the discarded model to go.
TEST(EngineRegistry, QueuedLoadCannotOverlapDiscardAfterShutdown) {
  struct Candidate {
    Latch* releasing = nullptr;
    Latch* finishRelease = nullptr;
    void release() {
      if (!releasing) return;
      releasing->open();
      finishRelease->wait();
    }
  };
  SoEngineRegistry<Candidate> reg;
  Latch loading, finishLoad, releasing, finishRelease, secondQuiesced, secondLoading;
  auto first = std::async(std::launch::async, [&] {
    return reg.reinit("old", [&](Candidate& engine) {
      engine = {&releasing, &finishRelease};
      loading.open();
      finishLoad.wait();
      return true;
    });
  });
  loading.wait();
  EXPECT_EQ(reg.removeAll(), 1u);
  auto second = std::async(std::launch::async, [&] {
    return reg.reinit("new", [&](Candidate&) {
      secondLoading.open();
      return true;
    }, [&] { secondQuiesced.open(); });
  });
  secondQuiesced.wait();
  EXPECT_FALSE(secondLoading.waitFor(std::chrono::milliseconds(30)));
  finishLoad.open();
  EXPECT_TRUE(releasing.waitFor(std::chrono::seconds(2)));
  EXPECT_FALSE(secondLoading.waitFor(std::chrono::milliseconds(100)));
  finishRelease.open();
  EXPECT_EQ(first.get(), SoRegistryStatus::kNotFound);
  EXPECT_EQ(second.get(), SoRegistryStatus::kOk);
}

// removeAll counts its releases as pending too and releases every engine even if one throws.
TEST(EngineRegistry, RemoveAllCountsItsReleasesAndReleasesEveryEngine) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(2000));
  SlowReleaseEngine::started = nullptr;
  SlowReleaseEngine::throwOnRelease = false;
  auto load = [](SlowReleaseEngine& e) {
    e.loaded = true;
    return true;
  };
  ASSERT_EQ(reg.reinit("a", load), SoRegistryStatus::kOk);
  ASSERT_EQ(reg.reinit("b", load), SoRegistryStatus::kOk);
  SlowReleaseEngine::throwOnRelease = true;
  EXPECT_THROW(reg.removeAll(), std::runtime_error);
  SlowReleaseEngine::throwOnRelease = false;
  EXPECT_EQ(SlowReleaseEngine::releasing.load(), 0);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_FALSE(reg.registered("b"));
  EXPECT_EQ(reg.reinit("c", load), SoRegistryStatus::kOk);  // nothing left pending
}

// The module's loadError() is only asked for a failed load, and a throwing one cannot escape.
TEST(EngineRegistry, AGuardedReinitAsksLoadErrorOnlyForAFailedLoadAndNeverThrows) {
  SoEngineRegistry<SlowReleaseEngine> reg(std::chrono::milliseconds(2000));
  SlowReleaseEngine::started = nullptr;
  SlowReleaseEngine::throwOnRelease = false;
  int asked = 0;
  auto throwingLoadError = [&]() -> SoInitError {
    ++asked;
    throw std::runtime_error("loadError");
  };
  auto good = [](SlowReleaseEngine& e) {
    e.loaded = true;
    return true;
  };
  EXPECT_FALSE(SoReinitGuarded(reg, "test", "a", good, SoNoQuiesce(), throwingLoadError).failed());
  EXPECT_EQ(asked, 0);
  SoInitError failed = SoReinitGuarded(
      reg, "test", "a", [](SlowReleaseEngine&) { return false; }, SoNoQuiesce(), throwingLoadError);
  EXPECT_EQ(asked, 1);
  EXPECT_EQ(failed.kind, SoInitErrorKind::kLoad);
  EXPECT_EQ(failed.message, "test init failed: loadError");
}

namespace {
struct FailingReleaseEngine {
  const char* failure = nullptr;
  int* calls = nullptr;
  void release() {
    if (calls) ++*calls;
    if (failure) throw std::runtime_error(failure);
  }
};
}  // namespace

TEST(EngineRegistry, ThrowingDeferredReleaseAtLeaseDestructionBalancesPending) {
  SoEngineRegistry<FailingReleaseEngine> reg(std::chrono::milliseconds(100));
  int calls = 0;
  ASSERT_EQ(reg.reinit("a", [&](FailingReleaseEngine& e) {
    e = {"deferred", &calls};
    return true;
  }), SoRegistryStatus::kOk);
  {
    auto held = reg.acquire("a");
    ASSERT_TRUE(held);
    EXPECT_EQ(reg.remove("a"), SoRegistryStatus::kOk);
    EXPECT_EQ(calls, 0);
  }
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(reg.reinit("next", [](auto&) { return true; }), SoRegistryStatus::kOk);
}

TEST(EngineRegistry, ShutdownReleasesIdleEnginesWithoutWaitingForLeases) {
  FakeEngine::Reset();
  Registry reg(std::chrono::seconds(5));
  for (const char* id : {"one", "two", "three", "held"}) {
    ASSERT_EQ(reg.reinit(id, Load(id)), SoRegistryStatus::kOk);
  }
  auto held = reg.acquire("held");
  ASSERT_TRUE(held);
  auto shutdown = std::async(std::launch::async, [&] { return sherpaonnx::SoRemoveAllGuarded("test", reg); });
  ASSERT_EQ(shutdown.wait_for(std::chrono::seconds(1)), std::future_status::ready);
  EXPECT_EQ(shutdown.get().removed, 4u);
  EXPECT_EQ(FakeEngine::releases.load(), 3);
  EXPECT_TRUE(held->loaded);
  EXPECT_FALSE(reg.acquire("held"));

  Latch quiesced;
  auto init = std::async(std::launch::async, [&] {
    return reg.reinit("new", [&](FakeEngine& e) {
      EXPECT_EQ(FakeEngine::releases.load(), 4);
      return e.load("new");
    }, [&] { quiesced.open(); });
  });
  EXPECT_TRUE(quiesced.waitFor(std::chrono::seconds(1)));
  EXPECT_EQ(init.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  held.reset();
  EXPECT_EQ(init.wait_for(std::chrono::seconds(1)), std::future_status::ready);
  EXPECT_EQ(init.get(), SoRegistryStatus::kOk);
}

TEST(EngineRegistry, ShutdownStopsAPipelineRegisteredAfterInvalidation) {
  using sherpaonnx::SoNewPipelineInvalidation;
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(100));
  auto old = SoNewPipelineInvalidation();
  const auto reload = SoNewPipelineInvalidation();  // constructed before the old invalidate
  ASSERT_EQ(reg.reinit("a", Load("old")), SoRegistryStatus::kOk);
  auto lease = reg.acquire("a");
  ASSERT_TRUE(lease);
  old->store(true);
  EXPECT_FALSE(reload->load());
  EXPECT_EQ(reg.removeAll(), 1u);
  EXPECT_EQ(FakeEngine::releases.load(), 0);

  // A queued start registers after shutdown. Like the watcher, use the originating
  // module's flag and stop the worker even though the registry never saw it.
  auto watcher = std::async(std::launch::async, [invalidated = std::move(old), worker = std::move(lease)]() mutable {
    EXPECT_TRUE(invalidated->load());
    if (invalidated->load()) worker.reset();
  });
  watcher.get();
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("a", Load("new")), SoRegistryStatus::kOk);
  const auto newWatcher = reload;
  EXPECT_FALSE(newWatcher->load());
  reload->store(true);
  EXPECT_TRUE(newWatcher->load());
}

TEST(EngineRegistry, ShutdownCountsAllIdsAndBalancesPendingWhenOneReleaseThrows) {
  SoEngineRegistry<FailingReleaseEngine> reg(std::chrono::milliseconds(100));
  int calls = 0;
  for (const char* id : {"one", "two", "three"}) {
    ASSERT_EQ(reg.reinit(id, [&](FailingReleaseEngine& e) {
      e = {std::string(id) == "two" ? "one failure" : nullptr, &calls};
      return true;
    }), SoRegistryStatus::kOk);
  }
  const auto result = sherpaonnx::SoRemoveAllGuarded("test", reg);
  ASSERT_TRUE(result.failure);
  EXPECT_EQ(result.removed, 3u);
  EXPECT_EQ(calls, 3);
  EXPECT_EQ(reg.reinit("next", [](auto&) { return true; }), SoRegistryStatus::kOk);
}

TEST(EngineRegistry, CleanupLogsEveryFailureAndPreservesTheOriginalResult) {
  SoEngineRegistry<FailingReleaseEngine> reg(std::chrono::milliseconds(100));
  int calls = 0;
  for (const char* id : {"alpha", "beta", "gamma"}) {
    ASSERT_EQ(reg.reinit(id, [&](FailingReleaseEngine& e) {
      e = {id, &calls};
      return true;
    }), SoRegistryStatus::kOk);
  }
  testing::internal::CaptureStderr();
  const auto shutdown = sherpaonnx::SoRemoveAllGuarded("test", reg);
  EXPECT_EQ(reg.reinit("bad", [&](FailingReleaseEngine& e) {
    e = {"failed candidate", &calls};
    return false;
  }), SoRegistryStatus::kLoadFailed);
  EXPECT_THROW(reg.reinit("throw", [&](FailingReleaseEngine& e) -> bool {
    e = {"throwing candidate", &calls};
    throw std::logic_error("original load exception");
  }), std::logic_error);
  EXPECT_EQ(reg.reinit("gone", [&](FailingReleaseEngine& e) {
    e = {"discarded candidate", &calls};
    EXPECT_EQ(reg.remove("gone"), SoRegistryStatus::kOk);
    return true;
  }), SoRegistryStatus::kNotFound);
  const auto log = testing::internal::GetCapturedStderr();
  for (const char* failure : {"alpha", "beta", "gamma", "failed candidate", "throwing candidate",
                              "discarded candidate"}) {
    EXPECT_NE(log.find(failure), std::string::npos) << failure;
  }
  EXPECT_EQ(calls, 6);
  EXPECT_TRUE(shutdown.failure);
  EXPECT_EQ(shutdown.removed, 3u);
  EXPECT_EQ(reg.reinit("retry", [](auto&) { return true; }), SoRegistryStatus::kOk);
}

TEST(EngineRegistry, GuardedShutdownReportsFirstFailureAndReleasesEveryRegistry) {
  SoEngineRegistry<FailingReleaseEngine> first, second, third;
  int calls = 0;
  auto load = [&](const char* message) {
    return [&, message](FailingReleaseEngine& e) {
      e = {message, &calls};
      return true;
    };
  };
  ASSERT_EQ(first.reinit("a", load("first failure")), SoRegistryStatus::kOk);
  ASSERT_EQ(second.reinit("b", load("second failure")), SoRegistryStatus::kOk);
  ASSERT_EQ(third.reinit("c", load(nullptr)), SoRegistryStatus::kOk);
  testing::internal::CaptureStderr();
  const auto result = sherpaonnx::SoRemoveAllGuarded("first", first, "second", second, "third", third);
  const auto log = testing::internal::GetCapturedStderr();
  EXPECT_NE(log.find("first: shutdown failed: first failure"), std::string::npos);
  EXPECT_NE(log.find("second: shutdown failed: second failure"), std::string::npos);
  EXPECT_EQ(result.removed, 3u);
  ASSERT_TRUE(result.failure);
  EXPECT_NE(result.failure->message.find("first failure"), std::string::npos);
  EXPECT_EQ(calls, 3);
  EXPECT_FALSE(first.registered("a"));
  EXPECT_FALSE(second.registered("b"));
  EXPECT_FALSE(third.registered("c"));
}

TEST(EngineRegistry, GuardedShutdownDefersReleaseUntilTheLastLeaseEnds) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  ASSERT_EQ(reg.reinit("a", Load("old")), SoRegistryStatus::kOk);
  auto held = reg.acquire("a");
  auto last = reg.acquire("a");
  const auto result = sherpaonnx::SoRemoveAllGuarded("test", reg);
  EXPECT_FALSE(result.failure);
  EXPECT_EQ(result.removed, 1u);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_FALSE(reg.acquire("a"));
  held.reset();
  EXPECT_TRUE(last->loaded);
  EXPECT_EQ(reg.reinit("a", Load("new")), SoRegistryStatus::kBusy);
  EXPECT_EQ(FakeEngine::releases.load(), 0);
  last.reset();
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("a", Load("new")), SoRegistryStatus::kOk);
}

TEST(EngineRegistry, GuardedShutdownCannotReopenAnIdBeingReinitialized) {
  FakeEngine::Reset();
  Registry reg(std::chrono::milliseconds(50));
  ASSERT_EQ(reg.reinit("a", Load("old")), SoRegistryStatus::kOk);
  auto held = reg.acquire("a");
  auto status = reg.reinit("a", Load("unused"), [&] {
    EXPECT_FALSE(sherpaonnx::SoRemoveAllGuarded("test", reg).failure);
  });
  EXPECT_EQ(status, SoRegistryStatus::kNotFound);
  EXPECT_FALSE(reg.registered("a"));
  EXPECT_TRUE(held->loaded);
  held.reset();
  EXPECT_EQ(FakeEngine::releases.load(), 1);
  EXPECT_EQ(reg.reinit("a", Load("new")), SoRegistryStatus::kOk);
}

TEST(EngineRegistry, GuardedDestroyDistinguishesAllocationAndReleaseFailures) {
  SoEngineRegistry<FailingReleaseEngine> reg(std::chrono::milliseconds(100));
  sherpaonnx::NativeRunFailure failure;
  SoRegistryStatus status = SoRegistryStatus::kOk;
  ASSERT_EQ(reg.reinit("a", [](FailingReleaseEngine& e) {
    e.failure = "destroy failed";
    return true;
  }), SoRegistryStatus::kOk);
  EXPECT_FALSE(sherpaonnx::SoRemoveGuarded(reg, "a", SoNoQuiesce(), &status, &failure));
  EXPECT_FALSE(failure.outOfMemory);
  EXPECT_FALSE(reg.registered("a"));
  ASSERT_EQ(reg.reinit("b", [](auto&) { return true; }), SoRegistryStatus::kOk);
  EXPECT_FALSE(sherpaonnx::SoRemoveGuarded(reg, "b", [] { throw std::bad_alloc(); }, &status, &failure));
  EXPECT_TRUE(failure.outOfMemory);
  EXPECT_FALSE(reg.registered("b"));
  EXPECT_EQ(reg.reinit("next", [](auto&) { return true; }), SoRegistryStatus::kOk);
}


TEST(SoInitErrors, UsesSharedWordingAndKeepsDetectorDetail) {
  using namespace sherpaonnx::so_init;
  EXPECT_EQ(CustomNeedsConcreteType("ced").message, "a custom init needs a concrete modelType: ced");
  EXPECT_EQ(CustomNeedsPaths().message, "a custom init needs modelPaths");
  EXPECT_EQ(AutoNeedsModelDir().message, "an auto init needs modelDir");
  EXPECT_EQ(BadModelType("ced", true).message, "option 'modelType' must be ced (or auto)");
  EXPECT_EQ(BadModelType("ced", false).message, "option 'modelType' must be ced");
  EXPECT_EQ(DetectFailed("/models", "", "audio tagging model").message,
            "no audio tagging model detected in /models");
  EXPECT_EQ(DetectFailed("/models", "Detector detail", "audio tagging model").message,
            "Detector detail");
}
