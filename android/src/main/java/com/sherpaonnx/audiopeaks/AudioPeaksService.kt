package com.sherpaonnx.audiopeaks

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audiomix.AudioMixService
import org.json.JSONObject
import java.util.concurrent.Executors

/**
 * Bridge side of the native audio peaks: the request is a small map (the
 * source and a few numbers), the shared C++ side streams the decode and keeps
 * the result native. Two computations may run at once.
 */
internal object AudioPeaksService {
  private val executor = Executors.newFixedThreadPool(2) { r ->
    Thread(r, "sherpa-audio-peaks").apply { isDaemon = true }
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
        else -> map.putString(k, v.toString())
      }
    }
    return map
  }

  private fun settle(json: String, promise: Promise) {
    val obj = try {
      JSONObject(json)
    } catch (e: Exception) {
      promise.reject("AUDIO_PEAKS_SOURCE_FAILED", "bad native reply: $json")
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
          "AUDIO_PEAKS_SOURCE_FAILED"
        }
      else -> "AUDIO_PEAKS_SOURCE_FAILED"
    }
    promise.reject(code, msg, e)
  }

  /**
   * `request`: `{ kind, ref, file?, numbers: [channels, bucketUs, buckets,
   * fromUs, toUs, maxBuckets], operationId }`. A file source (`kind` 1) is a
   * FileSource map, resolved to a path FFmpeg opens here.
   */
  fun compute(request: ReadableMap, resolveFile: (ReadableMap) -> AudioMixService.ResolvedFile, promise: Promise) {
    val kind = request.getInt("kind")
    val ref = if (request.hasKey("ref") && !request.isNull("ref")) request.getString("ref") ?: "" else ""
    val nums = request.getArray("numbers")
    if (nums == null) {
      promise.reject("AUDIO_PEAKS_INVALID_ARGUMENT", "numbers missing")
      return
    }
    val numbers = DoubleArray(nums.size()) { nums.getDouble(it) }
    val opId = if (request.hasKey("operationId") && !request.isNull("operationId")) {
      request.getString("operationId") ?: ""
    } else {
      ""
    }
    val file = if (kind == 1 && request.hasKey("file")) request.getMap("file") else null
    executor.execute {
      var cleanup: (() -> Unit)? = null
      try {
        var path = ref
        if (kind == 1) {
          val src = file ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_PEAKS_INVALID_ARGUMENT", "file source missing")
          val resolved = resolveFile(src)
          cleanup = resolved.cleanup
          path = resolved.path
        }
        settle(AudioPeaksNative.nativeCompute(kind, path, numbers, opId), promise)
      } catch (e: Throwable) {
        fail(promise, e)
      } finally {
        cleanup?.let { runCatching { it() } }
      }
    }
  }

  fun renderImage(
    peaksId: String,
    numbers: ReadableArray,
    waveColor: String,
    backgroundColor: String,
    promise: Promise,
  ) {
    val n = DoubleArray(numbers.size()) { numbers.getDouble(it) }
    executor.execute {
      try {
        settle(AudioPeaksNative.nativeRenderImage(peaksId, n, waveColor, backgroundColor), promise)
      } catch (e: Throwable) {
        fail(promise, e)
      }
    }
  }

  fun cancel(operationId: String) {
    com.sherpaonnx.cancel.NativeCancel.cancel(operationId)
  }

  fun release(peaksId: String, promise: Promise) {
    try {
      AudioPeaksNative.nativeRelease(peaksId)
      promise.resolve(null)
    } catch (e: Throwable) {
      fail(promise, e)
    }
  }

  fun stats(promise: Promise) {
    try {
      settle(AudioPeaksNative.nativeStats(), promise)
    } catch (e: Throwable) {
      fail(promise, e)
    }
  }
}
