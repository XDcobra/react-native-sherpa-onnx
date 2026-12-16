// The shared execution-provider probe (ort/ProviderProbe.h): the placement check, the output
// comparison with cpu, the pre-check outcomes with injected host facts, and (on an Apple
// host) a real Core ML session. cpu is the baseline everywhere.

#include <gtest/gtest.h>
#include <unistd.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include "image_mapped.h"
#include "onnx_test_models.h"
#include "ort/ApplyOrtProvider.h"
#include "ort/CoreMlConfig.h"
#include "ort/ProviderLadder.h"
#include "ort/ProviderProbe.h"
#include "ort/QnnRuntime.h"
#include "probe_test_models.h"

namespace fs = std::filesystem;
using namespace sherpa_onnx;

namespace {

// probe-sign.onnx (96 bytes, scripts/make-probe-models.py): y = Sign(x), float32 (1, 8).
// No execution provider takes Sign, so a session of any provider keeps it on cpu.
const unsigned char kProbeSignModel[] = {
    0x08, 0x08, 0x12, 0x10, 0x73, 0x68, 0x65, 0x72, 0x70, 0x61, 0x2d, 0x6f, 0x6e, 0x6e, 0x78, 0x2d,
    0x74, 0x65, 0x73, 0x74, 0x3a, 0x44, 0x0a, 0x0c, 0x0a, 0x01, 0x78, 0x12, 0x01, 0x79, 0x22, 0x04,
    0x53, 0x69, 0x67, 0x6e, 0x12, 0x0a, 0x70, 0x72, 0x6f, 0x62, 0x65, 0x5f, 0x73, 0x69, 0x67, 0x6e,
    0x5a, 0x13, 0x0a, 0x01, 0x78, 0x12, 0x0e, 0x0a, 0x0c, 0x08, 0x01, 0x12, 0x08, 0x0a, 0x02, 0x08,
    0x01, 0x0a, 0x02, 0x08, 0x08, 0x62, 0x13, 0x0a, 0x01, 0x79, 0x12, 0x0e, 0x0a, 0x0c, 0x08, 0x01,
    0x12, 0x08, 0x0a, 0x02, 0x08, 0x01, 0x0a, 0x02, 0x08, 0x08, 0x42, 0x04, 0x0a, 0x00, 0x10, 0x0d,
};

class TempFile {
 public:
  TempFile(const std::string& content) {
    static int n = 0;
    path_ = (fs::temp_directory_path() /
             ("sherpa-onnx-probe-test-" + std::to_string(::getpid()) + "-" + std::to_string(n++) + ".config"))
                .string();
    std::ofstream(path_) << content;
  }
  ~TempFile() {
    std::error_code ec;
    fs::remove(path_, ec);
  }
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

HostFacts Android(int api) {
  HostFacts f;
  f.platform = HostPlatform::kAndroid;
  f.android_api = api;
  return f;
}

HostFacts AndroidSoc(int api, const char* manufacturer, const char* model) {
  HostFacts f = Android(api);
  f.soc_manufacturer = manufacturer;
  f.soc_model = model;
  return f;
}

HostFacts Ios(int major, int minor = 0) {
  HostFacts f;
  f.platform = HostPlatform::kIos;
  f.os_major = major;
  f.os_minor = minor;
  return f;
}

ProviderProbeRequest Request(const std::string& provider) {
  ProviderProbeRequest r;
  r.provider = provider;
  return r;
}

class ProviderProbeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ClearHostFactsForTesting();
    ClearOrtAvailableProvidersForTesting();
  }
  void TearDown() override {
    ClearHostFactsForTesting();
    ClearOrtAvailableProvidersForTesting();
    SetProbeOutputOffsetForTesting(0.0);
    SetProbePlacementUnknownForTesting(false);
  }
  // What a device build lists (the host ONNX Runtime has Core ML and cpu only).
  static void ListAll() {
    SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "XnnpackExecutionProvider",
                                        "NnapiExecutionProvider", "QNNExecutionProvider",
                                        "CPUExecutionProvider"});
  }
};

}  // namespace

// ---- the comparison ------------------------------------------------------------------------

TEST(ProbeValuesMatchTest, FloatsWithinReducedPrecisionTolerance) {
  EXPECT_TRUE(ProbeValuesMatch({1.0, -2.0, 0.0}, {1.0, -2.0, 0.0}, false));
  EXPECT_TRUE(ProbeValuesMatch({100.0}, {100.9}, false));   // 1 % relative
  EXPECT_FALSE(ProbeValuesMatch({100.0}, {102.5}, false));  // 2.5 %
  EXPECT_TRUE(ProbeValuesMatch({0.0}, {0.009}, false));     // absolute floor
  EXPECT_FALSE(ProbeValuesMatch({0.0}, {0.05}, false));
}

