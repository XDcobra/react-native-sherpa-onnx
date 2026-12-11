package com.sherpaonnx.audio

import com.facebook.react.bridge.ReadableArray

/**
 * Half-open frame span `[startFrame, endFrame)`.
 */
data class FrameSpan(val startFrame: Long, val endFrame: Long) {
  val length: Long get() = (endFrame - startFrame).coerceAtLeast(0L)
}

/**
 * Parse / normalize µs ranges `{fromUs, toUs}` for native multi-range audio save.
 */
object AudioSaveRanges {
  data class UsRange(val fromUs: Double, val toUs: Double)

  /**
   * Parse ReadableArray of `{fromUs,toUs}` maps.
   * Empty / null → empty list (caller treats as full input).
   * @throws NativeCodedException with code AUDIO_SAVE_INVALID_RANGE on bad bounds
   */
  fun parseUsRanges(ranges: ReadableArray?): List<UsRange> {
    if (ranges == null || ranges.size() == 0) return emptyList()
    val out = ArrayList<UsRange>(ranges.size())
    for (i in 0 until ranges.size()) {
      val map = ranges.getMap(i)
        ?: throw com.sherpaonnx.errors.NativeCodedException(
          "AUDIO_SAVE_INVALID_RANGE",
          "ranges[$i] must be an object with fromUs/toUs",
        )
      val fromUs = map.getDouble("fromUs")
      val toUs = map.getDouble("toUs")
      if (!fromUs.isFinite() || !toUs.isFinite() || toUs <= fromUs) {
        throw com.sherpaonnx.errors.NativeCodedException(
          "AUDIO_SAVE_INVALID_RANGE",
          "each range requires finite fromUs < toUs (exclusive end)",
        )
      }
      out.add(UsRange(fromUs, toUs))
    }
    return out
  }

  /** Sort + merge overlapping/touching µs ranges. */
  fun normalizeUs(ranges: List<UsRange>): List<UsRange> {
    if (ranges.isEmpty()) return emptyList()
    val sorted = ranges.sortedWith(compareBy({ it.fromUs }, { it.toUs }))
    val merged = ArrayList<UsRange>(sorted.size)
    for (r in sorted) {
      val last = merged.lastOrNull()
      if (last == null || r.fromUs > last.toUs) {
        merged.add(r)
      } else if (r.toUs > last.toUs) {
        merged[merged.lastIndex] = UsRange(last.fromUs, r.toUs)
      }
    }
    return merged
  }

  /**
   * Convert normalized µs ranges to clamped frame spans.
   * @param totalFrames media length in frames (mono PCM clock); used for clamp
   */
  fun toFrameSpans(
    rangesUs: List<UsRange>,
    sampleRate: Int,
    totalFrames: Long,
  ): List<FrameSpan> {
    if (rangesUs.isEmpty() || sampleRate <= 0 || totalFrames <= 0L) return emptyList()
    val spans = ArrayList<FrameSpan>(rangesUs.size)
    for (r in rangesUs) {
      val start = usToFrame(r.fromUs, sampleRate).coerceIn(0L, totalFrames)
      val end = usToFrame(r.toUs, sampleRate).coerceIn(0L, totalFrames)
      if (end > start) {
        spans.add(FrameSpan(start, end))
      }
    }
    return mergeFrameSpans(spans)
  }

  fun mergeFrameSpans(spans: List<FrameSpan>): List<FrameSpan> {
    if (spans.isEmpty()) return emptyList()
    val sorted = spans.sortedWith(compareBy({ it.startFrame }, { it.endFrame }))
    val merged = ArrayList<FrameSpan>(sorted.size)
    for (s in sorted) {
      val last = merged.lastOrNull()
      if (last == null || s.startFrame > last.endFrame) {
        merged.add(s)
      } else if (s.endFrame > last.endFrame) {
        merged[merged.lastIndex] = FrameSpan(last.startFrame, s.endFrame)
      }
    }
    return merged
  }

  fun totalFrames(spans: List<FrameSpan>): Long =
    spans.sumOf { it.length }

  fun usToFrame(us: Double, sampleRate: Int): Long {
    if (!us.isFinite() || sampleRate <= 0) return 0L
    return kotlin.math.floor(us * sampleRate / 1_000_000.0).toLong().coerceAtLeast(0L)
  }
}
