package com.sherpaonnx.download

import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import java.io.File
import java.io.IOException

internal object QnnStorage {
  fun noBackupDir(noBackupFilesDir: File): File = File(noBackupFilesDir, "sherpa-onnx")

  /** Rename within the SDK's two QNN roots, with no copy fallback or replacement. */
  fun renameEntry(filesDir: File, noBackupFilesDir: File, relativePath: String) {
    try {
      renameEntry(filesDir, noBackupFilesDir, relativePath, ::renameWithErrno)
    } catch (e: IllegalArgumentException) {
      throw ErrnoException("rename (${e.message})", OsConstants.EINVAL, e)
    } catch (e: IOException) {
      throw ErrnoException("rename (${e.message})", OsConstants.EIO, e)
    }
  }

  @Synchronized
  internal fun renameEntry(
    filesDir: File,
    noBackupFilesDir: File,
    relativePath: String,
    rename: (File, File, Boolean) -> Unit,
  ) {
    val segments = relativePath.split('/')
    require(segments.size in 2..3 && segments[0] == "sources" &&
      segments.none { it.isEmpty() || it == "." || it == ".." || '\\' in it || '\u0000' in it }
    ) { "Invalid QNN storage path" }

    val from = File(filesDir.canonicalFile, "sherpa-onnx/models/qnn/$relativePath")
    val to = File(noBackupDir(noBackupFilesDir.canonicalFile), "models/qnn/$relativePath")
    require(from.parentFile!!.canonicalFile == from.parentFile &&
      to.parentFile!!.canonicalFile == to.parentFile
    ) { "Symbolic link in QNN storage parent" }

    val name = segments.last()
    val sidecar = segments.size == 3 && (
      name.endsWith(".tar.bz2") || name.endsWith(".onnx") ||
        (name.endsWith(".json") && (
          name.startsWith(".download-state-") || name.startsWith(".download-failed-") ||
            name.startsWith(".extraction-state-")
          ))
      )
    rename(from, to, sidecar)
  }

  private fun renameWithErrno(from: File, to: File, allowFile: Boolean) {
    val mode = Os.lstat(from.path).st_mode
    if (OsConstants.S_ISLNK(mode)) throw ErrnoException("rename", OsConstants.ELOOP)
    if (!OsConstants.S_ISDIR(mode) && !(allowFile && OsConstants.S_ISREG(mode))) {
      throw ErrnoException("rename", OsConstants.ENOTDIR)
    }
    try {
      Os.lstat(to.path)
      throw ErrnoException("rename", OsConstants.EEXIST)
    } catch (e: ErrnoException) {
      if (e.errno != OsConstants.ENOENT) throw e
    }
    Os.rename(from.path, to.path)
  }
}
