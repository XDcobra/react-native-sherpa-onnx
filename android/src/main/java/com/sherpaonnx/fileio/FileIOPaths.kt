package com.sherpaonnx.fileio

import java.io.File

/** Canonical absolute paths only. Keep the same boundary as common/PathInside.h. */
internal fun pathInside(base: String, path: String): Boolean =
  base.startsWith(File.separator) && path.length > base.length &&
    path.startsWith(base) && (base == File.separator || path[base.length] == File.separatorChar)

internal fun resolveInside(base: File, relativePath: String): File {
  val resolved = File(base, relativePath).canonicalFile
  if (!pathInside(base.canonicalPath, resolved.path)) {
    throw FileIOException(FileIOErrorCodes.PATH_TRAVERSAL_BLOCKED, "Path escapes base directory")
  }
  return resolved
}
