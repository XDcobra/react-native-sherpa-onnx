package com.sherpaonnx.errors

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableMap

/**
 * Execution-provider fields of the bridges, mirroring iOS
 * (ios/provider/SherpaProviderErrors.h): the provider that runs after the init
 * fallback (`executionProvider` in init results) and the rejection for a run that
 * failed under a provider other than cpu (`<MODULE>_PROVIDER_FAILED`, with
 * `userInfo.provider`).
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

  /** Copies `executionProvider` of a native init result into the JS result. */
  fun putExecutionProvider(target: WritableMap, raw: Map<*, *>?) {
    target.putString("executionProvider", executionProviderOf(raw))
  }

  /** The provider named in a wrapper message (`... (execution provider coreml)`), else `fallback`. */
  fun providerOfMessage(message: String?, fallback: String = "cpu"): String =
    message?.let { PROVIDER_SUFFIX.find(it)?.groupValues?.get(1) } ?: fallback

  fun userInfo(provider: String): WritableMap {
    val map = Arguments.createMap()
    map.putString("provider", provider)
    return map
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

  /** Rejects `promise` when `e` is (or wraps) a provider failure; returns true then. */
  fun rejectIfProviderFailure(promise: Promise, e: Throwable): Boolean {
    var t: Throwable? = e
    while (t != null) {
      if (t is ProviderFailedException) {
        promise.reject(t.code, t.message, t, userInfo(t.provider))
        return true
      }
      val parsed = fromNativeMessage(t.message)
      if (parsed != null) {
        promise.reject(parsed.code, parsed.message, t, userInfo(parsed.provider))
        return true
      }
      t = t.cause
    }
    return false
  }

  /** Rejects with `code`; provider failures carry `userInfo.provider`. */
  fun reject(promise: Promise, code: String, message: String, throwable: Throwable? = null) {
    if (code.endsWith("_PROVIDER_FAILED")) {
      promise.reject(code, message, throwable, userInfo(providerOfMessage(message)))
    } else if (throwable != null) {
      promise.reject(code, message, throwable)
    } else {
      promise.reject(code, message)
    }
  }
}
