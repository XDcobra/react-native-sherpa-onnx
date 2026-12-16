package com.sherpaonnx.audio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class AudioSaveRangesTest {
  @Test
  fun sharedFrameSpansFixture() {
    val fixture = checkNotNull(javaClass.getResourceAsStream("/audiobuffer/save-ranges.txt"))
    val rows = fixture.bufferedReader().use { it.readLines() }
      .filter { it.isNotBlank() && !it.startsWith("#") }
    assertTrue(rows.isNotEmpty())
    for (row in rows) {
      val fields = row.split(Regex("\\s+")).iterator()
      val name = fields.next()
      val rate = fields.next().toInt()
      val frames = fields.next().toLong()
      val ranges = List(fields.next().toInt()) {
        AudioSaveRanges.UsRange(fields.next().toDouble(), fields.next().toDouble())
      }
      val expected = List(fields.next().toInt()) {
        FrameSpan(fields.next().toLong(), fields.next().toLong())
      }
      val spans = AudioSaveRanges.toFrameSpans(AudioSaveRanges.normalizeUs(ranges), rate, frames)
      assertEquals(name, expected, spans)
      assertEquals(name, expected.sumOf { it.length }, AudioSaveRanges.totalFrames(spans))
      assertTrue(name, !fields.hasNext())
    }
  }

  @Test
  fun normalizeMergesOverlappingAndTouching() {
    val merged = AudioSaveRanges.normalizeUs(
      listOf(
        AudioSaveRanges.UsRange(100_000.0, 200_000.0),
        AudioSaveRanges.UsRange(50_000.0, 80_000.0),
        AudioSaveRanges.UsRange(180_000.0, 250_000.0),
        AudioSaveRanges.UsRange(250_000.0, 300_000.0),
      )
    )
    assertEquals(2, merged.size)
    assertEquals(50_000.0, merged[0].fromUs, 0.0)
    assertEquals(80_000.0, merged[0].toUs, 0.0)
    assertEquals(100_000.0, merged[1].fromUs, 0.0)
    assertEquals(300_000.0, merged[1].toUs, 0.0)
  }

  @Test
  fun toFrameSpansClampsAndDropsEmpty() {
    // 16 kHz: 1 s (1_000_000 µs) = 16000 frames
    val spans = AudioSaveRanges.toFrameSpans(
      listOf(
        AudioSaveRanges.UsRange(-100_000.0, 500_000.0),
        AudioSaveRanges.UsRange(900_000.0, 2000_000.0),
        AudioSaveRanges.UsRange(1500_000.0, 1500_000.0),
      ),
      sampleRate = 16000,
      totalFrames = 16000L,
    )
    assertEquals(2, spans.size)
    assertEquals(0L, spans[0].startFrame)
    assertEquals(8000L, spans[0].endFrame)
    assertEquals(14400L, spans[1].startFrame)
    assertEquals(16000L, spans[1].endFrame)
    assertEquals(9600L, AudioSaveRanges.totalFrames(spans))
  }

  @Test
  fun emptySelectionWhenAllOutOfBounds() {
    val spans = AudioSaveRanges.toFrameSpans(
      listOf(AudioSaveRanges.UsRange(5000_000.0, 6000_000.0)),
      sampleRate = 16000,
      totalFrames = 16000L,
    )
    assertTrue(spans.isEmpty())
    assertEquals(0L, AudioSaveRanges.totalFrames(spans))
  }
}
