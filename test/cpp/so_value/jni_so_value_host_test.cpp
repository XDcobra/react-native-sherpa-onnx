// The Android so::Value converter (jni/jni_so_value.cpp) against a fake JNIEnv: the structure it
// builds equals the shared snapshot, the classes / method ids are resolved once per VM, no local
// ref leaks, and a failing JNI call anywhere fails the whole conversion (null result,
// ok == false, no exception left pending) instead of dropping a child.

#include <gtest/gtest.h>
#include <jni.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "SoValue.h"
#include "jni/jni_so_value.h"
#include "live_event_samples.h"
#include "so_value_snapshot.h"

namespace {

enum class K { Class, Bool, Int, Long, Double, String, List, Map };

struct Obj {
  K kind = K::Class;
  std::string className;
  int64_t i = 0;
  double d = 0;
  bool b = false;
  std::u16string s;
  std::vector<Obj*> items;
  std::vector<std::pair<Obj*, Obj*>> entries;
  bool live = true;
};

// Method ids: a small integer behind the opaque pointer.
enum Mid : intptr_t {
  kHashMapInit = 1,
  kHashMapPut,
  kListInit,
  kListAdd,
  kIntegerValueOf,
  kLongValueOf,
  kDoubleValueOf,
  kBooleanValueOf,
};

class FakeVm {
 public:
  FakeVm() {
    std::memset(&table_, 0, sizeof(table_));
    table_.FindClass = &FindClass;
    table_.NewGlobalRef = &NewGlobalRef;
    table_.DeleteGlobalRef = &DeleteGlobalRef;
    table_.GetMethodID = &GetMethodID;
    table_.GetStaticMethodID = &GetStaticMethodID;
    table_.NewObjectV = &NewObjectV;
    table_.CallStaticObjectMethodV = &CallStaticObjectMethodV;
    table_.CallBooleanMethodV = &CallBooleanMethodV;
    table_.CallObjectMethodV = &CallObjectMethodV;
    table_.NewString = &NewString;
    table_.DeleteLocalRef = &DeleteLocalRef;
    table_.ExceptionCheck = &ExceptionCheck;
    table_.ExceptionClear = &ExceptionClear;
    env_.functions = &table_;
    g_ = this;
  }
  ~FakeVm() {
    sherpaonnx::ReleaseSoValueJniCache(env());
    EXPECT_EQ(globals_, 0);
    g_ = nullptr;
  }

  JNIEnv* env() { return &env_; }

  /** Fails the n-th fallible call (1-based); 0 = never. */
  void FailAt(int n) { failAt_ = n; }
  int calls() const { return calls_; }
  int findClasses() const { return findClasses_; }
  int methodLookups() const { return methodLookups_; }
  bool pending() const { return pending_; }
  /** The snapshot of an object produced by the converter, in the shared format. */
  static std::string Snapshot(const Obj* o) {
    if (o == nullptr) return "null";
    switch (o->kind) {
      case K::Bool:
        return o->b ? "b:1" : "b:0";
      case K::Int:
      case K::Long:
        return "i:" + std::to_string(o->i);
      case K::Double:
        return "d:" + so_test::DoubleText(o->d);
      case K::String:
        return "s:" + so_test::EscapeUnits(o->s.data(), o->s.size());
      case K::List: {
        std::string out = "[";
        for (size_t n = 0; n < o->items.size(); ++n) {
          if (n) out += ",";
          out += Snapshot(o->items[n]);
        }
        return out + "]";
      }
      case K::Map: {
        std::vector<std::pair<std::string, std::string>> rows;
        for (const auto& e : o->entries) {
          rows.emplace_back(so_test::EscapeUnits(e.first->s.data(), e.first->s.size()),
                            Snapshot(e.second));
        }
        std::sort(rows.begin(), rows.end());
        std::string out = "{";
        for (size_t n = 0; n < rows.size(); ++n) {
          if (n) out += ",";
          out += rows[n].first + "=" + rows[n].second;
        }
        return out + "}";
      }
      case K::Class:
        return "class";
    }
    return "?";
  }

