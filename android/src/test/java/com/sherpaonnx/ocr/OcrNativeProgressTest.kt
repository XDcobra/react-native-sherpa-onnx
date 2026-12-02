package com.sherpaonnx.ocr

import org.junit.Assert.assertEquals
import org.junit.Test

class OcrNativeProgressTest {

  @Test
  fun concurrentOperations_eachGetOnlyTheirOwnProgress() {
    val a = mutableListOf<Int>()
    val b = mutableListOf<Int>()
    OcrNative.registerProgressListener("op-a") { _, done, _, _, _, _ -> a.add(done) }
    OcrNative.registerProgressListener("op-b") { _, done, _, _, _, _ -> b.add(done) }
    try {
      OcrNative.onNativeProgress("op-a", 1, 4, "recognize", 0, 1)
      OcrNative.onNativeProgress("op-b", 2, 4, "recognize", 0, 1)
      OcrNative.onNativeProgress("op-a", 3, 4, "recognize", 0, 1)
      assertEquals(listOf(1, 3), a)
      assertEquals(listOf(2), b)
    } finally {
      OcrNative.unregisterProgressListener("op-a")
      OcrNative.unregisterProgressListener("op-b")
    }
  }

  @Test
  fun unregisteredOperation_isIgnored() {
    val seen = mutableListOf<Int>()
    OcrNative.registerProgressListener("op-c") { _, done, _, _, _, _ -> seen.add(done) }
    OcrNative.unregisterProgressListener("op-c")
    OcrNative.onNativeProgress("op-c", 1, 2, "recognize", 0, 1)
    OcrNative.onNativeProgress(null, 1, 2, "recognize", 0, 1)
    assertEquals(emptyList<Int>(), seen)
  }
}
