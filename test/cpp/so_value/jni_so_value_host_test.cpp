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
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "SoValue.h"
#include "alignment/AlignmentJsValue.h"
#include "jni/jni_put.h"
#include "init/SoGuardedReinit.h"
#include "jni/jni_init_value.h"
#include "jni/jni_result.h"
#include "jni/jni_so_value.h"
#include "live_event_samples.h"
#include "so_value_snapshot.h"
#include "result_samples.h"

namespace {

enum class K { Class, Bool, Int, Long, Double, String, List, Map, Floats, Ints, Longs };

struct Obj {
  K kind = K::Class;
  std::string className;
  int64_t i = 0;
  double d = 0;
  bool b = false;
  std::u16string s;
  std::vector<jfloat> floats;
  std::vector<jint> ints;
  std::vector<jlong> longs;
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
    table_.NewFloatArray = &NewFloatArray;
    table_.NewIntArray = &NewIntArray;
    table_.NewLongArray = &NewLongArray;
    table_.SetLongArrayRegion = &SetLongArrayRegion;
    table_.SetFloatArrayRegion = &SetFloatArrayRegion;
    table_.SetIntArrayRegion = &SetIntArrayRegion;
    table_.NewString = &NewString;
    table_.NewStringUTF = [](JNIEnv* env, const char* ascii) {
      std::vector<jchar> chars(ascii, ascii + std::strlen(ascii));
      return NewString(env, chars.data(), static_cast<jsize>(chars.size()));
    };
    table_.DeleteLocalRef = &DeleteLocalRef;
    table_.ExceptionCheck = &ExceptionCheck;
    table_.ExceptionClear = &ExceptionClear;
    table_.ExceptionOccurred = [](JNIEnv*) -> jthrowable {
      if (!g_->pending_) return nullptr;
      Obj* error = g_->New(K::Class);
      error->className = g_->exceptionClass_;
      return reinterpret_cast<jthrowable>(error);
    };
    table_.IsInstanceOf = [](JNIEnv*, jobject object, jclass cls) -> jboolean {
      EXPECT_FALSE(g_->pending_);
      return reinterpret_cast<Obj*>(object)->className == reinterpret_cast<Obj*>(cls)->className;
    };
    table_.ThrowNew = [](JNIEnv*, jclass cls, const char* message) -> jint {
      EXPECT_FALSE(g_->pending_);
      g_->pending_ = true;
      g_->exceptionClass_ = reinterpret_cast<Obj*>(cls)->className;
      g_->message_ = message ? message : "";
      return JNI_OK;
    };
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
  void FailAt(int n, const char* exception = "java/lang/IllegalStateException") {
    failAt_ = n;
    exceptionClass_ = exception;
  }
  void FailFloatAllocation() { failFloatAllocation_ = true; }
  const std::string& message() const { return message_; }
  const std::string& exceptionClass() const { return exceptionClass_; }
  int calls() const { return calls_; }
  int findClasses() const { return findClasses_; }
  int methodLookups() const { return methodLookups_; }
  bool pending() const { return pending_; }
  /** The snapshot of an object produced by the converter, in the shared format. */
  static std::string Snapshot(const Obj* o, bool wire = false) {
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
      case K::Floats:
        return so_test::PackedSnapshot("f32", o->floats, wire);
      case K::Ints:
        return so_test::PackedSnapshot("i32", o->ints, wire);
      case K::Longs:
        return so_test::PackedSnapshot("i64", o->longs, wire);
      case K::List: {
        std::string out = "[";
        for (size_t n = 0; n < o->items.size(); ++n) {
          if (n) out += ",";
          out += Snapshot(o->items[n], wire);
        }
        return out + "]";
      }
      case K::Map: {
        std::vector<std::pair<std::string, std::string>> rows;
        for (const auto& e : o->entries) {
          rows.emplace_back(so_test::EscapeUnits(e.first->s.data(), e.first->s.size()),
                            Snapshot(e.second, wire));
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
    EXPECT_FALSE(pending_) << "JNI call with a pending exception";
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
  static jfloatArray NewFloatArray(JNIEnv*, jsize n) {
    if (g_->failFloatAllocation_) {
      g_->failFloatAllocation_ = false;
      g_->FailAt(g_->calls_ + 1, "java/lang/OutOfMemoryError");
    }
    if (g_->Fail()) return nullptr;
    auto* obj = g_->New(K::Floats);
    obj->floats.resize(n);
    return reinterpret_cast<jfloatArray>(obj);
  }
  static jlongArray NewLongArray(JNIEnv*, jsize n) {
    if (g_->Fail()) return nullptr;
    auto* obj = g_->New(K::Longs);
    obj->longs.resize(n);
    return reinterpret_cast<jlongArray>(obj);
  }
  static void SetLongArrayRegion(JNIEnv*, jlongArray a, jsize start, jsize n, const jlong* data) {
    if (g_->Fail()) return;
    auto& items = reinterpret_cast<Obj*>(a)->longs;
    ASSERT_EQ(start, 0);
    ASSERT_EQ(n, items.size());
    ASSERT_GT(n, 0);
    std::copy_n(data, n, items.begin());
  }
  static jintArray NewIntArray(JNIEnv*, jsize n) {
    if (g_->Fail()) return nullptr;
    auto* obj = g_->New(K::Ints);
    obj->ints.resize(n);
    return reinterpret_cast<jintArray>(obj);
  }
  static void SetFloatArrayRegion(JNIEnv*, jfloatArray a, jsize start, jsize n, const jfloat* data) {
    if (g_->Fail()) return;
    auto& items = reinterpret_cast<Obj*>(a)->floats;
    ASSERT_EQ(start, 0);
    ASSERT_EQ(n, items.size());
    ASSERT_GT(n, 0);
    std::copy_n(data, n, items.begin());
  }
  static void SetIntArrayRegion(JNIEnv*, jintArray a, jsize start, jsize n, const jint* data) {
    if (g_->Fail()) return;
    auto& items = reinterpret_cast<Obj*>(a)->ints;
    ASSERT_EQ(start, 0);
    ASSERT_EQ(n, items.size());
    ASSERT_GT(n, 0);
    std::copy_n(data, n, items.begin());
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
  bool failFloatAllocation_ = false;
  std::string exceptionClass_;
  std::string message_;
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
  EXPECT_EQ(classes[0], 7);
  EXPECT_EQ(lookups[0], 8);
  EXPECT_EQ(classes[1], classes[0]);   // not per node
  EXPECT_EQ(lookups[1], lookups[0]);
  // The JNI calls beyond the lookups grow only with the node count: per list element 1 map +
  // 3 values + 3 keys + 3 puts + 1 add.
  const int perElement = 1 + 3 + 3 + 3 + 1;
  EXPECT_EQ(calls[1] - calls[0], (sizes[1] - sizes[0]) * perElement);
}

static so::Value PackedRows() {
  auto rows = so::Value::MakeArray();
  rows.Push(so::Value::Float32Array({0.125f, -0.1f, 2.f}));
  rows.Push(so::Value::Int32Array({INT32_MIN, -1, INT32_MAX}));
  rows.Push(so::Value::Float32Array({}));
  rows.Push(so::Value::Int32Array({}));
  rows.Push(so::Value::Int64Array({INT64_MIN, 16777217, INT64_MAX}));
  rows.Push(so::Value::Int64Array({}));
  return rows;
}

TEST(JniSoValue, PackedRowsArePrimitiveArrays) {
  FakeVm vm;
  const auto rows = PackedRows();
  EXPECT_EQ(rows.CountNodes(), 7u);
  auto* result = reinterpret_cast<Obj*>(sherpaonnx::SoValueToJObject(vm.env(), rows));
  ASSERT_NE(result, nullptr);
  EXPECT_EQ(FakeVm::Snapshot(result), so_test::ExpectedSnapshot(rows));
  ASSERT_EQ(result->items.size(), 6u);
  EXPECT_EQ(result->items[4]->longs, (std::vector<jlong>{INT64_MIN, 16777217, INT64_MAX}));
  EXPECT_EQ(result->items[5]->kind, K::Longs);
  EXPECT_EQ(result->items[0]->floats, (std::vector<float>{0.125f, -0.1f, 2.f}));
  EXPECT_EQ(result->items[1]->ints, (std::vector<jint>{INT32_MIN, -1, INT32_MAX}));
  EXPECT_EQ(vm.HeldLocalRefs(), 1);
}

TEST(JniSoValue, EmbeddingsAndFrameCountsUsePrimitiveArrayFields) {
  FakeVm vm;
  const auto convert = [&](const so::Value& value) {
    return reinterpret_cast<Obj*>(sherpaonnx::SoValueToJObject(vm.env(), value));
  };
  const auto field = [](const Obj* row, const char16_t* name) -> const Obj* {
    for (const auto& [key, value] : row->entries) {
      if (key->s == name) return value;
    }
    return nullptr;
  };
  const std::vector<float> values = {-0.1f, 0.25f, 1.f};
  auto* speaker = convert(sherpaonnx::BuildSpeakerEmbeddingJsValue(values));
  auto* enrolled = convert(sherpaonnx::BuildSpeakerManagerAddJsValue(false, values));
  ASSERT_NE(enrolled, nullptr);
  const auto* flat = field(enrolled, u"embeddings");
  ASSERT_NE(flat, nullptr);
  EXPECT_EQ(flat->kind, K::Floats);
  EXPECT_EQ(flat->floats, values);
  auto* clusters = convert(sherpaonnx::BuildDiarizationClusterEmbeddingsJsValue({{2, values}}));
  ASSERT_NE(speaker, nullptr);
  ASSERT_NE(clusters, nullptr);
  ASSERT_EQ(clusters->items.size(), 1u);
  for (auto* row : {speaker, clusters->items.front()}) {
    const auto* embedding = field(row, u"embedding");
    ASSERT_NE(embedding, nullptr);
    EXPECT_EQ(embedding->kind, K::Floats);
    EXPECT_EQ(embedding->floats, values);
  }
  sherpaonnx::DiarizationProcessResult result;
  result.speakersPerFrame = {0, 2, 1};
  auto* written = convert(sherpaonnx::BuildDiarizationProcessJsValue(result, 16000));
  ASSERT_NE(written, nullptr);
  const auto* frames = field(written, u"speakersPerFrame");
  ASSERT_NE(frames, nullptr);
  EXPECT_EQ(frames->kind, K::Ints);
  EXPECT_EQ(frames->ints, result.speakersPerFrame);
  for (auto* root : {speaker, enrolled, clusters, written}) {
    vm.env()->DeleteLocalRef(reinterpret_cast<jobject>(root));
  }
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
}

TEST(JniSoValue, PackedSpeechFieldsKeepTheirPrimitiveTypes) {
  using namespace sherpaonnx;
  FakeVm vm;
  auto value = so::Value::MakeArray();
  value.Push(BuildSttRecognitionJsValue({"hi", {"hi"}, {4294967297LL}, {}, {}, {}, {16777217}}));
  value.Push(BuildTtsGeneratedJsValue({{0.25f}, 22050, {}, {}}));
  value.Push(so::Value::Int32Array({INT32_MIN, 0, INT32_MAX}));
  auto root = SoValueToJObject(vm.env(), value);
  ASSERT_NE(root, nullptr);
  auto* list = reinterpret_cast<Obj*>(root);
  ASSERT_EQ(list->items.size(), 3u);
  for (const auto& [key, field] : list->items[0]->entries) {
    if (key->s == u"timestampsUs" || key->s == u"durationsUs") EXPECT_EQ(field->kind, K::Longs);
  }
  ASSERT_EQ(list->items[1]->entries.front().second->kind, K::Floats);
  EXPECT_EQ(list->items[2]->kind, K::Ints);
  EXPECT_EQ(FakeVm::Snapshot(list), so_test::ExpectedSnapshot(value));
  vm.env()->DeleteLocalRef(root);
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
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
  auto packed = so::Value::MakeMap();
  packed.Set("rows", PackedRows());
  inputs.emplace_back("packed", std::move(packed));
  for (auto& sample : result_test::Diarization()) inputs.push_back(std::move(sample));
  for (auto& sample : result_test::SpeakerEmbedding()) inputs.push_back(std::move(sample));
  for (auto& sample : result_test::Detect()) inputs.push_back(std::move(sample));
  for (auto& sample : result_test::Init()) inputs.push_back(std::move(sample));
  for (auto make : {result_test::Stt, result_test::Tts, result_test::Alignment}) {
    for (auto& sample : make()) inputs.push_back(std::move(sample));
  }
  inputs.emplace_back("written", sherpaonnx::BuildAlignmentResultValue(
      {{{"word", 0, 1}}, "aligned"}, "seg_off_1", "word"));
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

TEST(JniSoValue, AlignmentListsFailAsAWholeAtEveryJniCall) {
  using namespace sherpaonnx;
  const auto check = [](const so::Value& value, const char* expected) {
    int total = 0;
    for (int failure = 0; failure <= total; ++failure) {
      SCOPED_TRACE(failure);
      FakeVm vm;
      vm.FailAt(failure);
      bool ok = false;
      jobject map = SoValueToJObject(vm.env(), value, &ok);
      if (!failure) {
        ASSERT_TRUE(ok);
        ASSERT_NE(map, nullptr);
        EXPECT_EQ(FakeVm::Snapshot(reinterpret_cast<Obj*>(map)), expected);
        vm.env()->DeleteLocalRef(map);
        total = vm.calls();
        ASSERT_GT(total, 0);
      } else {
        EXPECT_FALSE(ok);
        EXPECT_EQ(map, nullptr);
        EXPECT_EQ(vm.calls(), failure);
      }
      EXPECT_FALSE(vm.pending());
      EXPECT_EQ(vm.HeldLocalRefs(), 0);
    }
  };
  check(BuildAlignmentResultValue({{{"one", 0, 0.5}, {"", 0.5, 1}}, "estimated"}),
        R"({"subtitles"=[{"end"=d:0.5,"start"=d:0,"text"=s:"one"}],)"
        R"("timingMode"=s:"estimated"})");
  check(BuildAlignmentResultValue({}), R"({"subtitles"=[],"timingMode"=s:"accurate"})");
  check(BuildForcedCtcResultValue({{{"word", 1, 3}}, 1, {0.25, 2}}),
        R"({"consumedTokenCount"=i:1,"diagnostics"={"ctcBlankRatio"=d:0.25,"framesProcessed"=d:2},)"
        R"("tokens"=[{"endMs"=d:3,"startMs"=d:1,"text"=s:"word"}]})");
}

TEST(JniSoValue, SharedScalarWritersKeepBoxTypesAndReleaseLocalReferences) {
  using namespace sherpaonnx;
  int total = 0;
  for (int failure = 0; failure <= total; ++failure) {
    FakeVm vm;
    auto env = vm.env();
    auto map = SoValueToJObject(env, so::Value::MakeMap());
    auto put = reinterpret_cast<jmethodID>(kHashMapPut);
    const int start = vm.calls();
    if (failure) vm.FailAt(start + failure);
    const bool ok = PutBoolean(env, map, put, "b", true) && PutLong(env, map, put, "l", 1) &&
                    PutDouble(env, map, put, "d", 0.25) && PutInt(env, map, put, "i", 2) &&
                    PutString(env, map, put, "s", "", true) && PutString(env, map, put, "absent", "");
    ASSERT_EQ(ok, !failure);
    if (!failure) {
      total = vm.calls() - start;
      auto obj = reinterpret_cast<Obj*>(map);
      ASSERT_EQ(obj->entries.size(), 6u);
      EXPECT_EQ(obj->entries[1].second->kind, K::Long);
      EXPECT_EQ(obj->entries[3].second->kind, K::Int);
      EXPECT_EQ(FakeVm::Snapshot(obj), R"({"absent"=null,"b"=b:1,"d"=d:0.25,"i"=i:2,"l"=i:1,"s"=s:""})");
    } else {
      EXPECT_TRUE(vm.pending());
      EXPECT_FALSE(PutInt(env, map, put, "ignored", 0));
      env->ExceptionClear();
    }
    env->DeleteLocalRef(map);
    EXPECT_EQ(vm.HeldLocalRefs(), 0);
  }
}

TEST(JniSoValue, FailedListOrArrayWriteDiscardsPartialMapAndStopsImmediately) {
  using namespace sherpaonnx;
  int total = 0;
  for (int failure = 0; failure <= total; ++failure) {
    SCOPED_TRACE(failure);
    FakeVm vm;
    auto env = vm.env();
    auto map = SoValueToJObject(env, so::Value::MakeMap());
    auto put = reinterpret_cast<jmethodID>(kHashMapPut);
    const int start = vm.calls();
    if (failure) vm.FailAt(start + failure);
    auto result = FinishMap(env, map,
        PutStringList(env, map, put, "tokens", {"abc", ""}) &&
        PutLongArray(env, map, put, "times", {1, 4294967296LL}) &&
        PutFloatArray(env, map, put, "samples", {0.5f}) &&
        PutFloatArray(env, map, put, "empty", {}) &&
        PutBoolean(env, map, put, "success", true));
    if (!failure) {
      total = vm.calls() - start;
      ASSERT_GT(total, 0);
      ASSERT_NE(result, nullptr);
      const auto& entries = reinterpret_cast<Obj*>(result)->entries;
      ASSERT_EQ(entries.size(), 5u);
      EXPECT_EQ(entries[0].second->items.size(), 2u);
      EXPECT_EQ(entries[1].second->longs, (std::vector<jlong>{1, 4294967296LL}));
      EXPECT_EQ(entries[2].second->floats, (std::vector<jfloat>{0.5f}));
      EXPECT_TRUE(entries[3].second->floats.empty());
      env->DeleteLocalRef(result);
    } else {
      EXPECT_EQ(result, nullptr);
      EXPECT_TRUE(vm.pending());
      EXPECT_EQ(vm.calls(), start + failure);
      env->ExceptionClear();
    }
    EXPECT_EQ(vm.HeldLocalRefs(), 0);
  }
}

TEST(JniSoValue, ResultsMatchFrozenWire) {
  const auto goldens = result_test::Goldens();
  const auto samples = result_test::All();
  ASSERT_EQ(goldens.size(), samples.size());
  for (const auto& [name, value] : samples) {
    FakeVm vm;
    auto out = sherpaonnx::SoValueToJObject(vm.env(), value);
    ASSERT_NE(out, nullptr) << name;
    EXPECT_EQ(FakeVm::Snapshot(reinterpret_cast<Obj*>(out), true), goldens.at(name)) << name;
    EXPECT_EQ(vm.HeldLocalRefs(), 1) << name;
  }
}

TEST(JniSoValue, RunFailureNamesTheOperationAndPreservesTheCause) {
  FakeVm vm;
  auto result = sherpaonnx::JniResult(vm.env(), "STT recognition", []() -> so::Value {
    throw std::runtime_error("Decode failed");
  });
  EXPECT_EQ(result, nullptr);
  ASSERT_TRUE(vm.pending());
  EXPECT_EQ(vm.exceptionClass(), "java/lang/RuntimeException");
  EXPECT_EQ(vm.message(), "STT recognition failed: Decode failed");
  vm.env()->ExceptionClear();
}

TEST(JniSoValue, PendingFloatArrayOomIsNotReplacedByTheNativeThrowHelper) {
  FakeVm vm;
  vm.FailFloatAllocation();
  ASSERT_EQ(vm.env()->NewFloatArray(1), nullptr);
  ASSERT_TRUE(vm.pending());
  const int calls = vm.calls();
  sherpaonnx::JniThrowOutOfMemory(vm.env(), "stem allocation failed");
  EXPECT_TRUE(vm.pending());
  EXPECT_EQ(vm.exceptionClass(), "java/lang/OutOfMemoryError");
  EXPECT_EQ(vm.calls(), calls);
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
  vm.env()->ExceptionClear();
}

TEST(JniSoValue, ResultTranslatesOnlyJavaOutOfMemoryToNativeOutOfMemory) {
  using namespace sherpaonnx;
  FakeVm vm;
  const auto generate = [&] {
    return JniResult(vm.env(), [] {
      return BuildTtsGeneratedJsValue({{0.25f}, 22050, {}, {}});
    });
  };
  vm.FailFloatAllocation();
  EXPECT_EQ(generate(), nullptr);
  ASSERT_TRUE(vm.pending());
  EXPECT_EQ(vm.exceptionClass(), "com/sherpaonnx/errors/NativeOutOfMemoryException");
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
  vm.env()->ExceptionClear();

  vm.FailAt(vm.calls() + 1);  // Cached classes, so the next call allocates the result map.
  EXPECT_EQ(generate(), nullptr);
  ASSERT_TRUE(vm.pending());
  EXPECT_EQ(vm.exceptionClass(), "java/lang/RuntimeException");
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
  vm.env()->ExceptionClear();
  auto retry = generate();
  ASSERT_NE(retry, nullptr);
  vm.env()->DeleteLocalRef(retry);
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
}

TEST(JniSoValue, OutOfMemoryDuringCacheSetupCanBeReportedAndRetried) {
  FakeVm vm;
  vm.FailAt(2, "java/lang/OutOfMemoryError");  // First global ref.
  bool oom = false;
  bool ok = true;
  const auto value = so::Value::MakeMap();
  EXPECT_EQ(sherpaonnx::SoValueToJObject(vm.env(), value, &ok, &oom), nullptr);
  EXPECT_FALSE(ok);
  EXPECT_TRUE(oom);
  EXPECT_FALSE(vm.pending());
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
  auto retry = sherpaonnx::SoValueToJObject(vm.env(), value, &ok, &oom);
  ASSERT_NE(retry, nullptr);
  EXPECT_TRUE(ok);
  EXPECT_FALSE(oom);
  vm.env()->DeleteLocalRef(retry);
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
}

TEST(JniSoValue, ComputeFailuresKeepProviderOomAndFallbackCodes) {
  sherpaonnx::SlidComputeResult failed;
  failed.error = "compute failed";
  auto convert = [&] {
    return sherpaonnx::JniComputeFailure(failed, "LANGUAGE_ID_OUT_OF_MEMORY", "LANGUAGE_ID_IDENTIFY_FAILED");
  };
  EXPECT_EQ(convert().Find("errorCode")->AsString(), "LANGUAGE_ID_IDENTIFY_FAILED");
  failed.errorCode = "LANGUAGE_ID_PROVIDER_FAILED";
  EXPECT_EQ(convert().Find("errorCode")->AsString(), failed.errorCode);
  failed.outOfMemory = true;
  const auto oom = convert();
  EXPECT_FALSE(oom.Find("success")->AsBool());
  EXPECT_TRUE(oom.Find("outOfMemory")->AsBool());
  EXPECT_EQ(oom.Find("errorCode")->AsString(), "LANGUAGE_ID_OUT_OF_MEMORY");
  EXPECT_EQ(oom.Find("error")->AsString(), failed.error);
}

TEST(JniSoValue, InitSuccessAddsOrValidatesOneControlFlag) {
  FakeVm vm;
  for (bool supplied : {false, true}) {
    auto value = so::Value::MakeMap();
    if (supplied) value.Set("success", so::Value::Bool(true));
    auto out = sherpaonnx::JniInitSuccess(vm.env(), std::move(value));
    EXPECT_EQ(FakeVm::Snapshot(reinterpret_cast<Obj*>(out)), R"({"success"=b:1})");
    vm.env()->DeleteLocalRef(out);
  }
  auto invalid = so::Value::MakeMap();
  invalid.Set("success", so::Value::Bool(false));
  EXPECT_THROW(sherpaonnx::JniInitSuccess(vm.env(), invalid), std::logic_error);
  auto duplicate = so::Value::MakeMap();
  duplicate.Set("success", so::Value::Bool(true));
  duplicate.Set("success", so::Value::Bool(false));
  EXPECT_THROW(sherpaonnx::JniInitSuccess(vm.env(), duplicate), std::logic_error);
  EXPECT_THROW(sherpaonnx::JniInitSuccess(vm.env(), so::Value::MakeArray()), std::logic_error);
}

TEST(JniSoValue, FailedInitConversionReleasesCandidateBeforePublication) {
  struct Engine {
    int* releases = nullptr;
    void release() { ++*releases; }
  };
  FakeVm vm;
  int releases = 0;
  sherpaonnx::SoEngineRegistry<Engine> registry;
  auto init = [&] {
    return sherpaonnx::SoReinitGuarded(
        registry, "test", "id", [&](Engine& engine) {
          engine.releases = &releases;
          auto out = sherpaonnx::JniInitSuccess(vm.env(), so::Value::MakeMap());
          vm.env()->DeleteLocalRef(out);
          return true;
        }, [] {}, [] { return sherpaonnx::SoInitError{}; });
  };
  ASSERT_FALSE(init().failed());
  vm.FailAt(vm.calls() + 1);
  EXPECT_EQ(init().kind, sherpaonnx::SoInitErrorKind::kLoad);
  EXPECT_EQ(releases, 2);  // Both the old engine and the unpublished candidate.
  EXPECT_FALSE(registry.acquire("id"));
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
  EXPECT_FALSE(vm.pending());
  ASSERT_FALSE(init().failed());
  EXPECT_TRUE(registry.acquire("id"));
  vm.FailAt(vm.calls() + 1, "java/lang/OutOfMemoryError");
  EXPECT_EQ(init().kind, sherpaonnx::SoInitErrorKind::kOutOfMemory);
  EXPECT_EQ(releases, 4);
  EXPECT_FALSE(registry.acquire("id"));
  EXPECT_EQ(vm.HeldLocalRefs(), 0);
  ASSERT_TRUE(vm.pending());
  EXPECT_EQ(vm.exceptionClass(), "com/sherpaonnx/errors/NativeOutOfMemoryException");
  vm.env()->ExceptionClear();
  ASSERT_FALSE(init().failed());
  registry.remove("id");
  EXPECT_EQ(releases, 5);
}
