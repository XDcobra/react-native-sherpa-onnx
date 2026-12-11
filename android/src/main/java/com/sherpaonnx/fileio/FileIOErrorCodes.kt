package com.sherpaonnx.fileio

/**
 * Error codes for file I/O operations, matching the JS-side FileIOErrorCode.
 */
object FileIOErrorCodes {
  const val INVALID_ARGUMENT = "FILEIO_INVALID_ARGUMENT"
  const val UNSUPPORTED_LOCATION_KIND = "FILEIO_UNSUPPORTED_LOCATION_KIND"
  const val UNSUPPORTED_ON_PLATFORM = "FILEIO_UNSUPPORTED_ON_PLATFORM"
  const val PERMISSION_DENIED = "FILEIO_PERMISSION_DENIED"
  const val NOT_FOUND = "FILEIO_NOT_FOUND"
  const val ALREADY_EXISTS = "FILEIO_ALREADY_EXISTS"
  const val READ_FAILED = "FILEIO_READ_FAILED"
  const val WRITE_FAILED = "FILEIO_WRITE_FAILED"
  const val RESOLVE_FAILED = "FILEIO_RESOLVE_FAILED"
  const val CANCELLED = "FILEIO_CANCELLED"
  const val PATH_TRAVERSAL_BLOCKED = "FILEIO_PATH_TRAVERSAL_BLOCKED"
}

/**
 * Exception carrying a FILEIO_* error code.
 *
 * [refusedByAudioBuffer] is set when a write was refused because an offline audio buffer maps the
 * target file; the audio APIs then report `AUDIO_FILE_WRITE_FAILED` instead of their own code.
 */
internal class FileIOException(
  val code: String,
  override val message: String,
  override val cause: Throwable? = null,
  val refusedByAudioBuffer: Boolean = false,
) : RuntimeException(message, cause)
