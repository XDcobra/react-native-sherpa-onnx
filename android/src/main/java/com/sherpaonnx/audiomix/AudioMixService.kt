package com.sherpaonnx.audiomix

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableArray
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.video.preview.VideoPreviewAudioTrack
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.Executors

/**
 * Bridge side of the native audio mixer: plans arrive in the flat wire form
 * (numbers + strings), file sources are resolved to paths here, and the
 * shared C++ mixer does the rest. Plan work runs on one background thread.
 */
internal object AudioMixService {
  /** A file source resolved to a path FFmpeg can open, and how to clean up after. */
  class ResolvedFile(val path: String, val cleanup: () -> Unit)

  private val executor = Executors.newSingleThreadExecutor { r ->
    Thread(r, "sherpa-audio-mix").apply { isDaemon = true }
  }

  private class Wire(val numbers: DoubleArray, val strings: Array<String>, val cleanups: List<() -> Unit>)

  private fun readPlan(plan: ReadableMap, resolveFile: (ReadableMap) -> ResolvedFile): Wire {
    val nums = plan.getArray("numbers") ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_MIX_INVALID_PLAN", "numbers")
    val strs = plan.getArray("strings") ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_MIX_INVALID_PLAN", "strings")
    val numbers = DoubleArray(nums.size()) { nums.getDouble(it) }
    val strings = Array(strs.size()) { strs.getString(it) ?: "" }
    val cleanups = ArrayList<() -> Unit>()
    val files = if (plan.hasKey("files")) plan.getArray("files") else null
    val at = if (plan.hasKey("fileStringIndices")) plan.getArray("fileStringIndices") else null
    if (files != null && at != null) {
      try {
        for (k in 0 until minOf(files.size(), at.size())) {
          val idx = at.getInt(k)
          if (idx < 0 || idx >= strings.size) continue
          val src = files.getMap(k) ?: continue
          val resolved = resolveFile(src)
          cleanups.add(resolved.cleanup)
          // "<identity>\n<path>": the mixer caches on the identity, opens the path.
          strings[idx] = strings[idx] + "\n" + resolved.path
        }
      } catch (e: Exception) {
        cleanups.forEach { runCatching { it() } }
        throw e
      }
    }
    return Wire(numbers, strings, cleanups)
  }

  private fun settle(json: String, promise: Promise) {
    val obj = try {
      JSONObject(json)
    } catch (e: Exception) {
      promise.reject("AUDIO_MIX_OUTPUT_FAILED", "bad native reply: $json")
      return
    }
    val code = obj.optString("errorCode", "")
    if (code.isNotEmpty()) {
      promise.reject(code, obj.optString("message", code))
    } else {
      promise.resolve(toMap(obj))
    }
  }

  private fun fail(promise: Promise, e: Throwable) {
    val msg = e.message ?: e.toString()
    val code = when (e) {
      is com.sherpaonnx.errors.NativeCodedException -> e.code
      is com.sherpaonnx.fileio.FileIOException ->
        if (e.code == com.sherpaonnx.fileio.FileIOErrorCodes.WRITE_FAILED && e.refusedByAudioBuffer) {
          "AUDIO_FILE_WRITE_FAILED"
        } else {
          "AUDIO_MIX_SOURCE_FAILED"
        }
      else -> "AUDIO_MIX_SOURCE_FAILED"
    }
    promise.reject(code, msg, e)
  }

  fun create(plan: ReadableMap, spoolDir: String, resolveFile: (ReadableMap) -> ResolvedFile, promise: Promise) {
    executor.execute {
      try {
        val w = readPlan(plan, resolveFile)
        try {
          settle(AudioMixNative.nativeCreate(w.numbers, w.strings, spoolDir), promise)
        } finally {
          w.cleanups.forEach { runCatching { it() } }
        }
      } catch (e: Throwable) {
        fail(promise, e)
      }
    }
  }

