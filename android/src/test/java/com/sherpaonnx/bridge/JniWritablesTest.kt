package com.sherpaonnx.bridge

import com.facebook.react.bridge.JavaOnlyArray
import com.facebook.react.bridge.JavaOnlyMap
import com.sherpaonnx.alignment.core.AlignmentWrittenResult
import com.sherpaonnx.diarization.core.DiarizationWrittenResult
import com.sherpaonnx.tts.nativeapi.TtsNative
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.speakerembedding.core.BufferEmbedding
import com.sherpaonnx.speakerembedding.core.flattenEnrollment
import com.sherpaonnx.vad.core.VadOfflineResult
import org.junit.Assert.*
import org.junit.Test

class JniWritablesTest {
  private val converter = WritableConverter({ JavaOnlyMap() }, { JavaOnlyArray() })

  @Test fun packedMapValuesKeepPrecisionAndSignedRange() {
    val map = converter.soValueMap(mapOf(
      "floats" to floatArrayOf(-0.1f, 1.5f),
      "ints" to intArrayOf(Int.MIN_VALUE, Int.MAX_VALUE),
    ), "CODE")
    val floats = map.getArray("floats")!!
    assertEquals(-0.1f.toDouble(), floats.getDouble(0), 0.0)
    assertEquals(1.5, floats.getDouble(1), 0.0)
    val ints = map.getArray("ints")!!
    assertEquals(Int.MIN_VALUE, ints.getInt(0))
    assertEquals(Int.MAX_VALUE, ints.getInt(1))
  }

  @Test fun packedMicrosecondsKeepDoublePrecisionAndEmptyLists() {
    val times = longArrayOf(16_777_217L, 4_294_967_297L)
    val raw = hashMapOf<String, Any>("success" to true, "timestampsUs" to times, "rows" to listOf(times, longArrayOf()))
    val result = converter.soValueMap(computePayload(raw), "CODE")
    assertFalse(result.hasKey("success"))
    assertSame(times, raw["timestampsUs"])
    assertEquals(16_777_217.0, result.getArray("timestampsUs")!!.getDouble(0), 0.0)
    val rows = result.getArray("rows")!!
    assertEquals(4_294_967_297.0, rows.getArray(0)!!.getDouble(1), 0.0)
    assertEquals(0, rows.getArray(1)!!.size())
  }

  @Test fun nestedPackedAndEmptyArraysKeepTheirPositions() {
    val items = listOf(floatArrayOf(), null, intArrayOf(), floatArrayOf(2f), intArrayOf(-1))
    val list = converter.soValueMap(mapOf("items" to items), "CODE").getArray("items")!!
    assertEquals(0, list.getArray(0)!!.size())
    assertTrue(list.isNull(1))
    assertEquals(0, list.getArray(2)!!.size())
    assertEquals(2.0, list.getArray(3)!!.getDouble(0), 0.0)
    assertEquals(-1, list.getArray(4)!!.getInt(0))
  }

  @Test fun soValueKeepsExplicitNullsWhileHandBuiltMapsOmitThem() {
    val raw = hashMapOf("nullable" to null, "switches" to arrayListOf(hashMapOf("from" to null, "to" to "en")))
    val result = converter.soValueMap(raw, "CODE")
    assertTrue(result.hasKey("nullable"))
    assertTrue(result.isNull("nullable"))
    val row = result.getArray("switches")!!.getMap(0)!!
    assertTrue(row.hasKey("from"))
    assertTrue(row.isNull("from"))
    val legacy = converter.map(raw, "CODE")
    assertFalse(legacy.hasKey("nullable"))
    assertFalse(legacy.getArray("switches")!!.getMap(0)!!.hasKey("from"))
  }

