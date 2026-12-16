package com.sherpaonnx.fileio

import java.io.File
import java.io.IOException
import java.io.InputStream
import java.nio.file.Files
import java.nio.file.attribute.BasicFileAttributes
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class FileIOCopyTest {
  private val root = Files.createTempDirectory("fileio").toFile()
  private val docs = File(root, "docs").apply { mkdir() }
  private val dest = File(docs, "output")

  private fun fileKey(file: File): Any? =
    Files.readAttributes(file.toPath(), BasicFileAttributes::class.java).fileKey()

  @After
  fun tearDown() {
    root.deleteRecursively()
  }

  @Test
  fun canonicalDescendants() {
    assertTrue(pathInside("/app/docs", "/app/docs/file"))
    assertTrue(pathInside("/app/docs", "/app/docs/sub/file"))
    assertTrue(pathInside("/", "/file"))
  }

  @Test
  fun rejectsSiblingAndNonFilePaths() {
    assertFalse(pathInside("/app/docs", "/app/docs-x/file"))
    assertFalse(pathInside("/app/docs", "/app/docs"))
    assertFalse(pathInside("/app/docs", "/app"))
    assertFalse(pathInside("/app/docs", "/elsewhere/file"))
    assertFalse(pathInside("/", "/"))
    assertFalse(pathInside("", "/file"))
    assertFalse(pathInside("docs", "docs/file"))
  }

  @Test
  fun checksCanonicalPathBeforeCreatingNewLeaf() {
    val sibling = File(root, "docs-x").apply { mkdir() }
    Files.createSymbolicLink(File(docs, "link").toPath(), sibling.toPath())
    for (relative in listOf("../docs-x/output", "link/output", ".", "")) {
      val error = assertThrows(FileIOException::class.java) { resolveInside(docs, relative) }
      assertEquals(FileIOErrorCodes.PATH_TRAVERSAL_BLOCKED, error.code)
    }
    assertEquals(dest.canonicalFile, resolveInside(docs, "./output"))
  }

  @Test
  fun failedReadRemovesPartialFile() {
    val input = object : InputStream() {
      var first = true
      override fun read(): Int = throw IOException("read failed")
      override fun read(buffer: ByteArray, offset: Int, length: Int): Int {
        if (!first) throw IOException("read failed")
        first = false
        buffer[offset] = 1
        return 1
      }
    }
    assertThrows(IOException::class.java) {
      FileIOStreamCopy.copyToFile(dest, ::fileKey) { FileIOStreamCopy.copy(input, it) }
    }
    assertFalse(dest.exists())
  }

  @Test
  fun zeroByteReadIsNotEndOfStream() {
    val input = object : InputStream() {
      override fun read(): Int = -1
      override fun read(buffer: ByteArray, offset: Int, length: Int): Int = 0
    }
    val failure = assertThrows(FileIOException::class.java) {
      FileIOStreamCopy.copyToFile(dest, ::fileKey) { FileIOStreamCopy.copy(input, it) }
    }
    assertEquals(FileIOErrorCodes.READ_FAILED, failure.code)
    assertFalse(dest.exists())
  }

  @Test
  fun cancellationRemovesTruncatedDestination() {
    dest.writeText("old")
    val failure = assertThrows(FileIOException::class.java) {
      FileIOStreamCopy.copyToFile(dest, ::fileKey) {
        it.write(1)
        throw FileIOException(FileIOErrorCodes.CANCELLED, "Operation cancelled")
      }
    }
    assertEquals(FileIOErrorCodes.CANCELLED, failure.code)
    assertFalse(dest.exists())
  }

  @Test
  fun openFailureLeavesDirectoryAlone() {
    assertThrows(IOException::class.java) { FileIOStreamCopy.copyToFile(docs, ::fileKey) { 0L } }
    assertTrue(docs.isDirectory)
  }

  @Test
  fun concurrentReplacementSurvivesCopyFailure() {
    assertThrows(IOException::class.java) {
      FileIOStreamCopy.copyToFile(dest, ::fileKey) {
        it.write(1)
        val replacement = File(docs, "replacement").apply { writeText("new") }
        assertTrue(replacement.renameTo(dest))
        throw IOException("copy failed")
      }
    }
    assertEquals("new", dest.readText())
  }

  @Test
  fun successfulCopyRetainsAllBytes() {
    val count = FileIOStreamCopy.copyToFile(dest, ::fileKey) {
      FileIOStreamCopy.copy("copied".byteInputStream(), it)
    }
    assertEquals(6L, count)
    assertEquals("copied", dest.readText())
  }
}