TEST(ProbeValuesMatchTest, IntegersMustBeEqual) {
  EXPECT_TRUE(ProbeValuesMatch({1.0, 2.0}, {1.0, 2.0}, true));
  EXPECT_FALSE(ProbeValuesMatch({1.0, 2.0}, {1.0, 3.0}, true));
}

TEST(ProbeValuesMatchTest, NanAndInfinity) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  EXPECT_TRUE(ProbeValuesMatch({nan}, {nan}, false));
  EXPECT_FALSE(ProbeValuesMatch({nan}, {1.0}, false));
  EXPECT_FALSE(ProbeValuesMatch({1.0}, {nan}, false));
  EXPECT_TRUE(ProbeValuesMatch({inf}, {inf}, false));
  EXPECT_FALSE(ProbeValuesMatch({inf}, {-inf}, false));
  EXPECT_FALSE(ProbeValuesMatch({inf}, {1e30}, false));
}

TEST(ProbeValuesMatchTest, DifferentSizesNeverMatch) {
  EXPECT_FALSE(ProbeValuesMatch({1.0}, {1.0, 1.0}, false));
  EXPECT_TRUE(ProbeValuesMatch({}, {}, false));
}

// ---- cpu baseline, output mismatch ----------------------------------------------------------

TEST_F(ProviderProbeTest, CpuBuildsAndMatchesItself) {
  const ProviderProbeResult r = ProbeProvider(Request("cpu"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_FALSE(r.has_accelerator);
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.session_created);
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
  EXPECT_TRUE(r.reason.empty());
}

TEST_F(ProviderProbeTest, ADifferentOutputGivesNoCanInit) {
  SetProbeOutputOffsetForTesting(0.5);
  const ProviderProbeResult r = ProbeProvider(Request("cpu"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "output_mismatch");
  EXPECT_TRUE(r.session_created);
  EXPECT_TRUE(r.output_checked);
  EXPECT_FALSE(r.output_matches);
}

TEST_F(ProviderProbeTest, ACallersModelIsTheOneProbed) {
  ProviderProbeRequest req = Request("cpu");
  req.model = ProviderProbeModel();
  EXPECT_TRUE(ProbeProvider(req).can_init);
  req.model = {1, 2, 3, 4};
  const ProviderProbeResult bad = ProbeProvider(req);
  EXPECT_FALSE(bad.can_init);
  EXPECT_EQ(bad.reason, "create_failed");
  EXPECT_FALSE(bad.message.empty());
}


// ---- the synthetic inputs and the baseline rules (L3-1, L3-2) ---------------------------------
//
// Models are built in the test (onnx_test_models.h). Each one stands for a class of real models:
// integer and boolean inputs, string inputs, dynamic dimensions, a model that cannot run with
// the probe's inputs, a size over the cap and half precision.

namespace {

using onnx_test::Attribute;
using onnx_test::BuildModel;
using onnx_test::Int64Constant;
using onnx_test::Node;
using onnx_test::ValueInfo;
using namespace onnx_test;  // DataType values

ProviderProbeRequest RequestWith(const std::string& provider, const onnx_test::Bytes& model) {
  ProviderProbeRequest r;
  r.provider = provider;
  r.model.assign(model.begin(), model.end());
  return r;
}

// y = Cast(ids, float) + x: an int64 input next to a float one.
onnx_test::Bytes Int64PlusFloatModel() {
  return BuildModel("int64_float",
                    {Node{"Cast", {"ids"}, {"c"}, {Attribute{"to", 1}}}, Node{"Add", {"c", "x"}, {"y"}, {}}}, {},
                    {ValueInfo{"ids", kInt64, {1, 4}}, ValueInfo{"x", kFloat, {1, 4}}},
                    {ValueInfo{"y", kFloat, {1, 4}}});
}

}  // namespace

TEST_F(ProviderProbeTest, Int64AndFloatInputsAreSynthesizedAndChecked) {
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", Int64PlusFloatModel()));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
  // The floats of the checked output are compared: a shifted provider output is caught.
  SetProbeOutputOffsetForTesting(0.5);
  const ProviderProbeResult bad = ProbeProvider(RequestWith("cpu", Int64PlusFloatModel()));
  EXPECT_EQ(bad.reason, "output_mismatch");
}

TEST_F(ProviderProbeTest, BooleanInputIsSynthesizedAsFalse) {
  const auto model = BuildModel(
      "bool_where", {Node{"Neg", {"x"}, {"nx"}, {}}, Node{"Where", {"m", "x", "nx"}, {"y"}, {}}}, {},
      {ValueInfo{"m", kBool, {1, 4}}, ValueInfo{"x", kFloat, {1, 4}}}, {ValueInfo{"y", kFloat, {1, 4}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);
}

TEST_F(ProviderProbeTest, IntegerOutputsAreComparedExactlyAndIgnoreTheFloatTolerance) {
  const auto model =
      BuildModel("int_add", {Node{"Add", {"ids", "ids"}, {"y"}, {}}}, {}, {ValueInfo{"ids", kInt64, {1, 4}}},
                 {ValueInfo{"y", kInt64, {1, 4}}});
  SetProbeOutputOffsetForTesting(0.5);  // only floats are shifted
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
}

TEST_F(ProviderProbeTest, DynamicDimensionsAreOne) {
  const auto model = BuildModel("dynamic", {Node{"Relu", {"x"}, {"y"}, {}}}, {},
                                {ValueInfo{"x", kFloat, {-1, 8}}}, {ValueInfo{"y", kFloat, {-1, 8}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);
}

TEST_F(ProviderProbeTest, AStringInputHasNoBaselineSoPlacementAloneDecides) {
  const auto model = BuildModel("string_identity", {Node{"Identity", {"s"}, {"y"}, {}}}, {},
                                {ValueInfo{"s", kString, {1}}}, {ValueInfo{"y", kString, {1}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.session_created);
  EXPECT_FALSE(r.output_checked);  // no cpu baseline: the output is not compared
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
}

TEST_F(ProviderProbeTest, AModelThatCannotRunOnCpuWithTheProbesInputsHasNoBaseline) {
  // Reshape of a dynamic-length input to 2x3 fails at run time for the probe's length of 1.
  const auto model = BuildModel("reshape_fails", {Node{"Reshape", {"x", "shape"}, {"y"}, {}}},
                                {Int64Constant("shape", {2, 3})}, {ValueInfo{"x", kFloat, {-1}}},
                                {ValueInfo{"y", kFloat, {2, 3}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.session_created);
  EXPECT_FALSE(r.output_checked);
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
}

TEST_F(ProviderProbeTest, AnInputOverTheElementCapHasNoBaseline) {
  const auto model = BuildModel("big_input", {Node{"Relu", {"x"}, {"y"}, {}}}, {},
                                {ValueInfo{"x", kFloat, {1, 5000000}}}, {ValueInfo{"y", kFloat, {1, 5000000}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.session_created);
  EXPECT_FALSE(r.output_checked);
  EXPECT_TRUE(r.can_init);
}

TEST_F(ProviderProbeTest, HalfPrecisionInputsAndOutputsAreChecked) {
  const auto model = BuildModel(
      "half_relu",
      {Node{"Cast", {"x"}, {"c"}, {Attribute{"to", 1}}}, Node{"Relu", {"c"}, {"r"}, {}},
       Node{"Cast", {"r"}, {"y"}, {Attribute{"to", kFloat16}}}},
      {}, {ValueInfo{"x", kFloat16, {1, 8}}}, {ValueInfo{"y", kFloat16, {1, 8}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
  SetProbeOutputOffsetForTesting(0.5);  // a half output is a float output for the comparison
  EXPECT_EQ(ProbeProvider(RequestWith("cpu", model)).reason, "output_mismatch");
}

TEST_F(ProviderProbeTest, BFloat16InputsAndOutputsAreChecked) {
  const auto model = BuildModel(
      "bfloat_relu",
      {Node{"Cast", {"x"}, {"c"}, {Attribute{"to", 1}}}, Node{"Relu", {"c"}, {"r"}, {}},
       Node{"Cast", {"r"}, {"y"}, {Attribute{"to", kBFloat16}}}},
      {}, {ValueInfo{"x", kBFloat16, {1, 8}}}, {ValueInfo{"y", kBFloat16, {1, 8}}});
  const ProviderProbeResult r = ProbeProvider(RequestWith("cpu", model));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);
}

TEST_F(ProviderProbeTest, AViewOfTheModelIsProbedWithoutACopy) {
  const onnx_test::Bytes bytes = Int64PlusFloatModel();
  ProviderProbeRequest req = Request("cpu");
  req.model_view = bytes.data();
  req.model_view_size = bytes.size();
  EXPECT_TRUE(req.model.empty());
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.output_checked);  // the caller's model, not the built-in one
  // The view wins over the vector, and an empty view is the built-in model.
  ProviderProbeRequest empty = Request("cpu");
  const unsigned char byte = 0;
  empty.model_view = &byte;
  empty.model_view_size = 0;
  EXPECT_FALSE(empty.HasModel());
}

// ---- XNNPACK: ONNX Runtime does not record its single-node assignments (L-xnnpack) ------------
//
// The nodes of an EP that prefers the NHWC layout and runs static kernels are assigned before
// ONNX Runtime records subgraphs, so the assignment info of a session with XNNPACK lists only
// what went elsewhere: the cpu nodes, the Transposes the layout pass wraps around Conv and pooling
// (on cpu, recorded, absent from the model), and the groups XNNPACK fused (recorded under XNNPACK).
// The probe derives the placement per operator type from a cpu session of the same model.

namespace {

OrtOpCounts CpuOps(const unsigned char* data, size_t size) {
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "sherpa-onnx-test");
  Ort::SessionOptions options;
  options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
  Ort::Session session(env, data, size, options);
  return GetOrtSessionOpCounts(&Ort::GetApi(), static_cast<const OrtSession*>(session));
}

OrtOpCounts GemmOps() {
  const auto& model = ProviderProbeModel();
  return CpuOps(model.data(), model.size());
}
OrtOpCounts ConvOps() {
  return CpuOps(probe_models::kConvModel, sizeof(probe_models::kConvModel));
}
OrtOpCounts ConvReluOps() {
  return CpuOps(probe_models::kConvReluModel, sizeof(probe_models::kConvReluModel));
}
OrtOpCounts QdqConvOps() {
  return CpuOps(probe_models::kQdqConvModel, sizeof(probe_models::kQdqConvModel));
}

// What ONNX Runtime records in an XNNPACK session: `others` under other EPs.
OrtSessionPlacement Recorded(const OrtOpCounts& others) {
  OrtSessionPlacement recorded;
  recorded.known = true;
  recorded.ep_omitted = true;
  recorded.other_ops = others;
  recorded.total_nodes = SumOpCounts(others);
  return recorded;
}

}  // namespace

TEST(PlacementOfAnOmittedEp, OnlyXnnpackIsOmitted) {
  EXPECT_TRUE(EpOmitsAssignedNodes("xnnpack"));
  for (const char* name : {"cpu", "coreml", "nnapi", "qnn"}) EXPECT_FALSE(EpOmitsAssignedNodes(name)) << name;
}

TEST(PlacementOfAnOmittedEp, TheBaselinesOfTheModelsAreWhatTheDerivationAssumes) {
  EXPECT_EQ(GemmOps(), (OrtOpCounts{{"Gemm", 1}, {"Relu", 1}}));
  EXPECT_EQ(ConvOps(), (OrtOpCounts{{"Conv", 1}}));
  EXPECT_EQ(ConvReluOps(), (OrtOpCounts{{"Conv", 1}, {"Relu", 1}}));
  const OrtOpCounts qdq = QdqConvOps();
  EXPECT_EQ(qdq.count("Transpose"), 0u);
  EXPECT_EQ(qdq.at("Conv"), 1u);
  EXPECT_GE(SumOpCounts(qdq), 4u);  // Conv and the Q/DQ nodes around it
}

TEST(PlacementOfAnOmittedEp, GemmWithRelu) {
  // XNNPACK took Gemm (unrecorded); Relu runs on cpu and is recorded.
  const OrtSessionPlacement p = DerivePlacementWithBaseline(Recorded({{"Relu", 1}}), GemmOps());
  EXPECT_TRUE(p.known);
  EXPECT_EQ(p.ep_nodes, 1u);
  EXPECT_EQ(p.partitions, 1u);
  EXPECT_EQ(p.total_nodes, 2u);
}

TEST(PlacementOfAnOmittedEp, ALoneConvIsNotHiddenByTheInsertedTransposes) {
  // Conv is unrecorded; the layout pass put two Transposes on cpu around it and they are recorded.
  // A count difference (1 - 2) would say "no nodes".
  const OrtSessionPlacement p = DerivePlacementWithBaseline(Recorded({{"Transpose", 2}}), ConvOps());
  EXPECT_TRUE(p.known);
  EXPECT_EQ(p.ep_nodes, 1u);
  EXPECT_EQ(p.partitions, 1u);
}

TEST(PlacementOfAnOmittedEp, AFusedConvReluRecordedUnderTheProviderCountsAsTheProviders) {
  // The fused group is recorded under XNNPACK, so it is not among the others'; two Transposes are.
  const OrtSessionPlacement p = DerivePlacementWithBaseline(Recorded({{"Transpose", 2}}), ConvReluOps());
  EXPECT_EQ(p.ep_nodes, 2u);
  // Only the Relu left to cpu (the activation was not fused): Conv is the provider's.
  const OrtSessionPlacement q =
      DerivePlacementWithBaseline(Recorded({{"Transpose", 2}, {"Relu", 1}}), ConvReluOps());
  EXPECT_EQ(q.ep_nodes, 1u);
}

TEST(PlacementOfAnOmittedEp, AQuantizedGroupRecordedUnderTheProviderCountsAsTheProviders) {
  const OrtOpCounts baseline = QdqConvOps();
  // Every node of the model is in the XNNPACK QDQ group; the layout pass added two Transposes.
  const OrtSessionPlacement all = DerivePlacementWithBaseline(Recorded({{"Transpose", 2}}), baseline);
  EXPECT_EQ(all.ep_nodes, SumOpCounts(baseline));
  // Only the Conv group is XNNPACK's; the Q/DQ nodes at the input and output stay on cpu.
  OrtOpCounts on_cpu = baseline;
  on_cpu.at("Conv") = 0;
  on_cpu["Transpose"] = 2;
  const OrtSessionPlacement part = DerivePlacementWithBaseline(Recorded(on_cpu), baseline);
  EXPECT_EQ(part.ep_nodes, 1u);
}

TEST(PlacementOfAnOmittedEp, NoNodeTakenIsNoNodesForEveryModel) {
  for (const OrtOpCounts& baseline : {GemmOps(), ConvOps(), ConvReluOps(), QdqConvOps()}) {
    // Nothing claimed: no layout pass, the recorded graph equals the baseline.
    const OrtSessionPlacement p = DerivePlacementWithBaseline(Recorded(baseline), baseline);
    EXPECT_TRUE(p.known);
    EXPECT_EQ(p.ep_nodes, 0u);
    EXPECT_EQ(p.partitions, 0u);
    // Extra recorded nodes (a Transpose the model does not have) never make a negative or a credit.
    OrtOpCounts more = baseline;
    more["Transpose"] += 2;
    EXPECT_EQ(DerivePlacementWithBaseline(Recorded(more), baseline).ep_nodes, 0u);
  }
}

TEST(PlacementOfAnOmittedEp, EveryNodeOnTheProvider) {
  const OrtSessionPlacement p = DerivePlacementWithBaseline(Recorded({}), GemmOps());
  EXPECT_TRUE(p.known);
  EXPECT_EQ(p.ep_nodes, 2u);
  EXPECT_EQ(p.total_nodes, 2u);
}

TEST(PlacementOfAnOmittedEp, WithoutABaselineItIsUnknownNeverNoNodes) {
  EXPECT_FALSE(DerivePlacementWithBaseline(Recorded({}), OrtOpCounts{}).known);
}

TEST(PlacementOfAnOmittedEp, ARecordedEpKeepsItsPlacement) {
  OrtSessionPlacement recorded;
  recorded.known = true;
  recorded.partitions = 1;
  recorded.ep_nodes = 2;
  recorded.total_nodes = 2;
  const OrtSessionPlacement p = DerivePlacementWithBaseline(recorded, OrtOpCounts{{"Gemm", 7}});
  EXPECT_EQ(p.ep_nodes, 2u);
  EXPECT_EQ(p.total_nodes, 2u);
}

// The derivation relies on a cpu-only session recording every node of the graph.
TEST_F(ProviderProbeTest, ACpuSessionRecordsEveryNodeOfTheBuiltInModel) {
  const OrtApi* api = &Ort::GetApi();
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "sherpa-onnx-test");
  Ort::SessionOptions options;
  options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
  const auto& model = ProviderProbeModel();
  Ort::Session session(env, model.data(), model.size(), options);
  EXPECT_EQ(GetOrtSessionAssignedNodes(api, static_cast<const OrtSession*>(session)), 2u);  // Gemm, Relu
  Ort::SessionOptions without;
  Ort::Session unrecorded(env, model.data(), model.size(), without);
  EXPECT_EQ(GetOrtSessionAssignedNodes(api, static_cast<const OrtSession*>(unrecorded)), 0u);
}

TEST_F(ProviderProbeTest, TheBuiltInModelIsNotEmpty) {
  EXPECT_EQ(ProviderProbeModel().size(), 431u);
}

// ---- the pre-check with injected facts -----------------------------------------------------

TEST_F(ProviderProbeTest, NnapiBelowApi27IsNotUsable) {
  ListAll();
  for (int api : {21, 24, 26}) {
    SetHostFactsForTesting(Android(api));
    const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
    EXPECT_TRUE(r.provider_compiled) << api;
    EXPECT_FALSE(r.can_init) << api;
    EXPECT_EQ(r.reason, "os_version") << api;
    EXPECT_FALSE(r.session_created) << api;
  }
}

TEST_F(ProviderProbeTest, NnapiFromApi27GoesOnToTheSession) {
  ListAll();
  for (int api : {27, 33, 35}) {
    SetHostFactsForTesting(Android(api));
    const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
    EXPECT_TRUE(r.provider_compiled) << api;
    EXPECT_NE(r.reason, "os_version") << api;
    EXPECT_NE(r.reason, "platform") << api;
  }
}

TEST_F(ProviderProbeTest, NnapiOnApple) {
  ListAll();
  SetHostFactsForTesting(Ios(17));
  const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "platform");
}

TEST_F(ProviderProbeTest, ACompiledOutProviderIsNotCompiled) {
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  SetHostFactsForTesting(Android(33));
  const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "not_compiled");
}

TEST_F(ProviderProbeTest, AvailableProviderNamesAreLowerCaseAndAlwaysHaveCpu) {
  SetOrtAvailableProvidersForTesting({"QNNExecutionProvider", "NnapiExecutionProvider",
                                      "XnnpackExecutionProvider", "CoreMLExecutionProvider",
                                      "CPUExecutionProvider", "WebGpuExecutionProvider"});
  EXPECT_EQ(AvailableProviderNames(), (std::vector<std::string>{"qnn", "nnapi", "xnnpack", "coreml",
                                                                "cpu", "webgpu"}));
  SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider"});
  EXPECT_EQ(AvailableProviderNames(), (std::vector<std::string>{"coreml", "cpu"}));
  SetOrtAvailableProvidersForTesting({});
  EXPECT_EQ(AvailableProviderNames(), (std::vector<std::string>{"cpu"}));
}

TEST_F(ProviderProbeTest, XnnpackIsAcceleratedWhenCompiled) {
  ListAll();
  SetHostFactsForTesting(Android(33));
  ProviderProbeResult r = ProbeProvider(Request("xnnpack"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_TRUE(r.has_accelerator);
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  r = ProbeProvider(Request("xnnpack"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_FALSE(r.has_accelerator);
  EXPECT_FALSE(r.can_init);
}

TEST_F(ProviderProbeTest, XnnpackOnAnIosOnnxRuntimeBuiltWithoutIt) {
  SetOrtAvailableProvidersForTesting({"CoreMLExecutionProvider", "CPUExecutionProvider"});
  SetHostFactsForTesting(Ios(17));
  const ProviderProbeResult r = ProbeProvider(Request("xnnpack"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "not_compiled");
}

TEST_F(ProviderProbeTest, XnnpackOnIosIsAnOrdinaryProviderWhenListed) {
  SetOrtAvailableProvidersForTesting(
      {"CoreMLExecutionProvider", "XnnpackExecutionProvider", "CPUExecutionProvider"});
  SetHostFactsForTesting(Ios(17));
  const ProviderProbeResult r = ProbeProvider(Request("xnnpack"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_NE(r.reason, "platform");
}

TEST_F(ProviderProbeTest, CoreMlOnAndroidAndBelowIos15) {
  ListAll();
  SetHostFactsForTesting(Android(33));
  ProviderProbeResult r = ProbeProvider(Request("coreml"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "platform");
  for (int major : {13, 14}) {
    SetHostFactsForTesting(Ios(major));
    r = ProbeProvider(Request("coreml"));
    EXPECT_FALSE(r.can_init) << major;
    EXPECT_EQ(r.reason, "os_version") << major;
  }
  SetHostFactsForTesting(Ios(15, 0));
  EXPECT_EQ(ProbeProvider(Request("coreml")).reason, "os_version");
}

TEST_F(ProviderProbeTest, MessageWithAnEmojiPathIsValidUtf8) {
  ListAll();
  SetHostFactsForTesting(Android(33));
  // A path with a 4-byte character (and a cut-off sequence) comes back in the message.
  const std::string emoji = "/data/local/tmp/\xF0\x9F\x98\x80missing.cfg";
  ProviderProbeResult r = ProbeProvider(Request("nnapi:" + emoji));
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_NE(r.message.find("\xF0\x9F\x98\x80"), std::string::npos) << r.message;
  EXPECT_EQ(ValidUtf8(r.message), r.message);
  EXPECT_NE(r.ToJson().find("\xF0\x9F\x98\x80"), std::string::npos);
  r = ProbeProvider(Request("nnapi:/data/local/tmp/bad\xF0\x9F"));
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_EQ(ValidUtf8(r.message), r.message);
  EXPECT_EQ(ValidUtf8(r.ToJson()), r.ToJson());
}

// The probe applies the same OS boundaries as the ladder: NNAPI from API 27, Core ML from iOS 15.1.
TEST_F(ProviderProbeTest, OsBoundariesOfNnapiAndCoreMl) {
  ListAll();
  for (int api : {26, 27, 34, 35}) {
    SetHostFactsForTesting(Android(api));
    const ProviderProbeResult r = ProbeProvider(Request("nnapi"));
    EXPECT_EQ(r.reason == "os_version", api == 26) << api << " " << r.reason;
  }
  for (const auto& v : {std::make_pair(15, 0), std::make_pair(15, 1), std::make_pair(16, 0),
                        std::make_pair(17, 0), std::make_pair(26, 0)}) {
    SetHostFactsForTesting(Ios(v.first, v.second));
    const ProviderProbeResult r = ProbeProvider(Request("coreml"));
    const bool below = v.first == 15 && v.second == 0;
    EXPECT_EQ(r.reason == "os_version", below) << v.first << "." << v.second << " " << r.reason;
  }
  TempFile file("MLComputeUnits=CPUAndNeuralEngine\n");
  for (const auto& v : {std::make_pair(15, 1), std::make_pair(15, 4), std::make_pair(16, 0),
                        std::make_pair(17, 0), std::make_pair(26, 0)}) {
    SetHostFactsForTesting(Ios(v.first, v.second));
    const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
    const bool rejected = v.first == 15;
    EXPECT_EQ(r.reason == "options_rejected", rejected) << v.first << "." << v.second << " " << r.reason;
  }
}

TEST_F(ProviderProbeTest, NeuralEngineComputeUnitsNeedIos16) {
  ListAll();
  TempFile file("MLComputeUnits=CPUAndNeuralEngine\n");
  SetHostFactsForTesting(Ios(15, 4));
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_NE(r.message.find("iOS 16"), std::string::npos) << r.message;
}

TEST_F(ProviderProbeTest, AnAcceleratorHintIsTheCoreMlAnswer) {
  ListAll();
  SetHostFactsForTesting(Android(33));  // fails early; the accelerator answer is independent
  ProviderProbeRequest req = Request("coreml");
  EXPECT_FALSE(ProbeProvider(req).has_accelerator);
  req.accelerator_hint = 0;
  EXPECT_FALSE(ProbeProvider(req).has_accelerator);
  req.accelerator_hint = 1;
  EXPECT_TRUE(ProbeProvider(req).has_accelerator);
}

TEST_F(ProviderProbeTest, UnknownProviderAndUnreadableFile) {
  EXPECT_EQ(ProbeProvider(Request("tpu")).reason, "unknown_provider");
  const ProviderProbeResult r = ProbeProvider(Request("cpu:/no/such/file.config"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "options_rejected");
}

TEST_F(ProviderProbeTest, QnnPreChecksKeepTheirOwnRules) {
  ListAll();
  SetHostFactsForTesting(Ios(17));
  EXPECT_EQ(ProbeProvider(Request("qnn")).reason, "platform");
  SetOrtAvailableProvidersForTesting({"CPUExecutionProvider"});
  SetHostFactsForTesting(AndroidSoc(33, "QTI", "SM8650"));
  ProviderProbeResult r = ProbeProvider(Request("qnn"));
  EXPECT_FALSE(r.provider_compiled);
  EXPECT_EQ(r.reason, "not_compiled");
  // Compiled in: without a model there is nothing to probe (the bridge passes the QNN test model).
  ListAll();
  r = ProbeProvider(Request("qnn"));
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "create_failed");
}

// The device is judged from the native facts before any QNN library is loaded: the reasons are
// the ones of getQnnDeviceInfo and probeQnnRuntime, and no runtime probe runs (hasAccelerator
// stays false without touching libQnnHtp.so).
TEST_F(ProviderProbeTest, QnnRefusesADeviceThatIsNoEligibleQualcommPhoneBeforeAnyLibrary) {
  ListAll();
  // A copy of the stub under a name nothing else in this process uses: it is loaded only if the
  // probe touches the QNN libraries.
  const std::filesystem::path stub = std::filesystem::temp_directory_path() /
                                     ("qnn_probe_refusal_" + std::to_string(getpid()) + ".stub");
  std::filesystem::copy_file(QNN_STUB_LIB, stub, std::filesystem::copy_options::overwrite_existing);
  SetQnnLibrariesForTesting(stub.string(), stub.string());
  const struct {
    HostFacts facts;
    const char* reason;
  } cases[] = {
      {Android(33), "soc_unknown"},
      {AndroidSoc(34, "Mediatek", "MT6789"), "not_qualcomm"},
      {AndroidSoc(34, "Spreadtrum", "SC9863A"), "not_qualcomm"},
      {AndroidSoc(34, "QTI", "SM8150"), "unsupported_soc"},
  };
  for (const auto& c : cases) {
    SetHostFactsForTesting(c.facts);
    EXPECT_EQ(QnnDeviceReason(CurrentHostFacts()), c.reason);
    const ProviderProbeResult r = ProbeProvider(Request("qnn"));
    EXPECT_TRUE(r.provider_compiled) << c.reason;
    EXPECT_FALSE(r.has_accelerator) << c.reason;
    EXPECT_FALSE(r.can_init) << c.reason;
    EXPECT_EQ(r.reason, c.reason);
    EXPECT_FALSE(r.session_created) << c.reason;
  }
  SetHostFactsForTesting(Ios(17));
  EXPECT_EQ(QnnDeviceReason(CurrentHostFacts()), "platform");
  SetHostFactsForTesting(AndroidSoc(34, "QTI", "SM8650"));
  EXPECT_EQ(QnnDeviceReason(CurrentHostFacts()), "ok");
  // None of the refusals loaded or pinned a QNN library. The positive control: the same check
  // sees the stub when it is loaded, so the negative answer cannot pass for lack of a way to look.
  void* control = dlopen(stub.c_str(), RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(control, nullptr) << dlerror();
  EXPECT_TRUE(sherpa_onnx_test::IsImageMapped(stub));
  dlclose(control);
  EXPECT_FALSE(sherpa_onnx_test::IsImageMapped(stub));
  SetQnnLibrariesForTesting("", "");
  std::filesystem::remove(stub);
}

// ---- result JSON --------------------------------------------------------------------------

TEST(ProviderProbeResultTest, JsonHasTheThreeAnswersAndTheReason) {
  ProviderProbeResult r;
  r.provider_compiled = true;
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":true,"hasAccelerator":false,"canInit":false})");
  r.has_accelerator = true;
  r.reason = "no_nodes";
  r.message = "say \"hi\"\n";
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":true,"hasAccelerator":true,"canInit":false,)"
                        R"("reason":"no_nodes","message":"say \"hi\"\u000a"})");
  r.can_init = true;
  r.reason.clear();
  r.message.clear();
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":true,"hasAccelerator":true,"canInit":true})");
}

TEST(ProviderProbeResultTest, JsonReplacesMalformedUtf8InReasonAndMessage) {
  ProviderProbeResult r;
  r.reason = "failed_\xE2\x82";
  r.message = "café \xF0\x9F\x98\n";
  EXPECT_EQ(r.ToJson(), R"({"providerCompiled":false,"hasAccelerator":false,"canInit":false,)"
                        "\"reason\":\"failed_\xEF\xBF\xBD\","
                        "\"message\":\"café \xEF\xBF\xBD\\u000a\"}");
}

#if defined(__APPLE__)
// ---- a real Core ML session (the host ONNX Runtime lists Core ML) --------------------------

TEST_F(ProviderProbeTest, CoreMlTakesTheBuiltInModelAndMatchesCpu) {
  ProviderProbeRequest req = Request("coreml");
  req.accelerator_hint = 1;
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_TRUE(r.provider_compiled);
  EXPECT_TRUE(r.has_accelerator);
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_TRUE(r.placement_known);
  EXPECT_GE(r.partitions, 1u);
  EXPECT_GE(r.ep_nodes, 1u);
  EXPECT_TRUE(r.output_checked);
  EXPECT_TRUE(r.output_matches);
}

TEST_F(ProviderProbeTest, CoreMlWithAnMlProgramFile) {
  TempFile file("ModelFormat=MLProgram\n");
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_TRUE(r.can_init) << r.reason << ": " << r.message;
  EXPECT_GE(r.ep_nodes, 1u);
}

TEST_F(ProviderProbeTest, CoreMlOnIos17BuildsThroughTheSameParser) {
  SetHostFactsForTesting(Ios(17));
  TempFile file("ModelFormat=MLProgram\nMLComputeUnits=CPUAndNeuralEngine\n");
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_NE(r.reason, "os_version");
  EXPECT_NE(r.reason, "options_rejected") << r.message;
}

TEST_F(ProviderProbeTest, CoreMlRejectsAnUnknownKey) {
  TempFile file("NoSuchCoreMLOption=1\n");
  const ProviderProbeResult r = ProbeProvider(Request("coreml:" + file.path()));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "options_rejected");
  EXPECT_NE(r.message.find("NoSuchCoreMLOption"), std::string::npos) << r.message;
}

TEST_F(ProviderProbeTest, CoreMlThatTakesNoNodeIsNotUsable) {
  ProviderProbeRequest req = Request("coreml");
  req.model.assign(kProbeSignModel, kProbeSignModel + sizeof(kProbeSignModel));
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_TRUE(r.session_created);
  EXPECT_TRUE(r.placement_known);
  EXPECT_EQ(r.ep_nodes, 0u);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "no_nodes");
}

TEST_F(ProviderProbeTest, CoreMlOutputMismatchIsCaught) {
  SetProbeOutputOffsetForTesting(1.0);
  const ProviderProbeResult r = ProbeProvider(Request("coreml"));
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "output_mismatch");
  EXPECT_GE(r.ep_nodes, 1u);
}

TEST_F(ProviderProbeTest, CoreMlWithoutACpuBaselineIsJudgedByPlacementAlone) {
  // A string input cannot be synthesized: no baseline, no output check. Core ML takes no node of
  // an Identity over strings, so the placement check is what answers.
  const auto model = onnx_test::BuildModel(
      "string_identity", {onnx_test::Node{"Identity", {"s"}, {"y"}, {}}}, {},
      {onnx_test::ValueInfo{"s", onnx_test::kString, {1}}}, {onnx_test::ValueInfo{"y", onnx_test::kString, {1}}});
  ProviderProbeRequest req = Request("coreml");
  req.model.assign(model.begin(), model.end());
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_FALSE(r.output_checked);
  EXPECT_FALSE(r.can_init);
  EXPECT_TRUE(r.reason == "no_nodes" || r.reason == "create_failed") << r.reason;
}

TEST_F(ProviderProbeTest, PlacementThatOnnxRuntimeCannotReportIsNeverASilentPass) {
  SetProbePlacementUnknownForTesting(true);
  const ProviderProbeResult r = ProbeProvider(Request("coreml"));
  SetProbePlacementUnknownForTesting(false);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "placement_unknown");
  // cpu has no placement to check and is exempt.
  SetProbePlacementUnknownForTesting(true);
  const ProviderProbeResult cpu = ProbeProvider(Request("cpu"));
  SetProbePlacementUnknownForTesting(false);
  EXPECT_TRUE(cpu.can_init);
}

TEST_F(ProviderProbeTest, CoreMlWithGarbageModel) {
  ProviderProbeRequest req = Request("coreml");
  req.model = {1, 2, 3, 4};
  const ProviderProbeResult r = ProbeProvider(req);
  EXPECT_FALSE(r.can_init);
  EXPECT_EQ(r.reason, "create_failed");
}
#endif