  /** True when the number kinds follow the contract: Integer inside the int range, else Long. */
  static void CollectNumberKinds(const Obj* o, std::vector<K>* out) {
    if (o == nullptr) return;
    if (o->kind == K::Int || o->kind == K::Long) out->push_back(o->kind);
    for (const Obj* c : o->items) CollectNumberKinds(c, out);
    for (const auto& e : o->entries) CollectNumberKinds(e.second, out);
  }

 private:
  Obj* New(K kind) {
    arena_.push_back(std::make_unique<Obj>());
    arena_.back()->kind = kind;
    return arena_.back().get();
  }

  // True when this call is the injected failure; it leaves an exception pending.
  bool Fail() {
    ++calls_;
    if (failAt_ != 0 && calls_ == failAt_) {
      pending_ = true;
      return true;
    }
    return false;
  }

  static jobject NewGlobalRef(JNIEnv*, jobject ref) {
    if (g_->Fail()) return nullptr;
    ++g_->globals_;
    return ref;
  }
  static void DeleteGlobalRef(JNIEnv*, jobject) { --g_->globals_; }
  static jclass FindClass(JNIEnv*, const char* name) {
    ++g_->findClasses_;
    if (g_->Fail()) return nullptr;
    Obj* c = g_->New(K::Class);
    c->className = name;
    return reinterpret_cast<jclass>(c);
  }
  static jmethodID Lookup(const char* name, bool isStatic, jclass cls) {
    ++g_->methodLookups_;
    if (g_->Fail()) return nullptr;
    const std::string n = name;
    const std::string c = reinterpret_cast<Obj*>(cls)->className;
    if (n == "<init>") return reinterpret_cast<jmethodID>(c == "java/util/HashMap" ? kHashMapInit : kListInit);
    if (n == "put") return reinterpret_cast<jmethodID>(kHashMapPut);
    if (n == "add") return reinterpret_cast<jmethodID>(kListAdd);
    if (isStatic && n == "valueOf") {
      if (c == "java/lang/Integer") return reinterpret_cast<jmethodID>(kIntegerValueOf);
      if (c == "java/lang/Long") return reinterpret_cast<jmethodID>(kLongValueOf);
      if (c == "java/lang/Double") return reinterpret_cast<jmethodID>(kDoubleValueOf);
      if (c == "java/lang/Boolean") return reinterpret_cast<jmethodID>(kBooleanValueOf);
    }
    return nullptr;
  }
  static jmethodID GetMethodID(JNIEnv*, jclass cls, const char* name, const char*) {
    return Lookup(name, false, cls);
  }
  static jmethodID GetStaticMethodID(JNIEnv*, jclass cls, const char* name, const char*) {
    return Lookup(name, true, cls);
  }
  static jobject NewObjectV(JNIEnv*, jclass cls, jmethodID mid, va_list) {
    if (g_->Fail()) return nullptr;
    Obj* o = g_->New(reinterpret_cast<intptr_t>(mid) == kHashMapInit ? K::Map : K::List);
    (void)cls;
    return reinterpret_cast<jobject>(o);
  }
  static jobject CallStaticObjectMethodV(JNIEnv*, jclass, jmethodID mid, va_list args) {
    if (g_->Fail()) return nullptr;
    Obj* o = nullptr;
    switch (reinterpret_cast<intptr_t>(mid)) {
      case kBooleanValueOf:
        o = g_->New(K::Bool);
        o->b = va_arg(args, int) != 0;
        break;
      case kIntegerValueOf:
        o = g_->New(K::Int);
        o->i = va_arg(args, int);
        break;
      case kLongValueOf:
        o = g_->New(K::Long);
        o->i = va_arg(args, long long);
        break;
      case kDoubleValueOf:
        o = g_->New(K::Double);
        o->d = va_arg(args, double);
        break;
      default:
        return nullptr;
    }
    return reinterpret_cast<jobject>(o);
  }
  static jboolean CallBooleanMethodV(JNIEnv*, jobject list, jmethodID, va_list args) {
    if (g_->Fail()) return JNI_FALSE;
    reinterpret_cast<Obj*>(list)->items.push_back(reinterpret_cast<Obj*>(va_arg(args, jobject)));
    return JNI_TRUE;
  }
  static jobject CallObjectMethodV(JNIEnv*, jobject map, jmethodID, va_list args) {
    if (g_->Fail()) return nullptr;
    Obj* key = reinterpret_cast<Obj*>(va_arg(args, jobject));
    Obj* value = reinterpret_cast<Obj*>(va_arg(args, jobject));
    reinterpret_cast<Obj*>(map)->entries.emplace_back(key, value);
    return nullptr;  // no previous mapping
  }
  static jstring NewString(JNIEnv*, const jchar* chars, jsize n) {
    if (g_->Fail()) return nullptr;
    Obj* o = g_->New(K::String);
    o->s.assign(reinterpret_cast<const char16_t*>(chars), static_cast<size_t>(n));
    return reinterpret_cast<jstring>(o);
  }
  static void DeleteLocalRef(JNIEnv*, jobject ref) {
    Obj* o = reinterpret_cast<Obj*>(ref);
    if (o == nullptr) return;
    EXPECT_TRUE(o->live) << "local ref deleted twice";
    o->live = false;
  }
  static jboolean ExceptionCheck(JNIEnv*) { return g_->pending_ ? JNI_TRUE : JNI_FALSE; }
  static void ExceptionClear(JNIEnv*) { g_->pending_ = false; }

