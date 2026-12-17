package com.sherpaonnx.segment.engine

import com.facebook.react.bridge.Promise
import com.sherpaonnx.errors.ProviderErrors
import java.util.concurrent.ConcurrentHashMap
import org.json.JSONObject

data class SegmentAnnotationSnapshot(
  val reason: String,
  val source: String,
  val createdAtMs: Long,
  val segmentIndex: Int,
)

private class SegmentationEngineException(
  val code: String,
  override val message: String,
  /**
   * The provider report (JSON) of a failed init of the policy's VAD model, "" when its init failed
   * before any attempt; null for every other failure.
   */
  val report: String? = null,
) : RuntimeException(message)

object SegmentationEngineRegistry {
  private val segmentAnnotationBySegmentId =
    ConcurrentHashMap<String, SegmentAnnotationSnapshot>()

  private fun policyJson(rawPolicy: Map<String, Any?>): String {
    return try {
      JSONObject(rawPolicy).toString()
    } catch (error: Exception) {
      throw SegmentationEngineException(
        code = "SEGMENTATION_POLICY_INVALID",
        message = error.message ?: "Invalid segmentation policy",
      )
    }
  }

  private fun requireOk(json: String?): JSONObject {
    if (json.isNullOrEmpty()) {
      throw SegmentationEngineException(
        code = "SEGMENT_INTERNAL_ERROR",
        message = "Segmentation engine native call failed",
      )
    }
    val root = JSONObject(json)
    if (!root.optBoolean("ok", false)) {
      throw SegmentationEngineException(
        code = root.optString("code", "SEGMENT_INTERNAL_ERROR"),
        message = root.optString("message", "Segmentation engine error"),
        report = if (root.has("report")) root.optString("report", "") else null,
      )
    }
    return root
  }

  private fun requireResult(raw: Map<String, Any>?): Map<String, Any> {
    if (raw?.get("ok") != true) {
      throw SegmentationEngineException(
        code = raw?.get("code") as? String ?: "SEGMENT_INTERNAL_ERROR",
        message = raw?.get("message") as? String ?: "Segmentation engine native call failed",
        report = raw?.get("report") as? String,
      )
    }
    return raw - "ok"
  }

  fun attachEngine(
    bufferId: String,
    domainRaw: String,
    rawPolicy: Map<String, Any?>,
  ): Map<String, Any> =
    requireResult(SegmentationEngineNative.nativeAttach(bufferId, domainRaw, policyJson(rawPolicy)))

  fun detachEngine(engineId: String, flushFinal: Boolean) {
    requireOk(SegmentationEngineNative.nativeDetach(engineId, flushFinal))
  }

  fun flushEngine(engineId: String) {
    requireOk(SegmentationEngineNative.nativeFlush(engineId))
  }

  fun getEngineInfo(engineId: String): Map<String, Any> =
    requireResult(SegmentationEngineNative.nativeGetInfo(engineId))

  fun releaseAll() {
    SegmentationEngineNative.nativeReleaseAll()
    segmentAnnotationBySegmentId.clear()
  }

  fun recordSegmentAnnotation(
    segmentId: String,
    annotation: SegmentAnnotationSnapshot,
  ) {
    SegmentationEngineNative.nativeRecordAnnotation(
      segmentId,
      annotation.reason,
      annotation.source,
      annotation.createdAtMs,
      annotation.segmentIndex,
    )
    // Keep a thin mirror for consumeSegmentAnnotation callers.
    segmentAnnotationBySegmentId[segmentId] = annotation
  }

  fun consumeSegmentAnnotation(segmentId: String): SegmentAnnotationSnapshot? {
    return segmentAnnotationBySegmentId.remove(segmentId) ?: peekSegmentAnnotation(segmentId)
  }

  fun peekSegmentAnnotation(segmentId: String): SegmentAnnotationSnapshot? {
    val json = SegmentationEngineNative.nativePeekAnnotation(segmentId)
    if (json.isNotEmpty()) {
      val root = JSONObject(json)
      if (root.optBoolean("found", false)) {
        return SegmentAnnotationSnapshot(
          reason = root.optString("reason", "manual_commit"),
          source = root.optString("source", "segmentation_engine"),
          createdAtMs = root.optLong("createdAtMs", 0L),
          segmentIndex = root.optInt("segmentIndex", 0),
        )
      }
    }
    return segmentAnnotationBySegmentId[segmentId]
  }

  fun segmentOfflineBuffer(
    bufferId: String,
    domainRaw: String,
    rawPolicy: Map<String, Any?>,
  ): Map<String, Any> =
    requireResult(
      SegmentationEngineNative.nativeSegmentOffline(bufferId, domainRaw, policyJson(rawPolicy)),
    )

  /**
   * Rejects `promise` for a failed native call. A failed init of the policy's VAD model is
   * rejected like every module's init: `VAD_PROVIDER_FAILED` (`userInfo` { provider, phase:
   * 'init', attempts }), `VAD_OUT_OF_MEMORY` or `SEGMENTATION_POLICY_MODEL_UNAVAILABLE`
   * (the last attempt was cpu), the last two with `userInfo.attempts`. A VAD run that failed
   * off cpu is `VAD_PROVIDER_FAILED` with `userInfo` { provider, phase: 'run' }.
   */
  fun reject(promise: Promise, throwable: Throwable, fallbackCode: String) {
    val (code, message) = toError(throwable, fallbackCode)
    val report = (throwable as? SegmentationEngineException)?.report
    if (report != null) {
      when (code) {
        "VAD_OUT_OF_MEMORY" ->
          ProviderErrors.rejectOutOfMemory(promise, code, message, report, throwable)
        else ->
          ProviderErrors.rejectInitFromReport(promise, report, code, message, throwable, "VAD_PROVIDER_FAILED")
      }
    } else if (ProviderErrors.isProviderFailedCode(code)) {
      ProviderErrors.reject(promise, code, message, throwable)
    } else {
      promise.reject(code, message, throwable)
    }
  }

  fun toError(
    throwable: Throwable,
    fallbackCode: String,
  ): Pair<String, String> {
    return if (throwable is SegmentationEngineException) {
      Pair(throwable.code, throwable.message)
    } else {
      Pair(fallbackCode, throwable.message ?: "Unknown segmentation engine error")
    }
  }
}
