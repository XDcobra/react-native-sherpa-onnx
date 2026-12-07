package com.sherpaonnx.errors

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableMap

/**
 * The promise of an engine init. Every rejection of an init carries `userInfo.attempts`: a
 * `<MODULE>_INIT_FAILED` or `<MODULE>_OUT_OF_MEMORY` rejected without `userInfo` (a failure before
 * the first attempt: detection, a missing path, an invalid configuration) gets an empty list, so
 * `error.userInfo.attempts` is always an array. Rejections that carry `userInfo` (the ones built
 * from the attempt report, [ProviderErrors.rejectInit], [ProviderErrors.rejectOutOfMemory]) pass
 * through unchanged.
 *
 * @param emptyInfo `{ attempts: [] }`; replaced in unit tests, where the React Native maps need a
 *   native library.
 */
class InitRejectionPromise(
  private val delegate: Promise,
  private val emptyInfo: () -> WritableMap = ::emptyAttemptsInfo,
) : Promise by delegate {

  override fun reject(code: String, message: String?) = rejectWith(code, message, null)

  override fun reject(code: String, throwable: Throwable?) = rejectWith(code, throwable?.message, throwable)

  override fun reject(code: String, message: String?, throwable: Throwable?) =
    rejectWith(code, message, throwable)

  private fun rejectWith(code: String, message: String?, throwable: Throwable?) {
    if (needsAttempts(code)) {
      delegate.reject(code, message, throwable, emptyInfo())
    } else {
      delegate.reject(code, message, throwable)
    }
  }

  companion object {
    /** The codes of an init rejection that lists attempts. */
    fun needsAttempts(code: String?): Boolean =
      code != null && (code.endsWith("_INIT_FAILED") || code.endsWith("_OUT_OF_MEMORY"))

    private fun emptyAttemptsInfo(): WritableMap {
      val info = Arguments.createMap()
      info.putArray("attempts", Arguments.createArray())
      return info
    }
  }
}
