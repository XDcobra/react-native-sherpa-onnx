package com.sherpaonnx.fileio

import com.sherpaonnx.cancel.NativeCancel
import java.io.File
import java.io.InputStream
import java.io.OutputStream

/**
 * Stream copy engine with progress reporting and cancellation.
 * Used by copyFile and as fallback for audio conversion.
 */
internal object FileIOStreamCopy {

  private const val BUFFER_SIZE = 65536 // 64 KB

  /** Arm cleanup only after a successful open has created or truncated the file. */
  fun copyToFile(file: File, fileKey: (File) -> Any?, copy: (OutputStream) -> Long): Long {
    val output = file.outputStream()
    var openedKey: Any? = null
    try {
      return output.use {
        openedKey = fileKey(file)
        copy(it)
      }
    } catch (failure: Throwable) {
      try {
        // A concurrent rename may have replaced the partial file.
        if (openedKey != null && openedKey == fileKey(file) && file.isFile && !file.delete()) {
          failure.addSuppressed(java.io.IOException("Cannot remove incomplete copy: $file"))
        }
      } catch (cleanup: Exception) {
        failure.addSuppressed(cleanup)
      }
      throw failure
    }
  }

  /**
   * Copy from [input] to [output] with progress and cancellation.
   *
   * @param totalBytes Total bytes if known, 0 otherwise.
   * @param cancelLease The operation's registration in the native cancel registry, checked per buffer read.
   * @param onProgress Called per buffer with (bytesTransferred, totalBytes, percent).
   * @return Total bytes copied.
   */
  fun copy(
    input: InputStream,
    output: OutputStream,
    totalBytes: Long = 0,
    cancelLease: NativeCancel.Lease? = null,
    onProgress: ((bytesTransferred: Long, totalBytes: Long, percent: Int) -> Unit)? = null,
  ): Long {
    val buffer = ByteArray(BUFFER_SIZE)
    var totalTransferred = 0L

    while (true) {
      val bytesRead = input.read(buffer)
      if (cancelLease?.isCancelled == true) {
        throw FileIOException(FileIOErrorCodes.CANCELLED, "Operation cancelled")
      }
      if (bytesRead < 0) break
      if (bytesRead == 0) throw FileIOException(FileIOErrorCodes.READ_FAILED, "Source made no progress")
      output.write(buffer, 0, bytesRead)
      totalTransferred += bytesRead

      onProgress?.let { cb ->
        val percent = if (totalBytes > 0) {
          ((totalTransferred * 100) / totalBytes).toInt().coerceAtMost(100)
        } else 0
        cb(totalTransferred, totalBytes, percent)
      }
    }
    output.flush()
    return totalTransferred
  }
}
