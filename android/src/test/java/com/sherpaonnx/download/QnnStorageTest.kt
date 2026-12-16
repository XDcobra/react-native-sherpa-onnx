package com.sherpaonnx.download

import java.io.File
import java.nio.file.FileAlreadyExistsException
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.attribute.BasicFileAttributes
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class QnnStorageTest {
  @get:Rule val temporary = TemporaryFolder()

  private fun hostRename(from: File, to: File, allowFile: Boolean) {
    val source = Files.readAttributes(from.toPath(), BasicFileAttributes::class.java, NOFOLLOW_LINKS)
    require(source.isDirectory || (allowFile && source.isRegularFile))
    if (Files.exists(to.toPath(), NOFOLLOW_LINKS)) throw FileAlreadyExistsException(to.path)
    Files.move(from.toPath(), to.toPath(), ATOMIC_MOVE)
  }

  @Test fun renameMovesModelDirectoryWithoutReplacingExistingDestination() {
    val documents = temporary.newFolder("files")
    val noBackup = temporary.newFolder("no_backup")
    val entry = "sources/test/pack"
    val from = File(documents, "sherpa-onnx/models/qnn/$entry").apply { mkdirs() }
    val to = File(QnnStorage.noBackupDir(noBackup), "models/qnn/$entry").apply { mkdirs() }
    File(from, "model.bin").writeText("pack")

    assertThrows(FileAlreadyExistsException::class.java) {
      QnnStorage.renameEntry(documents, noBackup, entry, ::hostRename)
    }
    assertEquals("pack", File(from, "model.bin").readText())
    assertTrue(to.delete())

    QnnStorage.renameEntry(documents, noBackup, entry, ::hostRename)
    assertFalse(from.exists())
    assertEquals("pack", File(to, "model.bin").readText())
    assertThrows(java.nio.file.NoSuchFileException::class.java) {
      QnnStorage.renameEntry(documents, noBackup, entry, ::hostRename)
    }
  }

  @Test fun renameAllowsKnownSidecarFilesOnlyBelowSourceDirectories() {
    val documents = temporary.newFolder("files")
    val noBackup = temporary.newFolder("no_backup")
    val entry = "sources/test/pack.tar.bz2"
    val from = File(documents, "sherpa-onnx/models/qnn/$entry")
    from.parentFile!!.mkdirs()
    from.writeText("archive")
    val to = File(QnnStorage.noBackupDir(noBackup), "models/qnn/$entry")
    to.parentFile!!.mkdirs()

    QnnStorage.renameEntry(documents, noBackup, entry, ::hostRename)
    assertFalse(from.exists())
    assertEquals("archive", to.readText())
    File(from.parentFile, "unexpected").writeText("other file")
    assertThrows(IllegalArgumentException::class.java) {
      QnnStorage.renameEntry(documents, noBackup, "sources/test/unexpected", ::hostRename)
    }
  }

  @Test fun renameRejectsTraversalAndSymbolicLinks() {
    val documents = temporary.newFolder("files")
    val noBackup = temporary.newFolder("no_backup")
    val outside = temporary.newFolder("outside")
    val from = File(documents, "sherpa-onnx/models/qnn/sources/test")
    from.parentFile!!.mkdirs()
    Files.createSymbolicLink(from.toPath(), outside.toPath())
    File(QnnStorage.noBackupDir(noBackup), "models/qnn/sources").mkdirs()

    assertThrows(IllegalArgumentException::class.java) {
      QnnStorage.renameEntry(documents, noBackup, "sources/..", ::hostRename)
    }
    assertThrows(IllegalArgumentException::class.java) {
      QnnStorage.renameEntry(documents, noBackup, "sources/test", ::hostRename)
    }
    val destinationParent = File(QnnStorage.noBackupDir(noBackup), "models/qnn/sources/redirect")
    Files.createSymbolicLink(destinationParent.toPath(), outside.toPath())
    File(from.parentFile, "redirect/pack").mkdirs()
    assertThrows(IllegalArgumentException::class.java) {
      QnnStorage.renameEntry(documents, noBackup, "sources/redirect/pack", ::hostRename)
    }
    assertTrue(Files.isSymbolicLink(from.toPath()))
    assertTrue(outside.isDirectory)
  }
}
