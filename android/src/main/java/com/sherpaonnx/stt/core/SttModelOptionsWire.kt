package com.sherpaonnx.stt.core

import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.bridge.typedOptionMap

/**
 * One `modelOptions.<block>` as the typed map the native parse reads (see typedOptionMap): numbers
 * stay Doubles, an array or map value is forwarded as an unsupported entry that the shared C++
 * (`ParseSttModelOptions`) rejects like iOS does. An empty block is null, the same as an absent
 * one. The shared C++ owns the keys, types and ranges.
 */
internal fun typedModelOptionsBlock(map: ReadableMap?): HashMap<String, Any>? =
  typedOptionMap(map).takeIf { it.isNotEmpty() }
