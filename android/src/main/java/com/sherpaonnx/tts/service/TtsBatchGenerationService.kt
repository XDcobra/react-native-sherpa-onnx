package com.sherpaonnx.tts.service

import com.sherpaonnx.cancel.NativeCancel
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.tts.config.TtsGenerationOptionsBridge
import com.sherpaonnx.tts.nativeapi.TtsGenerateProgressCallback
import com.sherpaonnx.tts.nativeapi.TtsNative
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.OfflineEntry
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import com.sherpaonnx.lifecycle.SettlingSerialExecutor
import com.sherpaonnx.tts.core.TtsErrorCodes
import java.util.concurrent.RejectedExecutionException

internal class TtsBatchGenerationService(
  private val reactContext: ReactApplicationContext,
  /**
   * Runs synthesis off the React Native module thread, so other SDK calls (buffers,
   * unload, player) are not blocked while a model generates. Single-threaded: calls
   * on one engine never overlap, as before.
   *
   * This is deliberately not an [com.sherpaonnx.lifecycle.InstanceQueues] run chain: one
   * thread per module instance (not process-wide: a second module instance has its own) also serializes the synthesis of different TTS instances, which caps the
   * memory and CPU a model run takes at once on a small phone (the per-instance queues of the
   * other modules run different instances in parallel). The cancel lease of an `operationId` is
   * taken on the module thread before the task is queued, so a cancel always finds it. Native
   * re-init and destroy do not depend on this queue (they cancel or wait through the engine
   * registry lease). See docs/engine-lifecycle.md ("Documented queue exceptions").
   */
  private val synthesisExecutor: SettlingSerialExecutor,
) {

  /**
   * Buffer-to-buffer TTS synthesis: reads text from an OfflineTextBuffer,
   * writes PCM into an empty OfflineAudioBuffer.
   *
   * When `options.operationId` is set, uses Sherpa Generate callback progress and
   * emits `ttsGenerateProgress` events `{ operationId, progress }`.
   */
  fun synthesizeTts(
    instanceId: String,
    textInBufferId: String,
    audioOutBufferId: String,
    options: ReadableMap?,
    promise: Promise
  ) {
    // Registered here, on the module thread, so a later cancelTtsSynthesis call always finds it.
    val operationId = operationIdOf(options)
    val cancelLease = if (operationId.isEmpty()) null else NativeCancel.lease(operationId)
    try {
      synthesisExecutor.execute(
        {
          try {
            synthesizeTtsNow(instanceId, textInBufferId, audioOutBufferId, options, promise, cancelLease)
          } finally {
            cancelLease?.close()
          }
        },
        // The module shuts down with this synthesis still queued: it settles as cancelled (the
        // code a destroy gives a cancelled run) and its lease is closed.
        {
          cancelLease?.close()
          rejectCancelled(promise)
        },
      )
    } catch (e: RejectedExecutionException) {
      cancelLease?.close()
      promise.reject(TtsErrorCodes.GENERATE_FAILED, "TTS is shutting down", e)
    }
  }

  /**
   * Stops the synthesizeTts call that was started with [operationId]: the model stops at
   * its next chunk (the progress callback returns 0) and that call rejects with
   * [CANCELLED_CODE] instead of keeping partial audio.
   */
  fun cancelTtsSynthesis(operationId: String, promise: Promise) {
    NativeCancel.cancel(operationId.trim())
    promise.resolve(null)
  }

  private fun operationIdOf(options: ReadableMap?): String =
    if (options != null && options.hasKey("operationId") && !options.isNull("operationId")) {
      options.getString("operationId")?.trim().orEmpty()
    } else {
      ""
    }

  private fun rejectCancelled(promise: Promise) {
    promise.reject(CANCELLED_CODE, "TTS synthesis was cancelled")
  }

  private fun synthesizeTtsNow(
    instanceId: String,
    textInBufferId: String,
    audioOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
    cancelLease: NativeCancel.Lease?,
  ) {
    withSynthesisErrors(promise) {
      // The instance first (blank id, no usable engine: coded), under a native lease.
      val info = TtsNative.nativeInstanceInfo(instanceId)
        ?: run {
          promise.reject(TtsErrorCodes.GENERATE_FAILED, "native instance info returned null")
          return
        }
      val modelSampleRate = (info["sampleRate"] as? Number)?.toInt() ?: 0

      // The one order of the offline runs: the text input (kind, existence, not empty), then the
      // audio output (an empty in-memory offline buffer, checked by the shared preflight).
      if (!textInBufferId.startsWith("txt_off_")) {
        promise.reject("TTS_BUFFER_KIND_MISMATCH", "Expected offline text buffer (txt_off_*), got: $textInBufferId")
        return
      }
      val textEntry = TextPipelineRegistry.getOffline(textInBufferId)
      if (textEntry == null) {
        promise.reject("TTS_BUFFER_NOT_FOUND", "Offline text buffer not found: $textInBufferId")
        return
      }
      val phonemeCodepoints = TtsGenerationOptionsBridge.phonemeCodepoints(options)
      val tokens = TtsGenerationOptionsBridge.tokens(options)
      if (!textEntry.populated || textEntry.utf16Length <= 0) {
        if (phonemeCodepoints == null && tokens == null) {
          promise.reject("TTS_BUFFER_EMPTY", "Text buffer is empty or not populated: $textInBufferId")
          return
        }
      }

      OfflineRun.preflight(OfflineRun.TTS, "", audioOutBufferId = audioOutBufferId)
      // Kotlin owns the write into the output entry (and checks its rate against the model's).
      val audioEntry = PipelineAudioRegistry.getOffline(audioOutBufferId) as? OfflineEntry.InMemory
      if (audioEntry == null) {
        // Released between the preflight and here.
        promise.reject("TTS_BUFFER_NOT_FOUND", "Offline audio buffer not found: $audioOutBufferId")
        return
      }

      if (modelSampleRate > 0 && audioEntry.sampleRate != modelSampleRate) {
        promise.reject(
          "TTS_SAMPLE_RATE_MISMATCH",
          "audioOut.sampleRate (${audioEntry.sampleRate}) != model sampleRate ($modelSampleRate). " +
            "Allocate with getTtsSampleRate() or tts.getSampleRate()."
        )
        return
      }

      val operationId = operationIdOf(options)
      if (cancelLease?.isCancelled == true) {
        rejectCancelled(promise)
        return
      }
      val progressCallback = makeProgressCallback(operationId, cancelLease)

      // One native call under one lease for the whole run: the shared C++ parses the options
      // (silenceScale and lang on every path, extra numbers as text), checks them against the
      // model type, reads the reference audio and generates.
      val raw = TtsNative.nativeGenerate(
        instanceId = instanceId,
        text = null,
        textBufferId = textInBufferId,
        options = TtsGenerationOptionsBridge.scalars(options),
        extra = TtsGenerationOptionsBridge.extra(options),
        phonemeCodepoints = phonemeCodepoints,
        tokens = tokens,
        live = false,
        progressCallback = progressCallback,
        referenceHold = 0L,
      )
      val audioPair = TtsNative.readAudioResult(raw)
        ?: run {
          rejectGenerateError(promise, raw, cancelLease)
          return
        }

      // A cancelled run may still return the chunks made before it stopped: drop them.
      if (cancelLease?.isCancelled == true) {
        rejectCancelled(promise)
        return
      }

      // The engine of the id may have been re-created between the info read above and the run: audio at
      // another rate than the output buffer is never adopted.
      val (samples, resultSampleRate) = audioPair
      if (resultSampleRate != audioEntry.sampleRate) {
        promise.reject(
          "TTS_SAMPLE_RATE_MISMATCH",
          "the audio was generated at $resultSampleRate Hz but audioOut.sampleRate is ${audioEntry.sampleRate}: " +
            "the engine of the instance changed during the synthesis. Allocate again with tts.getSampleRate().",
        )
        return
      }
      val adopted = audioEntry.tryAdoptSamples(samples)
      if (!adopted) {
        promise.reject("TTS_AUDIO_OUT_ALREADY_POPULATED", "Audio output buffer was populated concurrently: $audioOutBufferId")
        return
      }

      PipelineAudioRegistry.upgradeToMmapIfNeeded(audioOutBufferId)

      promise.resolve(null)
    }
  }

  /** Rejects with the reason native gave for a result without audio. */
  private fun rejectGenerateError(promise: Promise, raw: HashMap<String, Any>?, cancelLease: NativeCancel.Lease?) {
    if (cancelLease?.isCancelled == true) {
      rejectCancelled(promise)
      return
    }
    val (code, message) = TtsNative.generateError(raw)
    if (ProviderErrors.isProviderFailedCode(code)) {
      ProviderErrors.reject(promise, code, message)
      return
    }
    if (code == "TTS_OUT_OF_MEMORY") {
      Log.e("SherpaOnnxTts", "synthesizeTts native OOM: $message")
      promise.reject("TTS_OUT_OF_MEMORY", OfflineOomError.message("text-to-speech"))
      return
    }
    promise.reject(code, message)
  }

  companion object {
    private const val CANCELLED_CODE = "TTS_CANCELLED"

    internal inline fun withSynthesisErrors(promise: Promise, run: () -> Unit) {
      try {
        run()
      } catch (e: NativeCodedException) {
        // The text or reference buffer itself failed (missing, file changed in place).
        rejectCoded(promise, e)
      } catch (e: NativeOutOfMemoryException) {
        promise.reject(TtsErrorCodes.OUT_OF_MEMORY, OfflineOomError.message("text-to-speech"), e)
      } catch (e: OutOfMemoryError) {
        promise.reject(TtsErrorCodes.OUT_OF_MEMORY, OfflineOomError.message("text-to-speech"), e)
      } catch (e: Throwable) {
        // Off the module thread an escaping Throwable would leave the promise unsettled.
        Log.e("SherpaOnnxTts", "synthesizeTts error: ${e.message}", e)
        promise.reject(TtsErrorCodes.GENERATE_FAILED, e.message ?: "Failed to synthesize speech", e)
      }
    }
  }

  private fun makeProgressCallback(operationId: String, cancelLease: NativeCancel.Lease?): TtsGenerateProgressCallback? {
    if (operationId.isEmpty()) return null
    return TtsGenerateProgressCallback { progress ->
      emitGenerateProgress(operationId, progress)
      // 0 tells the model to stop after this chunk.
      if (cancelLease?.isCancelled == true) 0 else 1
    }
  }

  private fun emitGenerateProgress(operationId: String, progress: Float) {
    try {
      val payload = Arguments.createMap().apply {
        putString("operationId", operationId)
        putDouble("progress", progress.toDouble().coerceIn(0.0, 1.0))
      }
      reactContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("ttsGenerateProgress", payload)
    } catch (_: Exception) {
      // Bridge may already be tearing down.
    }
  }
}
