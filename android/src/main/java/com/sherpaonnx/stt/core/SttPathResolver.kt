package com.sherpaonnx.stt.core

import android.content.Context
import android.net.Uri
import java.io.File

internal class SttPathResolver(private val context: Context) {

  fun resolveContentUriToFile(path: String, cacheFilePrefix: String): String {
    if (!path.startsWith("content://")) return path
    val uri = Uri.parse(path)
    val cacheFile = File(context.cacheDir, "${cacheFilePrefix}_${System.nanoTime()}")
    try {
      context.contentResolver.openInputStream(uri)?.use { input ->
        cacheFile.outputStream().use { output ->
          input.copyTo(output)
        }
      } ?: throw IllegalStateException("File is not readable (content URI could not be opened): $path")
    } catch (e: SecurityException) {
      throw IllegalStateException("File is not readable (no permission to read content URI): $path", e)
    } catch (e: Exception) {
      if (e is IllegalStateException) throw e
      throw IllegalStateException("File is not readable (content URI could not be opened): ${e.message ?: path}", e)
    }
    return cacheFile.absolutePath
  }

  fun resolveFilePaths(pathsString: String, cacheFilePrefix: String): String {
    if (pathsString.isBlank()) return pathsString
    return pathsString.split(',').map { it.trim() }.filter { it.isNotEmpty() }
      .mapIndexed { index, p -> resolveContentUriToFile(p, "${cacheFilePrefix}_$index") }
      .joinToString(",")
  }

  fun resolveHotwordsPath(path: String): String =
    resolveContentUriToFile(path, "stt_hotwords")
}
