package com.sherpaonnx.fileio

import java.io.ByteArrayInputStream
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.io.InputStream
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class ApkAssetCacheTest {
  private lateinit var root: File
  private val assets = mutableMapOf<String, ByteArray>()
  private val opens = mutableListOf<String>()

  private fun cache(stamp: String, purges: MutableList<String> = mutableListOf()) =
    ApkAssetCache(root, stamp, { path ->
      opens += path
      ByteArrayInputStream(assets[path] ?: throw FileNotFoundException(path))
    }, { purges += it })

  @Before
  fun setUp() {
    root = File.createTempFile("apkasset", "").also { it.delete() }
  }

  @After
  fun tearDown() {
    root.deleteRecursively()
  }

  @Test
  fun listFailureStillOpensFile() {
    assets["models/file"] = byteArrayOf(7)
    val file = cache("v1").resolve("models/file") { throw IOException("list unavailable") }
    assertArrayEquals(byteArrayOf(7), file.readBytes())
  }

  @Test
  fun missedDirectoryRetriesOnlyTheRequestedEntry() {
    assets["models/tree/file"] = byteArrayOf(4)
    var attempts = 0
    val tree = cache("v1").resolve("models/tree") {
      when (it) {
        "models" -> arrayOf("tree", "sibling")
        "models/tree" -> if (++attempts == 1) throw IOException("transient") else arrayOf("file")
        else -> emptyArray()
      }
    }
    assertArrayEquals(byteArrayOf(4), File(tree, "file").readBytes())
    assertEquals(listOf("models/tree", "models/tree/file"), opens)
  }

  @Test
  fun missingFileDoesNotRetryIndefinitelyOrLeaveStagingFile() {
    assertThrows(FileNotFoundException::class.java) {
      cache("v1").resolve("missing") { if (it.isEmpty()) arrayOf("missing") else emptyArray() }
    }
    assertEquals(listOf("missing", "missing"), opens)
    assertFalse(File(root, ".apk-copy.part").exists())
  }

  @Test
  fun miss_copiesAssetAndHitDoesNotReopen() {
    assets["a/b.mp4"] = byteArrayOf(1, 2, 3)
    val c = cache("v1")
    val first = c.resolve("a/b.mp4")
    assertArrayEquals(byteArrayOf(1, 2, 3), first.readBytes())
    c.resolve("a/b.mp4")
    assertEquals(1, opens.size)
  }

  /** The reported regression: the same asset path holds other bytes in a newer APK. */
  @Test
  fun cacheFromAnOlderApkIsNotServed() {
    assets["test_videos/clap.mp4"] = ByteArray(10) { 7 }
    cache("build-1").resolve("test_videos/clap.mp4")
    assets["test_videos/clap.mp4"] = ByteArray(24172) { 9 }
    val purges = mutableListOf<String>()
    val file = cache("build-2", purges).resolve("test_videos/clap.mp4")
    assertEquals(24172L, file.length())
    assertEquals(1, purges.size)
    assertTrue(purges[0], purges[0].contains("test_videos/clap.mp4=10"))
  }

  @Test
  fun cacheWithoutStampIsDropped() {
    File(root, "x").mkdirs()
    File(root, "x/y.bin").writeBytes(byteArrayOf(5))
    assets["x/y.bin"] = byteArrayOf(1, 2)
    assertArrayEquals(byteArrayOf(1, 2), cache("v1").resolve("x/y.bin").readBytes())
  }

  @Test
  fun sameApkKeepsTheCache() {
    assets["a.bin"] = byteArrayOf(1)
    cache("v1").resolve("a.bin")
    val purges = mutableListOf<String>()
    cache("v1", purges).resolve("a.bin")
    assertTrue(purges.isEmpty())
    assertEquals(1, opens.size)
  }

  @Test
  fun interruptedCopyLeavesNoCacheHit() {
    val failing = ApkAssetCache(root, "v1", {
      object : InputStream() {
        var n = 0
        override fun read(): Int = if (n++ < 4) 1 else throw IOException("disk full")
      }
    })
    assertThrows(IOException::class.java) { failing.resolve("a/b.mp4") }
    assertFalse(File(root, "a/b.mp4").exists())
    assertTrue(File(root, "a").listFiles().orEmpty().isEmpty())
    assets["a/b.mp4"] = byteArrayOf(1, 2, 3, 4, 5, 6)
    assertEquals(6L, cache("v1").resolve("a/b.mp4").length())
  }

  @Test
  fun bundledDirectoryRetriesIncompleteCopiesAndRefreshesOnApkUpdate() {
    assets["models/config.json"] = byteArrayOf(1)
    val firstTree = mapOf("models" to arrayOf("config.json", "weights"), "models/weights" to arrayOf("model.onnx"))
    val first = cache("v1")
    val config = first.resolve("models/config.json")
    assertThrows(FileNotFoundException::class.java) { first.resolve("models", firstTree::get) }
    assets["models/weights/model.onnx"] = byteArrayOf(2)
    val directory = first.resolve("models", firstTree::get)
    assertArrayEquals(byteArrayOf(2), File(directory, "weights/model.onnx").readBytes())
    assertEquals(1, opens.count { it == "models/config.json" })

    assets["models/config.json"] = byteArrayOf(3)
    val secondTree = mapOf("models" to arrayOf("config.json"))
    val refreshed = cache("v2").resolve("models", secondTree::get)
    assertArrayEquals(byteArrayOf(3), config.readBytes())
    assertFalse(File(refreshed, "weights/model.onnx").exists())
  }

  @Test
  fun retryAfterProcessDeathReusesStagingFileWithoutClobberingPartAssets() {
    assets["a.part"] = byteArrayOf(1)
    assets["a"] = byteArrayOf(2)
    cache("v1").resolve("a.part")
    val interrupted = File(root, ".apk-copy.part").apply { writeBytes(ByteArray(500)) }
    assertArrayEquals(byteArrayOf(2), cache("v1").resolve("a").readBytes())
    assertFalse(interrupted.exists())
    assertArrayEquals(byteArrayOf(1), File(root, "a.part").readBytes())
    assertThrows(SecurityException::class.java) { cache("v1").resolve(".apk-copy.part") }
  }

  @Test
  fun migratesOnlyIdenticalLegacyFilesInTheOriginalLayoutOnce() {
    val cacheDir = File(root, "sherpa_bundled_assets")
    fun bundled(stamp: String) = ApkAssetCache(
      cacheDir, stamp, { ByteArrayInputStream(byteArrayOf(42)) },
      legacyFilesDir = root, legacyBeforeMs = 100000,
    )
    fun old(path: String, value: Int = 42) = File(root, path).apply {
      parentFile!!.mkdirs()
      writeBytes(byteArrayOf(value.toByte()))
      assertTrue(setLastModified(50000))
    }
    val single = old("models/single")
    val nested = old("packs/nested")
    val child = old("models/folder/model")
    val unrelated = old("models/folder/user")
    val changed = old("models/folder/changed", 11)
    val recent = old("models/folder/recent").apply { assertTrue(setLastModified(110000)) }
    val target = old("private")
    val link = File(root, "models/folder/link")
    java.nio.file.Files.createSymbolicLink(link.toPath(), target.toPath())
    val first = bundled("v1")
    first.resolve("single")
    first.resolve("packs/nested")
    val folder = bundled("v1").resolve("folder") {
      if (it == "folder") arrayOf("model", "changed", "link", "recent") else null
    }
    assertFalse(single.exists())
    assertFalse(nested.exists())
    assertFalse(child.exists())
    assertTrue(unrelated.isFile)
    assertTrue(recent.isFile)
    assertTrue(link.isFile && target.isFile)
    assertArrayEquals(byteArrayOf(11), changed.readBytes())
    assertArrayEquals(byteArrayOf(42), File(folder, "changed").readBytes())
    assertArrayEquals(byteArrayOf(42), File(folder, "model").readBytes())
    old("models/single")
    bundled("v2").resolve("single")
    assertTrue(single.isFile)
  }

  @Test
  fun pathEscapeIsRejected() {
    assertThrows(SecurityException::class.java) { cache("v1").resolve("../evil") }
  }

  @Test
  fun missingAssetIsNotFound() {
    assertThrows(FileNotFoundException::class.java) { cache("v1").resolve("nope.bin") }
  }
}
