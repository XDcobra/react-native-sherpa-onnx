package com.sherpaonnx.download

import java.io.File
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ForegroundDownloaderTest {
  private val file = File.createTempFile("range", ".bin").apply { writeText("abc") }

  @After
  fun tearDown() {
    file.delete()
  }

  @Test
  fun restartUsesThe416LengthWithoutPriorResponseState() {
    assertEquals(3L, completedRangeLength("bytes */3", file))
    assertEquals(3L, completedRangeLength(" BYTES */003 ", file))
  }

  @Test
  fun neitherPartialNorOversizedFilesAreComplete() {
    assertNull(completedRangeLength("bytes */4", file))
    assertNull(completedRangeLength("bytes */2", file))
  }

  @Test
  fun rejectsMissingMalformedOrOverflowingLengths() {
    val invalid = listOf(
      null, "bytes 0-2/3", "items */3", "bytes */3x", "bytes */+3",
      "bytes */", "bytes */9223372036854775808",
    )
    for (header in invalid) {
      assertNull(header, completedRangeLength(header, file))
    }
  }

  @Test
  fun rejectsEmptyAndMissingFiles() {
    file.writeText("")
    assertNull(completedRangeLength("bytes */0", file))
    file.delete()
    assertNull(completedRangeLength("bytes */3", file))
  }
}
