// The shared builders of the live text / segment events (common/events): the exact JS wire of
// each event (live_event_payload_goldens.txt), annotation hit / miss, the optional confidence,
// and a payload that stays a handful of nodes.

#include <gtest/gtest.h>

#include "live_event_samples.h"
#include "seg_engine_annotation_stub.h"
#include "so_value_snapshot.h"

namespace {

using namespace sherpaonnx::events;

TEST(LiveEventJsValue, EveryEventEqualsItsFrozenWire) {
  const auto goldens = events_test::Goldens();
  ASSERT_FALSE(goldens.empty()) << "golden file not readable";
  const auto samples = events_test::EventSamples();
  EXPECT_EQ(samples.size(), goldens.size());
  for (const auto& sample : samples) {
    auto it = goldens.find(sample.first);
    ASSERT_NE(it, goldens.end()) << sample.first;
    EXPECT_EQ(so_test::ExpectedSnapshot(sample.second), it->second) << sample.first;
  }
}

TEST(LiveEventJsValue, ConfidenceKeyIsAbsentWithoutAConfidence) {
  const SegRecord plain = events_test::Record("s", "speech", "a", 0, 10, 16000, 5);
  const so::Value out = BuildLiveSegmentAppendedValue("b", plain, 0, 1, LiveSegmentAnnotation{}, 1);
  const so::Value* confidence = out.Find("confidence");
  ASSERT_NE(confidence, nullptr);
  EXPECT_TRUE(confidence->IsNull());  // a Null entry is not converted: the key is absent on JS
  EXPECT_EQ(so_test::ExpectedSnapshot(out).find("confidence"), std::string::npos);

  SegRecord confident = plain;
  confident.hasConfidence = true;
  confident.confidence = 0.25;
  EXPECT_NE(so_test::ExpectedSnapshot(BuildLiveSegmentAppendedValue(
                "b", confident, 0, 1, LiveSegmentAnnotation{}, 1))
                .find("\"confidence\"=d:0.25"),
            std::string::npos);
}

TEST(LiveEventJsValue, AnnotationHitAndMissOfTheEngineStore) {
  events_test::ClearStubAnnotations();
  const LiveSegmentAnnotation miss = PeekLiveSegmentAnnotation("seg-x");
  EXPECT_FALSE(miss.present);
  const SegRecord rec = events_test::Record("seg-x", "speech", "a", 0, 10, 16000, 5);
  const std::string missSnapshot =
      so_test::ExpectedSnapshot(BuildLiveSegmentAppendedValue("b", rec, 0, 1, miss, 42));
  EXPECT_NE(missSnapshot.find("\"reason\"=s:\"manual_commit\""), std::string::npos);
  EXPECT_NE(missSnapshot.find("\"source\"=s:\"manual\""), std::string::npos);
  EXPECT_NE(missSnapshot.find("\"createdAtMs\"=i:42"), std::string::npos);

  events_test::SetStubAnnotation("seg-x", "max_length", "text_engine", 777);
  const LiveSegmentAnnotation hit = PeekLiveSegmentAnnotation("seg-x");
  ASSERT_TRUE(hit.present);
  const std::string hitSnapshot =
      so_test::ExpectedSnapshot(BuildLiveSegmentAppendedValue("b", rec, 0, 1, hit, 42));
  EXPECT_NE(hitSnapshot.find("\"reason\"=s:\"max_length\""), std::string::npos);
  EXPECT_NE(hitSnapshot.find("\"source\"=s:\"text_engine\""), std::string::npos);
  EXPECT_NE(hitSnapshot.find("\"createdAtMs\"=i:777"), std::string::npos);
  events_test::ClearStubAnnotations();
}

TEST(LiveEventJsValue, PayloadsAreFlatMapsOfAFewNodes) {
  for (const auto& sample : events_test::EventSamples()) {
    ASSERT_EQ(sample.second.kind(), so::Value::Kind::Map) << sample.first;
    EXPECT_LE(sample.second.CountNodes(), 15u) << sample.first;
  }
}

}  // namespace