  @Test fun computeControlFieldsStayOffTheWire() {
    val tags = hashMapOf<String, Any>("success" to true, "events" to emptyList<Any>())
    val result = converter.soValueMap(computePayload(tags), "CODE")
    assertFalse(result.hasKey("success"))
    assertEquals(0, result.getArray("events")!!.size())
    val identified = hashMapOf<String, Any>("success" to true, "lang" to "en")
    val language = converter.soValueMap(computePayload(identified), "CODE")
    assertFalse(language.hasKey("success"))
    assertEquals("en", language.getString("lang"))
  }

  @Test fun speakerResultsKeepEmptyAndNullDistinctAndStripTheRate() {
    for (values in listOf(floatArrayOf(), floatArrayOf(-0.5f, 1f))) {
      val run = BufferEmbedding(hashMapOf("success" to true, "sampleRate" to 16000, "embedding" to values))
      assertEquals(16000, run.sampleRate)
      if (values.isEmpty()) assertNull(run.embedding) else assertSame(values, run.embedding)
      val out = converter.soValueMap(run.payload, "CODE")
      assertEquals(setOf("embedding"), out.toHashMap().keys)
      assertEquals(values.size, out.getArray("embedding")!!.size())
    }
    val missing = converter.soValueMap(hashMapOf("embedding" to null), "CODE")
    assertTrue(missing.hasKey("embedding"))
    assertTrue(missing.isNull("embedding"))
    assertThrows(IllegalStateException::class.java) { BufferEmbedding(hashMapOf("success" to true)) }
    val cancelled = assertThrows(NativeCodedException::class.java) {
      BufferEmbedding(hashMapOf("success" to false, "errorCode" to "SPEAKER_EMBEDDING_CANCELLED"))
    }
    assertEquals("SPEAKER_EMBEDDING_CANCELLED", cancelled.code)
  }

  @Test fun enrollmentKeepsFlatRowsEvenWhenManagerAddFails() {
    val first = floatArrayOf(0.125f, -0.5f)
    val second = floatArrayOf(0.25f, 1f)
    for ((ok, rows) in listOf(true to listOf(first, second), false to listOf(first), false to emptyList())) {
      val result = converter.soValueMap(mapOf("ok" to ok, "embeddings" to flattenEnrollment(rows)), "CODE")
      assertEquals(setOf("ok", "embeddings"), result.toHashMap().keys)
      assertEquals(ok, result.getBoolean("ok"))
      val flat = result.getArray("embeddings")!!
      assertEquals(rows.flatMap { it.toList() }.map { it.toDouble() }, (0 until flat.size()).map { flat.getDouble(it) })
    }
    assertThrows(IllegalStateException::class.java) {
      flattenEnrollment(listOf(first, floatArrayOf(1f)))
    }
    val add = converter.soValueMap(mapOf("ok" to true), "CODE")
    assertEquals(setOf("ok"), add.toHashMap().keys)
  }

  @Test fun speakerProviderFailureKeepsItsCodeAndProvider() {
    val reader = ProviderErrors.providerReader
    try {
      ProviderErrors.providerReader = { "nnapi" }
      val failure = assertThrows(ProviderErrors.ProviderFailedException::class.java) {
        BufferEmbedding(hashMapOf(
          "success" to false, "errorCode" to "SPEAKER_EMBEDDING_PROVIDER_FAILED", "error" to "failed",
        ))
      }
      assertEquals("SPEAKER_EMBEDDING_PROVIDER_FAILED", failure.code)
      assertEquals("nnapi", failure.provider)
    } finally {
      ProviderErrors.providerReader = reader
    }
  }

