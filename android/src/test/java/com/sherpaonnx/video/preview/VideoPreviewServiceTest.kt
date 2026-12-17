package com.sherpaonnx.video.preview

import com.facebook.react.bridge.Promise
import java.lang.reflect.Proxy
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class VideoPreviewServiceTest {
  @Test
  fun failedPostDiscardsThePromiseAndTheNextSeekSettlesOnce() {
    val calls = mutableListOf<String>()
    val promise = Proxy.newProxyInstance(
      Promise::class.java.classLoader,
      arrayOf(Promise::class.java),
    ) { _, method, args ->
      calls.add("${method.name}:${args?.firstOrNull()}")
      null
    } as Promise
    val requestId = "preview-test"

    assertThrows(IllegalStateException::class.java) {
      VideoPreviewService.postSeek(requestId, promise) { error("post failed") }
    }
    VideoPreviewService.onSeekSettled(requestId, hashMapOf("errorCode" to "stale"))
    assertEquals(emptyList<String>(), calls)

    VideoPreviewService.postSeek(requestId, promise) { emptyMap() }
    VideoPreviewService.onSeekSettled(requestId, hashMapOf("errorCode" to "cancelled"))
    VideoPreviewService.onSeekSettled(requestId, hashMapOf("errorCode" to "cancelled"))
    assertEquals(listOf("reject:cancelled"), calls)
  }
}
