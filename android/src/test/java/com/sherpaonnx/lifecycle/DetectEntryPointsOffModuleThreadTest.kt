package com.sherpaonnx.lifecycle

import java.io.File
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Every model detection entry point must go through the shared runDetect wrapper, so a
 * detect (seconds on a weak phone) never runs on the native module thread. A new detect*
 * method that skips the wrapper fails here.
 */
class DetectEntryPointsOffModuleThreadTest {
  @Test
  fun everyDetectEntryPointUsesRunDetect() {
    val source = File("src/main/java/com/sherpaonnx/SherpaOnnxModule.kt").readText()
    val starts = Regex("\\n  override fun (detect\\w+|listModelsAtPath|listAssetModels)\\(").findAll(source).toList()
    assertTrue("no detect entry points found", starts.size >= 15)
    val unwrapped = starts.filter { m ->
      val end = source.indexOf("\n  }\n", m.range.last)
      !source.substring(m.range.last, end).contains("runDetect(")
    }.map { it.groupValues[1] }
    assertTrue("detect entry points on the module thread: $unwrapped", unwrapped.isEmpty())
  }
}
