package com.sherpaonnx.errors

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableArray
import com.facebook.react.bridge.WritableMap
import org.json.JSONArray
import org.json.JSONObject

/**
 * Execution-provider fields of the bridges, mirroring iOS
 * (ios/provider/SherpaProviderErrors.h):
 * - the provider that runs (`executionProvider`) and every attempt the init made
 *   (`providerAttempts`) in the init results, from the native `providerReport`
 *   (ProviderLadderResult::ReportJson), which each native init result carries;
 * - the init rejection: `<MODULE>_PROVIDER_FAILED` (every attempt failed and the last
 *   one was not cpu; `userInfo` { provider, phase: 'init', attempts }) or
 *   `<MODULE>_INIT_FAILED` (the last attempt was cpu, or none was made; `userInfo.attempts`, an
 *   empty array when none was made);
 *   `<MODULE>_OUT_OF_MEMORY` ends the list (`rejectOutOfMemory`, `userInfo.attempts`);
 *   every init rejection carries `userInfo.attempts` ([InitRejectionPromise] adds an empty one to
 *   the rejections that were made without a report);
 * - the rejection for a run that failed under a provider other than cpu
 *   (`<MODULE>_PROVIDER_FAILED`, `userInfo` { provider, phase: 'run' }).
 */
object ProviderErrors {
  private val PROVIDER_SUFFIX = Regex("\\(execution provider ([^)]+)\\)")
  private val PROVIDER_CODE_PREFIX = Regex("^([A-Z][A-Z0-9_]*_PROVIDER_FAILED):\\s*")

  /** A run that failed under a provider other than cpu. */
  class ProviderFailedException(
    val code: String,
    message: String,
    val provider: String,
  ) : IllegalStateException(message)

  /** `executionProvider` of a native init result map, `cpu` when absent. */
  fun executionProviderOf(raw: Map<*, *>?): String =
    (raw?.get("executionProvider") as? String)?.takeIf { it.isNotBlank() } ?: "cpu"

  /** `providerReport` (JSON) of a native init result map, or null. */
  fun reportOf(raw: Map<*, *>?): String? =
    (raw?.get("providerReport") as? String)?.takeIf { it.isNotBlank() }

  private fun parseReport(report: String?): JSONObject? =
    try {
      if (report.isNullOrBlank()) null else JSONObject(report)
    } catch (e: Exception) {
      null
    }

  /** `kind` of a report: `ok`, `provider_failed`, `init_failed` or `out_of_memory`; null without one. */
  fun kindOf(report: String?): String? = parseReport(report)?.optString("kind")?.takeIf { it.isNotEmpty() }

  /** The attempts of a report as a JS array (empty without one). */
  fun attemptsOf(report: String?): WritableArray {
    val out = Arguments.createArray()
    val attempts: JSONArray = parseReport(report)?.optJSONArray("attempts") ?: return out
    for (i in 0 until attempts.length()) {
      val a = attempts.optJSONObject(i) ?: continue
      val map = Arguments.createMap()
      map.putString("provider", a.optString("provider"))
      if (a.has("model")) map.putString("model", a.optString("model"))
      map.putString("outcome", a.optString("outcome"))
      if (a.has("reason")) map.putString("reason", a.optString("reason"))
      if (a.has("message")) map.putString("message", a.optString("message"))
      map.putDouble("durationMs", a.optDouble("durationMs", 0.0))
      out.pushMap(map)
    }
    return out
  }

  /** Copies `providerAttempts` of a native report into the JS result. */
  fun putProviderAttempts(target: WritableMap, report: String?) {
    target.putArray("providerAttempts", attemptsOf(report))
  }

  /** Copies `executionProvider` and `providerAttempts` of a native init result into the JS result. */
  fun putExecutionProvider(target: WritableMap, raw: Map<*, *>?) {
    target.putString("executionProvider", executionProviderOf(raw))
    putProviderAttempts(target, reportOf(raw))
  }

  /** The provider named in a wrapper message (`... (execution provider coreml)`), else `fallback`. */
  fun providerOfMessage(message: String?, fallback: String = "cpu"): String =
    message?.let { PROVIDER_SUFFIX.find(it)?.groupValues?.get(1) } ?: fallback

  /** `userInfo` of a provider failure: the provider, the phase (`init` or `run`) and, at init, the attempts. */
  fun userInfo(provider: String, phase: String = "run", attempts: WritableArray? = null): WritableMap {
    val map = Arguments.createMap()
    map.putString("provider", provider)
    map.putString("phase", phase)
    if (attempts != null) map.putArray("attempts", attempts)
    return map
  }

  /**
   * Rejects a failed engine init from its native result `raw` (`providerReport`):
   * `<MODULE>_PROVIDER_FAILED` when every attempt failed and the last one was not cpu,
   * else `initCode` (`<MODULE>_INIT_FAILED`), the attempts in `userInfo`. Out of memory is
   * the caller's own code and never comes here.
   */
  fun rejectInit(
    promise: Promise,
    raw: Map<*, *>?,
    initCode: String,
    message: String,
    throwable: Throwable? = null,
    providerCode: String? = null,
  ) {
    rejectInitFromReport(promise, reportOf(raw), initCode, message, throwable, providerCode)
  }

