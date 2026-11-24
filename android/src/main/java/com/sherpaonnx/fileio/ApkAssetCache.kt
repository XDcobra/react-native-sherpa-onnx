package com.sherpaonnx.fileio

import java.io.File
import java.io.IOException
import java.io.InputStream

/**
 * Persistent cache of APK assets materialized to plain files (FFmpeg and the
 * image decoders need a seekable path).
 *
 * The cache lives in `cacheDir`, which survives `adb install -r` and app
 * updates. A file cached from an earlier build of the app therefore must never
 * be served for a newer build: [stamp] identifies the installed APK and a
 * mismatch drops the whole cache. Copies go to a `.part` file and are renamed
 * when complete, so an interrupted copy never leaves a truncated file that
 * later reads as a cache hit.
 */
internal class ApkAssetCache(
  private val root: File,
  private val stamp: String,
  private val openAsset: (String) -> InputStream,
  /** Called with a description of what was dropped when the cache belongs to another APK. */
  private val onPurge: (String) -> Unit = {},
) {
  /** Returns the cached file for [assetPath], copying it from the APK on a miss. */
  @Synchronized
  fun resolve(assetPath: String): File {
    val canonicalRoot = root.canonicalFile
    val outFile = File(canonicalRoot, assetPath.replace('/', File.separatorChar)).canonicalFile
    if (!outFile.path.startsWith(canonicalRoot.path + File.separator)) {
      throw SecurityException("apkAsset path escapes cache root: $assetPath")
    }
    ensureStamp(canonicalRoot)
    if (outFile.isFile) return outFile
    outFile.parentFile?.mkdirs()
    val part = File(outFile.parentFile, outFile.name + ".part")
    try {
      openAsset(assetPath).use { input ->
        part.outputStream().use { output -> input.copyTo(output) }
      }
      if (!part.renameTo(outFile)) {
        throw IOException("Cannot move ${part.name} to ${outFile.name}")
      }
    } catch (e: Exception) {
      part.delete()
      throw e
    }
    return outFile
  }

  private fun ensureStamp(canonicalRoot: File) {
    val marker = File(canonicalRoot, STAMP_FILE)
    val current = try {
      if (marker.isFile) marker.readText() else null
    } catch (_: Exception) {
      null
    }
    if (current == stamp) return
    if (canonicalRoot.exists()) {
      val dropped = canonicalRoot.walkTopDown().filter { it.isFile }
        .joinToString(" ") { "${it.relativeTo(canonicalRoot).path}=${it.length()}" }
      onPurge("cache stamp '${current ?: "none"}' != '$stamp', dropped: $dropped")
    }
    canonicalRoot.deleteRecursively()
    canonicalRoot.mkdirs()
    marker.writeText(stamp)
  }

  private companion object {
    const val STAMP_FILE = ".apk-stamp"
  }
}