  @Test fun writtenDiarizationConsumesOnlyPrivateSegments() {
    val segments = arrayListOf(hashMapOf("start" to 0.25, "end" to 1.5, "speaker" to 1))
    fun raw() = hashMapOf<String, Any>(
      "segmentsToWrite" to segments, "segments" to emptyList<Any>(), "segmentCount" to 1,
      "success" to true, "sampleRate" to 16000, "numSpeakers" to 1, "speakersPerFrame" to intArrayOf(0, 2, 1),
    )
    val run = DiarizationWrittenResult(raw())
    assertSame(segments, run.segments)
    assertEquals(16000, run.sampleRate)
    val out = converter.soValueMap(run.payload, "CODE")
    assertFalse(out.hasKey("segmentsToWrite"))
    assertTrue(out.getBoolean("success"))
    assertEquals(16000, out.getInt("sampleRate"))
    assertEquals(1, out.getInt("segmentCount"))
    assertEquals(0, out.getArray("segments")!!.size())
    val frames = out.getArray("speakersPerFrame")!!
    assertEquals(listOf(0, 2, 1), (0 until frames.size()).map { frames.getInt(it) })
    assertThrows(IllegalStateException::class.java) { DiarizationWrittenResult(raw().apply { remove("sampleRate") }) }
    assertThrows(IllegalStateException::class.java) { DiarizationWrittenResult(raw().apply { put("segmentCount", 0) }) }
  }

  @Test fun writtenDiarizationAcceptsLongCountsWithoutNarrowing() {
    fun raw(count: Long) = hashMapOf<String, Any>(
      "segmentsToWrite" to listOf(mapOf("speaker" to 1)),
      "segmentCount" to count,
      "sampleRate" to 16000,
    )
    val result = DiarizationWrittenResult(raw(1L))
    assertEquals(1, result.segments.size)
    assertEquals(1L, result.payload["segmentCount"])
    assertThrows(IllegalStateException::class.java) { DiarizationWrittenResult(raw(0x1_0000_0001L)) }
  }

  @Test fun clusterRowsRemainATopLevelArrayOfMaps() {
    val rows = converter.soValueMapArray(listOf(
      mapOf("speaker" to 2, "embedding" to floatArrayOf(0.5f, 0f, -0.25f)),
      mapOf("speaker" to 0, "embedding" to floatArrayOf()),
    ), "CODE")
    assertEquals(2, rows.size())
    assertEquals(2, rows.getMap(0)!!.getInt("speaker"))
    assertEquals(-0.25, rows.getMap(0)!!.getArray("embedding")!!.getDouble(2), 0.0)
    assertEquals(0, rows.getMap(1)!!.getArray("embedding")!!.size())
    assertEquals(0, converter.soValueMapArray(emptyList(), "CODE").size())
    assertTrue(converter.soValueMapArray(listOf(mapOf("key" to null)), "CODE").getMap(0)!!.hasKey("key"))
  }

  @Test fun generatedAudioKeepsTheBufferAndConsumesSuccess() {
    val samples = floatArrayOf(-0.5f, 0f, 1f)
    val raw = hashMapOf<String, Any>("samples" to samples, "sampleRate" to 22050, "success" to true)
    val audio = TtsNative.readAudioResult(raw)!!
    assertSame(samples, audio.first)
    assertEquals(22050, audio.second)
    assertFalse(raw.containsKey("success"))
    val stopped = hashMapOf<String, Any>("success" to false, "errorCode" to "TTS_CANCELLED", "error" to "cancelled")
    val silent = hashMapOf<String, Any>("success" to true, "samples" to floatArrayOf(), "sampleRate" to 22050)
    assertNull(TtsNative.readAudioResult(silent))
    assertEquals(true, silent["success"])
    assertNull(TtsNative.readAudioResult(stopped))
    assertEquals(false, stopped["success"])
    assertEquals("TTS_CANCELLED" to "cancelled", TtsNative.generateError(stopped))
  }

  @Test fun writtenAlignmentStripsPrivateRowsAndComparesCountsNumerically() {
    val row = mapOf("anchorIndex" to 1, "payload" to mapOf("text" to "abc"))
    fun raw(count: Number) = hashMapOf<String, Any>(
      "segmentsToWrite" to listOf(row), "outputSegmentBufferId" to "seg_off_1", "segmentsWritten" to count,
    )
    for (count in listOf<Number>(1, 1L)) {
      val written = AlignmentWrittenResult(raw(count))
      assertSame(row, written.segments.single())
      val out = converter.soValueMap(written.payload, "CODE")
      assertEquals(setOf("outputSegmentBufferId", "segmentsWritten"), out.toHashMap().keys)
    }
    assertThrows(IllegalStateException::class.java) { AlignmentWrittenResult(raw(0x1_0000_0001L)) }
    assertThrows(IllegalStateException::class.java) { AlignmentWrittenResult(raw(0)) }
  }

