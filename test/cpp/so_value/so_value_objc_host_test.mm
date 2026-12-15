// The iOS so::Value converter (ios/common/SoValueObjC.h) on the macOS host: the Foundation
// structure it builds has the same snapshot as the Android structure of the same value
// (so_value_snapshot.h), invalid UTF-8 becomes U+FFFD like on Android, and a Null map entry is
// absent while a Null array element is NSNull.

#import <Foundation/Foundation.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "SoValueObjC.h"
#include "live_event_samples.h"
#include "so_value_snapshot.h"
#include "result_samples.h"

TEST(SoObjC, NativeBridgeExceptionKeepsTheCause) {
  @autoreleasepool {
    @try {
      throw std::runtime_error("decode failed");
    } @catch (NSException *exception) {
      FAIL() << "unexpected Objective-C exception";
    } @catch (...) {
      EXPECT_EQ(Utf8FromNSString(SoCaughtExceptionMessage(@"fallback")), "decode failed");
    }
  }
}

namespace {

std::string UnitsOf(NSString *s) {
  const NSUInteger n = [s length];
  std::u16string units(n, u'\0');
  [s getCharacters:reinterpret_cast<unichar *>(units.data()) range:NSMakeRange(0, n)];
  return so_test::EscapeUnits(units.data(), units.size());
}

std::string Snapshot(id o) {
  if (o == nil || o == [NSNull null]) return "null";
  if ([o isKindOfClass:[NSString class]]) return "s:" + UnitsOf(o);
  if ([o isKindOfClass:[NSNumber class]]) {
    NSNumber *n = o;
    if (CFGetTypeID((__bridge CFTypeRef)n) == CFBooleanGetTypeID()) return [n boolValue] ? "b:1" : "b:0";
    if (strcmp([n objCType], "d") == 0 || strcmp([n objCType], "f") == 0) {
      return "d:" + so_test::DoubleText([n doubleValue]);
    }
    return "i:" + std::to_string([n longLongValue]);
  }
  if ([o isKindOfClass:[NSArray class]]) {
    std::string out = "[";
    bool first = true;
    for (id item in (NSArray *)o) {
      if (!first) out += ",";
      first = false;
      out += Snapshot(item);
    }
    return out + "]";
  }
  if ([o isKindOfClass:[NSDictionary class]]) {
    std::vector<std::pair<std::string, std::string>> rows;
    for (NSString *key in (NSDictionary *)o) rows.emplace_back(UnitsOf(key), Snapshot(((NSDictionary *)o)[key]));
    std::sort(rows.begin(), rows.end());
    std::string out = "{";
    for (size_t i = 0; i < rows.size(); ++i) {
      if (i) out += ",";
      out += rows[i].first + "=" + rows[i].second;
    }
    return out + "}";
  }
  return "?";
}

}  // namespace

TEST(SoValueObjC, StructureEqualsTheSharedSnapshot) {
  for (const auto &sample : so_test::Samples()) {
    @autoreleasepool {
      id out = SoValueToObjC(sample.second);
      EXPECT_EQ(Snapshot(out), so_test::ExpectedSnapshot(sample.second)) << sample.first;
    }
  }
}

// The live event payloads (common/events) through the iOS converter: the structure equals the
// frozen JS wire, the same lines the Android converter and the builders are held to.
TEST(SoValueObjC, LiveEventPayloadsEqualTheirFrozenWire) {
  const auto goldens = events_test::Goldens();
  ASSERT_FALSE(goldens.empty());
  for (const auto &sample : events_test::EventSamples()) {
    @autoreleasepool {
      NSDictionary *out = SoValueToNSDictionary(sample.second);
      auto it = goldens.find(sample.first);
      ASSERT_NE(it, goldens.end()) << sample.first;
      EXPECT_EQ(Snapshot(out), it->second) << sample.first;
    }
  }
}

TEST(SoValueObjC, InvalidUtf8BecomesReplacementCharacters) {
  @autoreleasepool {
    NSString *s = NSStringFromUtf8(std::string("a\xE6\xB5z"));
    ASSERT_EQ([s length], 3u);
    EXPECT_EQ([s characterAtIndex:0], 'a');
    EXPECT_EQ([s characterAtIndex:1], 0xFFFD);
    EXPECT_EQ([s characterAtIndex:2], 'z');
  }
}

TEST(SoValueObjC, NullMapEntryIsAbsentNullArrayElementIsNSNull) {
  @autoreleasepool {
    so::Value map = so::Value::MakeMap();
    map.Set("gone", so::Value());
    so::Value array = so::Value::MakeArray();
    array.Push(so::Value());
    map.Set("list", std::move(array));
    NSDictionary *dict = SoValueToNSDictionary(map);
    EXPECT_EQ(dict[@"gone"], nil);
    EXPECT_EQ(((NSArray *)dict[@"list"])[0], [NSNull null]);
  }
}

TEST(SoValueObjC, PackedRowsAreNumericArrays) {
  @autoreleasepool {
    auto map = so::Value::MakeMap();
    map.Set("scores", so::Value::Float32Array({0.125f, -0.1f, 2.f}));
    map.Set("ids", so::Value::Int32Array({INT32_MIN, -1, INT32_MAX}));
    map.Set("empty", so::Value::Float32Array({}));
    map.Set("times", so::Value::Int64Array({INT64_MIN, 16777217, INT64_MAX}));
    NSDictionary *out = SoValueToNSDictionary(map);
    EXPECT_TRUE([out[@"scores"] isEqualToArray:(@[@0.125f, @(-0.1f), @2.f])]);
    EXPECT_TRUE([out[@"ids"] isEqualToArray:(@[@(INT32_MIN), @(-1), @(INT32_MAX)])]);
    EXPECT_TRUE([out[@"times"] isEqualToArray:(@[@(INT64_MIN), @16777217, @(INT64_MAX)])]);
    EXPECT_TRUE([out[@"empty"] isEqualToArray:@[]]);
    EXPECT_TRUE([SoValueToObjC(so::Value::Int32Array({})) isEqualToArray:@[]]);
  }
}

TEST(SoValueObjC, ResultsMatchFrozenWire) {
  const auto goldens = result_test::Goldens();
  const auto samples = result_test::All();
  ASSERT_EQ(goldens.size(), samples.size());
  for (const auto &[name, value] : samples) {
    @autoreleasepool {
      EXPECT_EQ(Snapshot(SoValueToObjC(value)), goldens.at(name)) << name;
    }
  }
}
