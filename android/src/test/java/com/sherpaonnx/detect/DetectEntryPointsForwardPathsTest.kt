package com.sherpaonnx.detect

import java.io.File
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * A detect result must reach JS with its `paths` (a custom init is built from them). Every Kotlin
 * detect entry point that maps a native result by hand has to forward them with DetectPaths.putInto
 * (or go through the unified mapper / the enhancement mapper, which do). A new detect* that skips
 * it fails here.
 */
class DetectEntryPointsForwardPathsTest {
  private val root = File("src/main/java/com/sherpaonnx")

  @Test
  fun everyModuleDetectEntryPointForwardsPaths() {
    val source = File(root, "SherpaOnnxModule.kt").readText()
    val starts = Regex("\\n  override fun (detect\\w+Model)\\(").findAll(source).toList()
    assertTrue("no detect entry points found", starts.size >= 10)
    val direct = starts.filter { m ->
      val end = source.indexOf("\n  }\n", m.range.last)
      source.substring(m.range.last, end).contains("Companion.nativeDetect")
    }
    assertTrue("no direct native detect entry points found", direct.size >= 4)
    val missing = direct.filter { m ->
      val end = source.indexOf("\n  }\n", m.range.last)
      val body = source.substring(m.range.last, end)
      !body.contains("DetectPaths.putInto") && !body.contains("unifiedDetectHashMapToWritableMap")
    }.map { it.groupValues[1] }
    assertTrue("detect entry points that drop paths: $missing", missing.isEmpty())
  }

  @Test
  fun everyHelperDetectThatResolvesToJsForwardsPaths() {
    val missing = root.walkTopDown().filter { it.isFile && it.extension == "kt" && it.name != "SherpaOnnxModule.kt" }
      .filter { f ->
        val text = f.readText()
        text.contains("nativeDetect") &&
          Regex("fun detect\\w*Model\\([^)]*promise", RegexOption.DOT_MATCHES_ALL).containsMatchIn(text)
      }
      .filter { f ->
        val text = f.readText()
        !text.contains("DetectPaths.putInto") && !text.contains("EnhancementResultMapper")
      }.map { it.name }.toList()
    assertTrue("helper detects that drop paths: $missing", missing.isEmpty())
  }
}