  JNINativeInterface_ table_;
  JNIEnv env_;
  std::deque<std::unique_ptr<Obj>> arena_;
  int failAt_ = 0;
  int calls_ = 0;
  int globals_ = 0;
  int findClasses_ = 0;
  int methodLookups_ = 0;
  bool pending_ = false;
  static FakeVm* g_;

 public:
  /** Objects still held by a local reference: created by a JNI call and not deleted. */
  int HeldLocalRefs() const {
    int n = 0;
    for (const auto& o : arena_) {
      if (o->live) ++n;
    }
    return n;
  }
};
FakeVm* FakeVm::g_ = nullptr;

}  // namespace

TEST(JniSoValue, StructureEqualsTheSharedSnapshot) {
  for (const auto& sample : so_test::Samples()) {
    FakeVm vm;
    bool ok = false;
    jobject out = sherpaonnx::SoValueToJObject(vm.env(), sample.second, &ok);
    EXPECT_TRUE(ok) << sample.first;
    EXPECT_FALSE(vm.pending()) << sample.first;
    EXPECT_EQ(FakeVm::Snapshot(reinterpret_cast<Obj*>(out)),
              so_test::ExpectedSnapshot(sample.second))
        << sample.first;
    // Every local ref is released but the result's own: nothing leaks, nothing is deleted twice.
    EXPECT_EQ(vm.HeldLocalRefs(), out != nullptr ? 1 : 0) << sample.first;
  }
}

// The live event payloads (common/events) through the Android converter: the structure equals the
// frozen JS wire, the same lines the iOS converter and the builders are held to.
TEST(JniSoValue, LiveEventPayloadsEqualTheirFrozenWire) {
  const auto goldens = events_test::Goldens();
  ASSERT_FALSE(goldens.empty());
  for (const auto& sample : events_test::EventSamples()) {
    FakeVm vm;
    bool ok = false;
    jobject out = sherpaonnx::SoValueToJObject(vm.env(), sample.second, &ok);
    ASSERT_TRUE(ok) << sample.first;
    auto it = goldens.find(sample.first);
    ASSERT_NE(it, goldens.end()) << sample.first;
    EXPECT_EQ(FakeVm::Snapshot(reinterpret_cast<Obj*>(out)), it->second) << sample.first;
  }
}

