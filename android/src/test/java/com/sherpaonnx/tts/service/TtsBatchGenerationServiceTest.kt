package com.sherpaonnx.tts.service

import com.facebook.react.bridge.Promise
import com.sherpaonnx.errors.NativeOutOfMemoryException
import java.lang.reflect.Proxy
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Test

class TtsBatchGenerationServiceTest {
  @Test
  fun rejectsNativeConversionAndJvmAllocationFailuresWithTtsOutOfMemory() {
    for (failure in listOf(NativeOutOfMemoryException("conversion failed"), OutOfMemoryError())) {
      val rejections = mutableListOf<String>()
      val promise = Proxy.newProxyInstance(
        Promise::class.java.classLoader,
        arrayOf(Promise::class.java),
      ) { _, method, args ->
        assertEquals("reject", method.name)
        rejections.add(args[0] as String)
        assertSame(failure, args[2])
        null
      } as Promise

      TtsBatchGenerationService.withSynthesisErrors(promise) { throw failure }
      assertEquals(listOf("TTS_OUT_OF_MEMORY"), rejections)
    }
  }
}