  /**
   * [rejectInit] from a report string. `providerCode` names the provider-failed code when it is
   * not `initCode` with `_INIT_FAILED` replaced (a module whose init failure code differs).
   */
  fun rejectInitFromReport(
    promise: Promise,
    report: String?,
    initCode: String,
    message: String,
    throwable: Throwable? = null,
    providerCode: String? = null,
  ) {
    val parsed = parseReport(report)
    val attempts = attemptsOf(report)
    if (parsed?.optString("kind") == "provider_failed") {
      val provider = parsed.optString("provider").ifEmpty { "unknown" }
      val code = providerCode ?: (initCode.removeSuffix("_INIT_FAILED") + "_PROVIDER_FAILED")
      promise.reject(code, message, throwable, userInfo(provider, "init", attempts))
      return
    }
    val info = Arguments.createMap()
    info.putArray("attempts", attempts)
    promise.reject(initCode, message, throwable, info)
  }

  /**
   * Rejects an init that ran out of memory with `code` (`<MODULE>_OUT_OF_MEMORY`): `userInfo`
   * `{ attempts }` lists what was tried (empty without a report). The list ends there, so there
   * is no `provider` or `phase`.
   */
  fun rejectOutOfMemory(
    promise: Promise,
    code: String,
    message: String?,
    report: String? = null,
    throwable: Throwable? = null,
  ) {
    val info = Arguments.createMap()
    info.putArray("attempts", attemptsOf(report))
    promise.reject(code, message, throwable, info)
  }

  /** [rejectOutOfMemory] from a native init result map (`providerReport`). */
  fun rejectOutOfMemory(
    promise: Promise,
    raw: Map<*, *>?,
    code: String,
    message: String?,
    throwable: Throwable? = null,
  ) {
    rejectOutOfMemory(promise, code, message, reportOf(raw), throwable)
  }

  /**
   * Throws [ProviderFailedException] when a native run result carries a
   * `<MODULE>_PROVIDER_FAILED` errorCode.
   */
  fun throwIfProviderFailure(raw: Map<*, *>?) {
    val code = raw?.get("errorCode") as? String ?: return
    if (!code.endsWith("_PROVIDER_FAILED")) return
    val message = raw["error"] as? String ?: code
    throw ProviderFailedException(code, message, providerOfMessage(message))
  }

  /**
   * A native exception message of the form `<MODULE>_PROVIDER_FAILED: ...`
   * (alignment, separation) as a [ProviderFailedException], else null.
   */
  fun fromNativeMessage(message: String?): ProviderFailedException? {
    val m = message?.let { PROVIDER_CODE_PREFIX.find(it) } ?: return null
    val code = m.groupValues[1]
    return ProviderFailedException(code, message, providerOfMessage(message))
  }

  /**
   * The provider failure `e` is or wraps (a [ProviderFailedException] or a
   * `<MODULE>_PROVIDER_FAILED: ...` text), else null.
   */
  fun providerFailureOf(e: Throwable): ProviderFailedException? {
    var t: Throwable? = e
    while (t != null) {
      if (t is ProviderFailedException) return t
      fromNativeMessage(t.message)?.let { return it }
      t = t.cause
    }
    return null
  }

  /**
   * The text a pipeline worker completes with for `e`: a provider failure starts
   * with its code (`<MODULE>_PROVIDER_FAILED: ... (execution provider p)`), which
   * the JS completion turns back into the code and `userInfo.provider`; anything
   * else is the plain message.
   */
  fun completionError(e: Throwable, fallback: String): String {
    var t: Throwable? = e
    while (t != null) {
      if (t is ProviderFailedException) {
        val message = t.message ?: t.code
        return if (message.startsWith("${t.code}:")) message else "${t.code}: $message"
      }
      val text = t.message
      if (fromNativeMessage(text) != null && text != null) return text
      t = t.cause
    }
    return e.message ?: fallback
  }

  /** `userInfo` of a provider failure: phase `init` with the attempts when `report` says every attempt failed, else `run`. */
  private fun failureUserInfo(provider: String, report: String?): WritableMap =
    if (kindOf(report) == "provider_failed") {
      userInfo(provider, "init", attemptsOf(report))
    } else {
      userInfo(provider)
    }

  /**
   * Rejects `promise` when `e` is (or wraps) a provider failure; returns true then. `report` is
   * the native attempt report of the call's session init, when it has one (alignment).
   */
  fun rejectIfProviderFailure(promise: Promise, e: Throwable, report: String? = null): Boolean {
    var t: Throwable? = e
    while (t != null) {
      if (t is ProviderFailedException) {
        promise.reject(t.code, t.message, t, failureUserInfo(t.provider, report))
        return true
      }
      val parsed = fromNativeMessage(t.message)
      if (parsed != null) {
        promise.reject(parsed.code, parsed.message, t, failureUserInfo(parsed.provider, report))
        return true
      }
      t = t.cause
    }
    return false
  }

  /**
   * Rejects with `code`; provider failures carry `userInfo` { provider, phase }. A failure of
   * the session's own init (the native `report` says `provider_failed`) is phase `init`, with
   * the attempts; any other provider failure is phase `run`.
   */
  fun reject(
    promise: Promise,
    code: String,
    message: String,
    throwable: Throwable? = null,
    report: String? = null,
  ) {
    if (code.endsWith("_PROVIDER_FAILED")) {
      promise.reject(code, message, throwable, failureUserInfo(providerOfMessage(message), report))
    } else if (throwable != null) {
      promise.reject(code, message, throwable)
    } else {
      promise.reject(code, message)
    }
  }
}