  @Test fun alignmentConsumesOnlyPrivateSuccess() {
    val raw = hashMapOf<String, Any>("success" to true, "instanceId" to "a", "hasModel" to false)
    val out = converter.soValueMap(initPayloadWithoutSuccess(raw), "CODE")
    assertFalse(out.hasKey("success"))
    assertFalse(out.hasKey("providerAttempts"))
    assertFalse(out.getBoolean("hasModel"))
    assertEquals("a", out.getString("instanceId"))
    assertThrows(IllegalStateException::class.java) {
      initPayloadWithoutSuccess(hashMapOf("success" to false))
    }
  }

  @Test fun detectKeepsPublicFailureAndNestedRows() {
    val raw = mapOf("success" to false, "isStreaming" to true, "detectedModels" to emptyList<Any>(),
      "paths" to mapOf("encoder" to "/e"), "languages" to listOf(mapOf("iso6391Hint" to "en", "id" to "en-US")))
    val out = converter.soValueMap(raw, "CODE")
    assertFalse(out.getBoolean("success"))
    assertTrue(out.getBoolean("isStreaming"))
    assertEquals(0, out.getArray("detectedModels")!!.size())
    assertEquals("/e", out.getMap("paths")!!.getString("encoder"))
    assertEquals("en-US", out.getArray("languages")!!.getMap(0)!!.getString("id"))
  }

  @Test fun vadConsumesPrivateFieldsAndPreservesStats() {
    val init = hashMapOf<String, Any>("success" to true, "executionProvider" to "cpu")
    val info = converter.soValueMap(initPayloadWithoutSuccess(init), "CODE")
    assertFalse(info.hasKey("success"))
    assertEquals("cpu", info.getString("executionProvider"))
    val segments = arrayListOf(hashMapOf("startSample" to 0, "endSample" to 800))
    val result = VadOfflineResult(hashMapOf(
      "sampleRate" to 16000, "segments" to segments, "segmentCount" to 1, "speechDurationUs" to 50000.0,
    ))
    assertEquals(16000, result.sampleRate)
    assertSame(segments, result.segments)
    val stats = converter.soValueMap(result.stats, "CODE")
    assertFalse(stats.hasKey("sampleRate"))
    assertFalse(stats.hasKey("segments"))
    assertEquals(1, stats.getInt("segmentCount"))
    assertEquals(50000.0, stats.getDouble("speechDurationUs"), 0.0)
  }

  @Test fun soValueInitKeepsPublicSuccess() {
    val init = hashMapOf("success" to true, "executionProvider" to "cpu")
    assertTrue(converter.soValueMap(init, "CODE").getBoolean("success"))
  }

  @Test fun computeFailuresReject() {
    assertThrows(IllegalStateException::class.java) { computePayload(hashMapOf()) }
    val failed = hashMapOf<String, Any>("success" to false, "errorCode" to "TAG_FAILED", "error" to "failed")
    val error = assertThrows(NativeCodedException::class.java) { computePayload(HashMap(failed)) }
    assertEquals("TAG_FAILED", error.code)
    failed["outOfMemory"] = true
    assertThrows(NativeOutOfMemoryException::class.java) { computePayload(failed) }
    assertThrows(IllegalStateException::class.java) { computePayload(null) }
  }

  @Test fun unsupportedContentsStillFailWithModuleCode() {
    val error = assertThrows(NativeCodedException::class.java) {
      converter.map(mapOf("rows" to listOf(byteArrayOf(1))), "CODE")
    }
    assertEquals("CODE", error.code)
  }
}
