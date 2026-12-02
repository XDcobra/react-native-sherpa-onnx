#pragma once

#ifdef __ANDROID__

#include <media/NdkMediaCodec.h>

#include "decode/CodecCallbackQueue.h"

namespace sherpa_onnx {
namespace video {

/**
 * Puts `codec` into MediaCodec's asynchronous mode: its callbacks fill
 * `queue`, and the client takes input slots and output buffers from there
 * instead of polling the codec with `dequeueInputBuffer` /
 * `dequeueOutputBuffer` (each a round trip to the codec's thread).
 *
 * Call it before `AMediaCodec_configure`. False below API 28 or when the
 * codec refuses: the codec then stays synchronous. `queue` must outlive the
 * codec (`AMediaCodec_delete` ends the callbacks). In this mode a flush
 * needs `CodecCallbackQueue::Clear` and `AMediaCodec_start` after it.
 */
bool InstallCodecCallbacks(AMediaCodec* codec, CodecCallbackQueue* queue);

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
