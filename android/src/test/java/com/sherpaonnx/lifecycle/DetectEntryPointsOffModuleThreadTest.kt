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
  /** A call queued on the instance lifecycle queue or on its run queue. */
  private fun queuedOffModuleThread(body: String) =
    body.contains("runOffModuleThread(") || body.contains("runOffModuleRun(") ||
      body.contains("runOffModuleRunAccepted(")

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

  /**
   * Inference calls are queued per instance: on the lifecycle queue (config changes) or on the
   * run queue of the instance (runs), never on the native module thread.
   */
  @Test
  fun everyInferenceEntryPointIsQueuedWithTheInstanceLifecycle() {
    val source = File("src/main/java/com/sherpaonnx/SherpaOnnxModule.kt").readText()
    val names = listOf(
      "transcribe", "setSttConfig", "separateOfflineAudioBuffers", "enhanceOfflineAudioBuffers",
      "enhancementSetVoiceSample", "punctuateOfflineTextBuffers", "punctuateOfflineString",
      "processStreamingPunctuationChunk", "ocrRecognize", "verifySpeakerOffline", "enrollSpeakerOffline",
      "runVadOffline", "diarizeOffline", "reclusterDiarization", "getDiarizationClusterEmbeddings",
      "feedStreamingDiarization", "flushStreamingDiarization", "resetStreamingDiarization",
      "tagAudioOffline", "identifyLanguageOffline", "labelLanguageIdOfflineSegments",
      "computeSpeakerEmbeddingOffline", "identifySpeakerOffline",
      "labelSpeakerIdentificationOfflineSegments",
    )
    val missing = names.filter { name ->
      val m = Regex("\\n  override fun $name\\(").find(source) ?: return@filter true
      val end = source.indexOf("\n  }\n", m.range.last)
      !queuedOffModuleThread(source.substring(m.range.last, end))
    }
    assertTrue("inference entry points not queued with the instance lifecycle: $missing", missing.isEmpty())
  }

  /**
   * Starting, stopping, flushing and resetting a live pipeline can join a worker thread (up to
   * 7 s while a decoder is busy). They run off the module thread, so a Stop tap and every other
   * SDK call stay responsive. A new start*Pipeline / stop*Pipeline that skips the wrapper
   * fails here.
   */
  @Test
  fun everyPipelineControlEntryPointRunsOffTheModuleThread() {
    val source = File("src/main/java/com/sherpaonnx/SherpaOnnxModule.kt").readText()
    val starts = Regex(
      "\\n  override fun (start\\w*Pipeline|stop\\w*Pipeline|flushVad|resetVad|flushStreamingPipeline|" +
        "resetStreamingPipeline|startLiveVideoAudioTap|stopLiveVideoAudioTap)\\(",
    ).findAll(source).toList()
    assertTrue("no pipeline control entry points found", starts.size >= 20)
    val inline = starts.filter { m ->
      val end = source.indexOf("\n  }\n", m.range.last)
      !queuedOffModuleThread(source.substring(m.range.last, end))
    }.map { it.groupValues[1] }
    assertTrue("pipeline control entry points on the module thread: $inline", inline.isEmpty())
  }
}
