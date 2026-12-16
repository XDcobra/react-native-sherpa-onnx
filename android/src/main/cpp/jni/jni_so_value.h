#pragma once

/**
 * so::Value -> Java object, the one generic converter of the JNI bridges (common/SoValue.h).
 *
 * Map -> java.util.HashMap, Array -> java.util.ArrayList, String -> java.lang.String (lenient
 * UTF-8, never trips CheckJNI), Int -> java.lang.Integer (java.lang.Long past the int range),
 * Double -> java.lang.Double, Bool -> java.lang.Boolean. A Null map entry is not put; a Null
 * array element and a Null root give null. Kotlin reads the result with JniWritables
 * (bridge/JniWritables.kt): Integer -> putInt, Long / Double -> putDouble, null array element ->
 * pushNull. An ExplicitNull map entry is present with a null value (JniWritables.soValueMap in Kotlin).
 * Float32Array, Int32Array and Int64Array become primitive float[], int[] and long[].
 *
 * Every JNI call is checked (ExceptionCheck / null result). A node that cannot be built fails
 * the whole conversion: nothing is dropped silently, the partial result is released and `*ok`
 * is false. The pending exception is cleared, so the caller can report one coded error.
 *
 * The classes and method ids are cached once per VM.
 */

#include <jni.h>

#include "SoValue.h"

namespace sherpaonnx {

/**
 * A new local reference (null for a Null value or when the VM could not build the object). `ok`
 * (optional) tells the two apart: false when the conversion failed. Callers translating failures
 * can request outOfMemory to distinguish a Java OutOfMemoryError from other conversion errors.
 */
jobject SoValueToJObject(JNIEnv* env, const so::Value& value, bool* ok = nullptr,
                         bool* outOfMemory = nullptr);

/** VM teardown only, after all conversions have stopped (also used by the host fake VM). */
void ReleaseSoValueJniCache(JNIEnv* env);

}  // namespace sherpaonnx
