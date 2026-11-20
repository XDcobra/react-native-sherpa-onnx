package com.sherpaonnx.video

import com.facebook.react.bridge.ReadableArray

/**
 * exportVideo text tracks flattened for JNI: per-track arrays (codec, language,
 * title, default, cue count) and per-cue arrays over all tracks in order.
 */
class VideoExportTextTracks(
  val codecs: Array<String>,
  val languages: Array<String>,
  val titles: Array<String>,
  val defaults: BooleanArray,
  val cueCounts: IntArray,
  val cueTimes: LongArray,
  val cueTexts: Array<String>,
) {
  companion object {
    /** Reads `[{ codec, language, title, isDefault, times: [from, to, …], texts }]` (JS shape). */
    fun fromReadableArray(arr: ReadableArray): VideoExportTextTracks {
      val n = arr.size()
      val codecs = ArrayList<String>(n)
      val languages = ArrayList<String>(n)
      val titles = ArrayList<String>(n)
      val defaults = BooleanArray(n)
      val counts = IntArray(n)
      val times = ArrayList<Long>()
      val texts = ArrayList<String>()
      for (i in 0 until n) {
        val t = arr.getMap(i) ?: throw IllegalArgumentException("textTracks[$i] must be an object")
        fun str(key: String) = if (t.hasKey(key) && !t.isNull(key)) t.getString(key) ?: "" else ""
        codecs.add(str("codec"))
        languages.add(str("language"))
        titles.add(str("title"))
        defaults[i] = t.hasKey("isDefault") && !t.isNull("isDefault") && t.getBoolean("isDefault")
        val cueTimes = t.getArray("times")
        val cueTexts = t.getArray("texts")
        val cues = cueTexts?.size() ?: 0
        if (cueTimes == null || cueTimes.size() < cues * 2) {
          throw IllegalArgumentException("textTracks[$i] cue arrays")
        }
        counts[i] = cues
        for (k in 0 until cues) {
          times.add(cueTimes.getDouble(k * 2).toLong())
          times.add(cueTimes.getDouble(k * 2 + 1).toLong())
          texts.add(cueTexts!!.getString(k) ?: "")
        }
      }
      return VideoExportTextTracks(
        codecs.toTypedArray(),
        languages.toTypedArray(),
        titles.toTypedArray(),
        defaults,
        counts,
        times.toLongArray(),
        texts.toTypedArray(),
      )
    }
  }
}
