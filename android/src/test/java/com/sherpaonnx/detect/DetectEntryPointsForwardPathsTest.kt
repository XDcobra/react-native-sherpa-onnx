package com.sherpaonnx.detect

import java.io.File
import org.junit.Assert.assertTrue
import org.junit.Test

/** Forward the full value, including every path in the native path table. */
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
      !body.contains("JniWritables.soValueMap(result,")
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
        !text.substringAfter("fun detect").substringBefore("\n  }").contains("JniWritables.soValueMap(")
      }.map { it.name }.toList()
    assertTrue("helper detects that drop paths: $missing", missing.isEmpty())
  }
}
