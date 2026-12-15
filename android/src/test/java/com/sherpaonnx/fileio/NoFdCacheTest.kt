package com.sherpaonnx.fileio

import java.io.File
import java.nio.file.Files
import org.junit.After
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class NoFdCacheTest {
  private val dir = Files.createTempDirectory("nofd").toFile()
  private val cache = NoFdCache(dir) {}
  private val root = cache.root().apply { mkdir() }

  @After
  fun tearDown() {
    dir.deleteRecursively()
  }

  private fun temp(ageMinutes: Long) = File.createTempFile("copy", ".tmp", root).apply {
    writeText("partial")
    assertTrue(setLastModified(System.currentTimeMillis() - ageMinutes * 60_000L))
  }

  @Test
  fun evictsOnlyStagingFilesOlderThanAnHour() {
    val old = temp(61)
    val recent = temp(59)
    val complete = File(root, "file.wav").apply {
      writeText("complete")
      assertTrue(setLastModified(old.lastModified()))
    }
    cache.evict()
    assertFalse(old.exists())
    assertTrue(recent.exists())
    assertTrue(complete.exists())
  }

  @Test
  fun protectsRecentWritesFromAggressiveAgeAndSizeLimits() {
    val recent = temp(1)
    cache.configure(maxBytes = 1, maxAgeMs = 0)
    assertTrue(recent.exists())
  }

  @Test
  fun pinnedFilesSurviveUntilUnpinned() {
    val old = temp(90)
    cache.pin(old.path)
    cache.evict()
    assertTrue(old.exists())
    cache.unpin(old.path)
    assertFalse(old.exists())
  }
}
