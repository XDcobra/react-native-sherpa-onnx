package com.sherpaonnx.fileio

import java.io.File

/**
 * LRU + age cache for stream-only FileSources materialized under
 * `<cache>/fileio_nofd/`. Pinned paths (open demuxers) are never deleted.
 */
internal class NoFdCache(
  private val cacheDir: File,
  private val log: (String) -> Unit,
) {

  companion object {
    const val DIR_NAME = "fileio_nofd"
    const val DEFAULT_MAX_BYTES = 512L * 1024L * 1024L
    const val DEFAULT_MAX_AGE_MS = 24L * 60L * 60L * 1000L
    private const val TEMP_MAX_AGE_MS = 60L * 60L * 1000L
  }

  @Volatile
  var maxBytes: Long = DEFAULT_MAX_BYTES
    private set

  @Volatile
  var maxAgeMs: Long = DEFAULT_MAX_AGE_MS
    private set

  private val mu = Any()
  private val pins = HashMap<String, Int>()

  fun root(): File = File(cacheDir, DIR_NAME).canonicalFile

  fun isCachePath(path: String): Boolean {
    return try {
      val file = File(path).canonicalFile
      val root = root()
      file.path == root.path || file.path.startsWith(root.path + File.separator)
    } catch (_: Exception) {
      false
    }
  }

  fun pin(path: String) {
    if (!isCachePath(path)) return
    val key = canonical(path) ?: return
    val count = synchronized(mu) {
      val n = (pins[key] ?: 0) + 1
      pins[key] = n
      n
    }
    log("nofd pin path=$key count=$count")
  }

  fun unpin(path: String) {
    if (!isCachePath(path)) return
    val key = canonical(path) ?: return
    synchronized(mu) {
      val n = (pins[key] ?: 0) - 1
      if (n <= 0) pins.remove(key) else pins[key] = n
      log("nofd unpin path=$key count=${pins[key] ?: 0}")
    }
    evict()
  }

  fun touch(file: File) {
    try {
      file.setLastModified(System.currentTimeMillis())
    } catch (_: Exception) {
    }
  }

  fun configure(maxBytes: Long?, maxAgeMs: Long?) {
    if (maxBytes != null) {
      if (maxBytes <= 0L) {
        throw FileIOException(
          FileIOErrorCodes.INVALID_ARGUMENT,
          "noFdCache.maxBytes must be > 0",
        )
      }
      this.maxBytes = maxBytes
    }
    if (maxAgeMs != null) {
      if (maxAgeMs < 0L) {
        throw FileIOException(
          FileIOErrorCodes.INVALID_ARGUMENT,
          "noFdCache.maxAgeMs must be >= 0",
        )
      }
      this.maxAgeMs = maxAgeMs
    }
    log("nofd policy maxBytes=${this.maxBytes} maxAgeMs=${this.maxAgeMs}")
    evict()
  }

  fun evict() {
    val dir = try {
      root()
    } catch (_: Exception) {
      return
    }
    if (!dir.isDirectory) return
    val now = System.currentTimeMillis()
    val ageLimit = maxAgeMs
    val cap = maxBytes

    fun entries(includeTemp: Boolean): List<Ent> {
      val files = dir.listFiles() ?: return emptyList()
      return synchronized(mu) {
        files.mapNotNull { f ->
          if (!f.isFile || (!includeTemp && f.name.endsWith(".tmp"))) {
            return@mapNotNull null
          }
          val key = canonical(f.absolutePath) ?: f.absolutePath
          Ent(f, key, f.length(), f.lastModified(), (pins[key] ?: 0) > 0)
        }
      }
    }

    for (e in entries(includeTemp = true)) {
      if (e.pinned) continue
      // A crash can strand a unique staging file. Give recent writers a full
      // hour regardless of the age and size policy for completed entries.
      val expired = if (e.file.name.endsWith(".tmp")) {
        now - e.mtime > TEMP_MAX_AGE_MS
      } else {
        ageLimit == 0L || now - e.mtime > ageLimit
      }
      if (expired) {
        log("nofd evict age path=${e.file.absolutePath} ageMs=${now - e.mtime}")
        try {
          e.file.delete()
        } catch (_: Exception) {
        }
      }
    }

    val live = entries(includeTemp = false)
    var total = live.sumOf { it.size }
    if (total <= cap) return
    val unpinned = live.filter { !it.pinned }.sortedBy { it.mtime }
    for (e in unpinned) {
      if (total <= cap) break
      log(
        "nofd evict lru path=${e.file.absolutePath} size=${e.size} total=$total cap=$cap",
      )
      try {
        if (e.file.delete()) {
          total -= e.size
        }
      } catch (_: Exception) {
      }
    }
  }

  private fun canonical(path: String): String? {
    return try {
      File(path).canonicalFile.absolutePath
    } catch (_: Exception) {
      null
    }
  }

  private data class Ent(
    val file: File,
    val key: String,
    val size: Long,
    val mtime: Long,
    val pinned: Boolean,
  )
}
