package com.sherpaonnx.errors

import com.facebook.react.bridge.JavaOnlyArray
import com.facebook.react.bridge.JavaOnlyMap
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableMap
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Every rejection of an engine init carries `userInfo.attempts`. */
class InitRejectionPromiseTest {

  private class Rejection(val code: String?, val message: String?, val userInfo: WritableMap?)

  private class RecordingPromise : Promise {
    val rejections = ArrayList<Rejection>()
    var resolved: Any? = null

    override fun resolve(value: Any?) {
      resolved = value
    }

    override fun reject(code: String, message: String?) {
      rejections.add(Rejection(code, message, null))
    }

    override fun reject(code: String, throwable: Throwable?) {
      rejections.add(Rejection(code, throwable?.message, null))
    }

    override fun reject(code: String, message: String?, throwable: Throwable?) {
      rejections.add(Rejection(code, message, null))
    }

    override fun reject(throwable: Throwable) {
      rejections.add(Rejection(null, throwable.message, null))
    }

    override fun reject(throwable: Throwable, userInfo: WritableMap) {
      rejections.add(Rejection(null, throwable.message, userInfo))
    }

    override fun reject(code: String, userInfo: WritableMap) {
      rejections.add(Rejection(code, null, userInfo))
    }

    override fun reject(code: String, throwable: Throwable?, userInfo: WritableMap) {
      rejections.add(Rejection(code, throwable?.message, userInfo))
    }

    override fun reject(code: String, message: String?, userInfo: WritableMap) {
      rejections.add(Rejection(code, message, userInfo))
    }

    override fun reject(code: String?, message: String?, throwable: Throwable?, userInfo: WritableMap?) {
      rejections.add(Rejection(code, message, userInfo))
    }

    @Deprecated("Prefer passing a module-specific error code to JS.")
    override fun reject(message: String) {
      rejections.add(Rejection(null, message, null))
    }
  }

  private fun emptyInfo(): WritableMap = JavaOnlyMap().also { it.putArray("attempts", JavaOnlyArray()) }

  private fun wrap(inner: RecordingPromise) = InitRejectionPromise(inner, ::emptyInfo)

  private fun attemptsOf(r: Rejection) = r.userInfo?.getArray("attempts")

  @Test
  fun anInitFailedBeforeTheFirstAttemptGetsAnEmptyAttemptsList() {
    val inner = RecordingPromise()
    val promise = wrap(inner)
    promise.reject("STT_INIT_FAILED", "Model directory does not exist")
    promise.reject("TTS_INIT_FAILED", "detect failed", RuntimeException("x"))
    promise.reject("VAD_INIT_FAILED", RuntimeException("boom"))
    assertEquals(3, inner.rejections.size)
    for (r in inner.rejections) {
      assertNotNull(r.code, attemptsOf(r))
      assertEquals(0, attemptsOf(r)!!.size())
    }
    assertEquals("boom", inner.rejections[2].message)
  }

  @Test
  fun anInitOutOfMemoryGetsAttemptsToo() {
    val inner = RecordingPromise()
    wrap(inner).reject("OCR_OUT_OF_MEMORY", "Not enough memory", OutOfMemoryError())
    assertEquals("OCR_OUT_OF_MEMORY", inner.rejections[0].code)
    assertEquals(0, attemptsOf(inner.rejections[0])!!.size())
  }

  @Test
  fun aRejectionThatCarriesUserInfoPassesThroughUnchanged() {
    val inner = RecordingPromise()
    val own = JavaOnlyMap().also { it.putArray("attempts", JavaOnlyArray().also { a -> a.pushString("x") }) }
    wrap(inner).reject("KWS_INIT_FAILED", "m", null, own)
    assertEquals(1, attemptsOf(inner.rejections[0])!!.size())
  }

  @Test
  fun otherCodesAndResolvesAreLeftAlone() {
    val inner = RecordingPromise()
    val promise = wrap(inner)
    promise.reject("TTS_INVALID_ARGUMENT", "bad")
    promise.resolve("ok")
    assertNull(inner.rejections[0].userInfo)
    assertEquals("ok", inner.resolved)
  }

  @Test
  fun modelDirectionErrorsKeepTheirCodeAndMessage() {
    val inner = RecordingPromise()
    val promise = wrap(inner)
    for ((code, factory) in listOf(
      "STT_INVALID_ARGUMENT" to "createStreamingStt",
      "ENHANCEMENT_INVALID_ARGUMENT" to "createStreamingEnhancement",
      "PUNCTUATION_INVALID_ARGUMENT" to "createStreamingPunctuation",
    )) {
      val message = "model is incompatible with streaming; $factory needs a streaming model"
      promise.reject(code, message)
      assertEquals(code, inner.rejections.last().code)
      assertEquals(message, inner.rejections.last().message)
      assertNull(inner.rejections.last().userInfo)
    }
  }

  @Test
  fun onlyInitAndOutOfMemoryCodesNeedAttempts() {
    assertTrue(InitRejectionPromise.needsAttempts("STT_INIT_FAILED"))
    assertTrue(InitRejectionPromise.needsAttempts("STT_OUT_OF_MEMORY"))
    assertFalse(InitRejectionPromise.needsAttempts("STT_PROVIDER_FAILED"))
    assertFalse(InitRejectionPromise.needsAttempts("STT_INVALID_ARGUMENT"))
    assertFalse(InitRejectionPromise.needsAttempts(null))
  }
}