  fun update(mixerId: String, plan: ReadableMap, resolveFile: (ReadableMap) -> ResolvedFile, promise: Promise) {
    executor.execute {
      try {
        val w = readPlan(plan, resolveFile)
        try {
          settle(AudioMixNative.nativeUpdate(mixerId, w.numbers, w.strings), promise)
        } finally {
          w.cleanups.forEach { runCatching { it() } }
        }
      } catch (e: Throwable) {
        fail(promise, e)
      }
    }
  }

  fun renderToBuffer(mixerId: String, fromUs: Double, toUs: Double, spoolDir: String, promise: Promise) {
    executor.execute {
      try {
        settle(AudioMixNative.nativeRenderToBuffer(mixerId, fromUs.toLong(), toUs.toLong(), spoolDir), promise)
      } catch (e: Throwable) {
        fail(promise, e)
      }
    }
  }

  fun measure(mixerId: String, ranges: ReadableArray, promise: Promise) {
    val r = LongArray(ranges.size()) { ranges.getDouble(it).toLong() }
    executor.execute {
      try {
        settle(AudioMixNative.nativeMeasure(mixerId, r), promise)
      } catch (e: Throwable) {
        fail(promise, e)
      }
    }
  }

  fun command(mixerId: String, command: String, arg: Double, promise: Promise) {
    try {
      if (command == "play" && !AudioMixNative.nativeHasPlayer(mixerId)) {
        val st = JSONObject(AudioMixNative.nativeStatus(mixerId))
        if (st.optString("errorCode", "").isNotEmpty()) {
          promise.reject(st.getString("errorCode"), st.optString("message"))
          return
        }
        val track = VideoPreviewAudioTrack(
          "mix:$mixerId", st.getInt("sampleRate"), st.getInt("channels")
        )
        val opened = JSONObject(AudioMixNative.nativeOpenPlayer(mixerId, track))
        if (opened.optString("errorCode", "").isNotEmpty()) {
          track.release()
          promise.reject(opened.getString("errorCode"), opened.optString("message"))
          return
        }
      }
      settle(AudioMixNative.nativeCommand(mixerId, command, arg), promise)
    } catch (e: Throwable) {
      fail(promise, e)
    }
  }

  fun status(mixerId: String, promise: Promise) {
    try {
      settle(AudioMixNative.nativeStatus(mixerId), promise)
    } catch (e: Throwable) {
      fail(promise, e)
    }
  }

  fun attachPreview(mixerId: String, playerId: String, promise: Promise) {
    try {
      settle(AudioMixNative.nativeAttachPreview(mixerId, playerId), promise)
    } catch (e: Throwable) {
      fail(promise, e)
    }
  }

  fun release(mixerId: String, promise: Promise) {
    executor.execute {
      try {
        AudioMixNative.nativeRelease(mixerId)
        promise.resolve(null)
      } catch (e: Throwable) {
        fail(promise, e)
      }
    }
  }

  private fun toMap(obj: JSONObject): WritableMap {
    val map = Arguments.createMap()
    val keys = obj.keys()
    while (keys.hasNext()) {
      val k = keys.next()
      when (val v = obj.get(k)) {
        JSONObject.NULL -> map.putNull(k)
        is Boolean -> map.putBoolean(k, v)
        is Number -> map.putDouble(k, v.toDouble())
        is JSONObject -> map.putMap(k, toMap(v))
        is JSONArray -> map.putArray(k, toArray(v))
        else -> map.putString(k, v.toString())
      }
    }
    return map
  }

  private fun toArray(arr: JSONArray): WritableArray {
    val out = Arguments.createArray()
    for (i in 0 until arr.length()) {
      when (val v = arr.get(i)) {
        JSONObject.NULL -> out.pushNull()
        is Boolean -> out.pushBoolean(v)
        is Number -> out.pushDouble(v.toDouble())
        is JSONObject -> out.pushMap(toMap(v))
        is JSONArray -> out.pushArray(toArray(v))
        else -> out.pushString(v.toString())
      }
    }
    return out
  }
}
