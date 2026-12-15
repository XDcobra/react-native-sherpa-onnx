#pragma once

/**
 * so::Value -> Java object, the one generic converter of the JNI bridges (common/SoValue.h).
 *
 * Map -> java.util.HashMap, Array -> java.util.ArrayList, String -> java.lang.String (lenient
 * UTF-8, never trips CheckJNI), Int -> java.lang.Integer (java.lang.Long past the int range),
 * Double -> java.lang.Double, Bool -> java.lang.Boolean. A Null map entry is not put; a Null
 * array element and a Null root give null. Kotlin reads the result with JniWritables
 * (bridge/JniWritables.kt): Integer -> putInt, Long / Double -> putDouble.
 *
 * The classes and method ids are resolved once per call, not once per node.
 */

#include <jni.h>

#include "SoValue.h"

namespace sherpaonnx {

/** A new local reference (null for a Null value or when the VM could not build the object). */
jobject SoValueToJObject(JNIEnv* env, const so::Value& value);

}  // namespace sherpaonnx
