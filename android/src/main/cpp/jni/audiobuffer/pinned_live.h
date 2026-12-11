#pragma once

/**
 * The pin handle of a live audio entry the Android bridge hands to Kotlin (AudioBufferNative
 * nativePinLive, nativePinnedDrainCursorInto, nativeUnpinLive; LiveStartNative for a pinned
 * start slot). One type for every JNI file that makes or reads a pin.
 */
#include "PaLiveEntry.h"

#include <cstdint>
#include <memory>
#include <new>

/** A pinned live entry: the entry outlives its id until it is unpinned. */
using PinnedLive = std::shared_ptr<PaLiveEntry>;

/** A new pin of `entry`, or 0 when out of memory. Every non-zero handle needs one so_unpin_live. */
inline int64_t so_pin_live(const std::shared_ptr<PaLiveEntry> &entry) {
  return reinterpret_cast<int64_t>(new (std::nothrow) PinnedLive(entry));
}

inline void so_unpin_live(int64_t handle) { delete reinterpret_cast<PinnedLive *>(handle); }
