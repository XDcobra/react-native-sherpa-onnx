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
  /** The provider of a failure that names none (every path uses this one value). */
  const val UNKNOWN_PROVIDER = "unknown"

  private const val PROVIDER_FAILED_SUFFIX = "_PROVIDER_FAILED"

  /**
   * Reads the provider out of a provider failure text: the shared C++ reader over JNI. A test
   * replaces it, since a JVM unit test has no native library.
   */
  internal var providerReader: (String) -> String = { ProviderFailureNative.nativeProviderOf(it) }

  /** A JVM test supplies a JavaOnlyMap because the React Native map requires a native runtime. */
  @Volatile
  internal var newMap: () -> WritableMap = { Arguments.createMap() }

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

  /** The provider named in a failure text (the shared C++ reader), [UNKNOWN_PROVIDER] without one. */
  fun providerOfMessage(message: String?): String =
    if (message.isNullOrEmpty()) UNKNOWN_PROVIDER else providerReader(message)

  /** `userInfo` of a provider failure: the provider, the phase (`init` or `run`) and, at init, the attempts. */
  fun userInfo(provider: String, phase: String = "run", attempts: WritableArray? = null): WritableMap {
    val map = newMap()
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
      val provider = parsed.optString("provider").ifEmpty { UNKNOWN_PROVIDER }
      val code = providerCode ?: (initCode.removeSuffix("_INIT_FAILED") + "_PROVIDER_FAILED")
      promise.reject(code, message, throwable, userInfo(provider, "init", attempts))
      return
    }
    val info = Arguments.createMap()
    info.putArray("attempts", attempts)
    promise.reject(initCode, message, throwable, info)
  }

  /**
   * Rejects a failed init with the code the shared C++ chose (common/init/SoInitError.h through
   * the module's code row; the bridge writes no code of its own): a `<MODULE>_PROVIDER_FAILED`
   * gets `userInfo` { provider, phase: 'init', attempts }, every other code `{ attempts }` (empty
   * without a report, e.g. an invalid option or a busy instance).
   */
  fun rejectInitFailure(promise: Promise, code: String, message: String, report: String?) {
    val attempts = attemptsOf(report)
    val cause: Throwable? = null
    if (isProviderFailedCode(code)) {
      val provider = parseReport(report)?.optString("provider")?.ifEmpty { null } ?: UNKNOWN_PROVIDER
      promise.reject(code, message, cause, userInfo(provider, "init", attempts))
      return
    }
    val info = Arguments.createMap()
    info.putArray("attempts", attempts)
    promise.reject(code, message, cause, info)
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
    if (!isProviderFailedCode(code)) return
    val message = raw["error"] as? String ?: code
    throw ProviderFailedException(code, message, providerOfMessage(message))
  }

  /** True for a `<MODULE>_PROVIDER_FAILED` code. */
  fun isProviderFailedCode(code: String?): Boolean =
    code != null && code.length > PROVIDER_FAILED_SUFFIX.length && code.endsWith(PROVIDER_FAILED_SUFFIX)

  /**
   * The provider failure `e` is or wraps: a [ProviderFailedException], or a coded native failure
   * ([NativeCodedException], the JNI crossing of every native provider failure) with a
   * `<MODULE>_PROVIDER_FAILED` code; else null. Nothing reads a code out of message text.
   */
  fun providerFailureOf(e: Throwable): ProviderFailedException? {
    var t: Throwable? = e
    while (t != null) {
      if (t is ProviderFailedException) return t
      if (t is NativeCodedException && isProviderFailedCode(t.code)) {
        val message = t.message ?: t.code
        return ProviderFailedException(t.code, message, providerOfMessage(message))
      }
      t = t.cause
    }
    return null
  }

  /**
   * The text a pipeline worker completes with for `e`: a provider failure starts
   * with its code (`<MODULE>_PROVIDER_FAILED: ... (execution provider p)`), like the text the
   * native layer throws; anything else is the plain message. The completion sends the code and
   * the provider as fields (`errorCode`, `errorProvider`); nothing reads this text for either.
   */
  fun completionError(e: Throwable, fallback: String): String {
    val provider = providerFailureOf(e) ?: return e.message ?: fallback
    val message = provider.message ?: provider.code
    return if (message.startsWith("${provider.code}:")) message else "${provider.code}: $message"
  }

  /**
   * Rejects `promise` when `e` is (or wraps) a provider failure (`userInfo` { provider, phase:
   * 'run' }); returns true then.
   */
  fun rejectIfProviderFailure(promise: Promise, e: Throwable): Boolean {
    val provider = providerFailureOf(e) ?: return false
    promise.reject(provider.code, provider.message, e, userInfo(provider.provider))
    return true
  }

  /**
   * Rejects with `code`; provider failures carry `userInfo` { provider, phase: 'run' }.
   */
  fun reject(
    promise: Promise,
    code: String,
    message: String,
    throwable: Throwable? = null,
  ) {
    if (isProviderFailedCode(code)) {
      promise.reject(code, message, throwable, userInfo(providerOfMessage(message)))
    } else if (throwable != null) {
      promise.reject(code, message, throwable)
    } else {
      promise.reject(code, message)
    }
  }
}