TEST(JniSoValue, NullRootIsSuccessWithoutAnObject) {
  FakeVm vm;
  bool ok = false;
  EXPECT_EQ(sherpaonnx::SoValueToJObject(vm.env(), so::Value(), &ok), nullptr);
  EXPECT_TRUE(ok);
}

TEST(JniSoValue, IntegerInsideTheIntRangeLongBeyondIt) {
  so::Value map = so::Value::MakeMap();
  map.Set("small", so::Value::Int(5));
  map.Set("big", so::Value::Int(int64_t{1} << 40));
  FakeVm vm;
  jobject out = sherpaonnx::SoValueToJObject(vm.env(), map);
  std::vector<K> kinds;
  FakeVm::CollectNumberKinds(reinterpret_cast<Obj*>(out), &kinds);
  ASSERT_EQ(kinds.size(), 2u);
  EXPECT_EQ(kinds[0], K::Int);
  EXPECT_EQ(kinds[1], K::Long);
}

TEST(JniSoValue, ClassesAndMethodIdsAreResolvedOnceAcrossConversions) {
  int classes[2];
  int lookups[2];
  int calls[2];
  FakeVm vm;
  sherpaonnx::SoValueToJObject(vm.env(), so::Value());
  const int sizes[2] = {2, 60};
  for (int n = 0; n < 2; ++n) {
    const int before = vm.calls();
    sherpaonnx::SoValueToJObject(vm.env(), so_test::ListOfMaps(sizes[n]));
    classes[n] = vm.findClasses();
    lookups[n] = vm.methodLookups();
    calls[n] = vm.calls() - before;
  }
  EXPECT_EQ(classes[0], 6);
  EXPECT_EQ(lookups[0], 8);
  EXPECT_EQ(classes[1], classes[0]);   // not per node
  EXPECT_EQ(lookups[1], lookups[0]);
  // The JNI calls beyond the lookups grow only with the node count: per list element 1 map +
  // 3 values + 3 keys + 3 puts + 1 add.
  const int perElement = 1 + 3 + 3 + 3 + 1;
  EXPECT_EQ(calls[1] - calls[0], (sizes[1] - sizes[0]) * perElement);
}

TEST(JniSoValue, AFailingJniCallFailsTheWholeConversionAtEveryPosition) {
  std::vector<std::pair<std::string, so::Value>> inputs;
  inputs.emplace_back("map_nested", so::Value());
  for (auto& sample : so_test::Samples()) {
    if (sample.first == "map_nested" || sample.first == "array_with_null_element" ||
        sample.first == "string_invalid_utf8" || sample.first == "int_past_32_bit") {
      inputs.emplace_back(sample.first, std::move(sample.second));
    }
  }
  inputs.erase(inputs.begin());
  inputs.emplace_back("list_of_maps", so_test::ListOfMaps(3));
  for (const auto& input : inputs) {
    int total = 0;
    {
      FakeVm vm;
      sherpaonnx::SoValueToJObject(vm.env(), input.second);
      total = vm.calls();
    }
    ASSERT_GT(total, 0) << input.first;
    for (int failAt = 1; failAt <= total; ++failAt) {
      FakeVm vm;
      vm.FailAt(failAt);
      bool ok = true;
      jobject out = sherpaonnx::SoValueToJObject(vm.env(), input.second, &ok);
      EXPECT_FALSE(ok) << input.first << " failing call " << failAt;
      EXPECT_EQ(out, nullptr) << input.first << " failing call " << failAt;
      EXPECT_FALSE(vm.pending()) << input.first << " failing call " << failAt;
      EXPECT_EQ(vm.HeldLocalRefs(), 0) << input.first << " failing call " << failAt;
      sherpaonnx::SoValueToJObject(vm.env(), input.second, &ok);
      EXPECT_TRUE(ok) << "retry after failure at " << failAt;
    }
  }
}
