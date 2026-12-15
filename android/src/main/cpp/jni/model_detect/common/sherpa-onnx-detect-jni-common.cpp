#include "sherpa-onnx-detect-jni-common.h"
#include "jni/jni_result.h"
#include "sherpa-onnx-model-detect-helper.h"

namespace sherpaonnx {

jobject BuildCustomValidationResultMap(
    JNIEnv* env,
    const CustomModelValidationResult& result
) {
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!map) return nullptr;
  if (!PutBoolean(env, map, put, "ok", result.ok) ||
      (!result.error.empty() && !PutString(env, map, put, "error", result.error)) ||
      (!result.missingRequired.empty() && !PutStringList(env, map, put, "missingRequired", result.missingRequired))) {
    env->DeleteLocalRef(map);
    return nullptr;
  }
  return map;
}

jobject BuildCustomPathRequirementsMap(
    JNIEnv* env,
    const CustomModelPathRequirements& requirements
) {
  return JniResult(env, [&] {
    using so::Value;
    auto out = Value::MakeMap();
    if (requirements.fields.empty()) return out;
    auto fields = Value::MakeArray();
    fields.Reserve(requirements.fields.size());
    for (const auto& field : requirements.fields) {
      auto row = Value::MakeMap();
      row.Set("key", field.key.empty() ? Value::ExplicitNull() : Value::String(field.key));
      row.Set("required", Value::Bool(field.required));
      row.Set("kind", Value::String(field.isDirectory ? "dir" : "file"));
      fields.Push(std::move(row));
    }
    out.Set("fields", std::move(fields));
    return out;
  });
}

}  // namespace sherpaonnx
